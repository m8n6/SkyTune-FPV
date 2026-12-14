// SPDX-License-Identifier: GPL-2.0-only
// RK3576, 40 MS/s Q14/I14 in, PAL/NTSC out, 5865 MHz source with 5860 MHz LO.
// Local Unix socket, continuous, bounded memory. Never opens the adapter or a system device file.
#pragma once
#include "video.h"
#include "pal_guard.h"
#include <limits>
#include <utility>
#include <unistd.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
using Clock = std::chrono::steady_clock;
using U16 = std::uint16_t;
constexpr unsigned B = 8192, slots = 1024;
static_assert(std::endian::native == std::endian::little);
[[maybe_unused]] static double ms(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}
static void check(bool ok, const char *msg)
{
    if (!ok)
        throw std::runtime_error(msg);
}
static void cpu(unsigned core)
{
    cpu_set_t cpus;
    CPU_ZERO(&cpus);
    CPU_SET(core, &cpus);
    if (!std::getenv("SKYTUNE_NO_AFFINITY") && sched_setaffinity(0, sizeof(cpus), &cpus))
        std::fprintf(stderr, "unbound CPU %u\n", core);
}
[[maybe_unused]] static bool hdmi()
{
    std::string a, b;
    std::ifstream("/sys/class/drm/card0-HDMI-A-1/status") >> a;
    std::ifstream("/sys/class/drm/card0-HDMI-A-1/enabled") >> b;
    return a == "connected" && b == "enabled";
}

struct Channel {
    int listener = -1;
    std::atomic<int> stream{-1};
    bool bound = false;
    std::string name;
    void listenHere(const std::string &dir)
    {
        struct stat st{};
        check(lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() &&
                  !(st.st_mode & 0077),
              "unsafe session");
        listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        check(listener >= 0, "socket");
        sockaddr_un ad{};
        ad.sun_family = AF_UNIX;
        name = dir + "/live.sock";
        check(name.size() < sizeof(ad.sun_path), "path too long");
        std::strcpy(ad.sun_path, name.c_str());
        check(bind(listener, reinterpret_cast<sockaddr *>(&ad), sizeof(ad)) == 0,
              "socket already exists");
        bound = true;
        check(listen(listener, 1) == 0, "listen");
    }
    void acceptStream(bool bench, std::atomic<bool> &cancelled)
    {
        while (!cancelled) {
            pollfd p{listener, POLLIN, 0};
            int r = poll(&p, 1, 40);
            if (!r || (r < 0 && errno == EINTR))
                continue;
            check(r > 0, "poll");
            int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            check(fd >= 0, "accept");
            struct ucred peer{};
            socklen_t n = sizeof(peer);
            if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &n) != 0 ||
                peer.uid != (bench ? getuid() : 0u) || (bench && peer.pid != getpid())) {
                ::close(fd);
                continue;
            }
            int bytes = 1 << 20;
            setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
            timeval limit{8, 0};
            if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit))) {
                ::close(fd);
                check(false, "socket timer");
            }
            ::close(listener);
            listener = -1;
            ::unlink(name.c_str());
            bound = false;
            stream = fd;
            if (cancelled)
                stop();
            return;
        }
    }
    // Read side remains active after a clean stop so the final 32-block
    // boundary can pass through the ring, decoder and completion checks.
    void closeListener()
    {
        if (listener >= 0) {
            ::close(listener);
            listener = -1;
        }
        if (bound) {
            ::unlink(name.c_str());
            bound = false;
        }
    }
    void stop()
    {
        int f = stream.load();
        if (f >= 0)
            ::shutdown(f, SHUT_WR);
    }
    void abort()
    {
        int f = stream.load();
        if (f >= 0)
            ::shutdown(f, SHUT_RDWR);
    }
    bool readBlock(void *to)
    {
        char *dst = static_cast<char *>(to);
        size_t n = B * 4;
        while (n) {
            ssize_t a = ::recv(stream.load(), dst, n, MSG_WAITALL);
            if (a < 0 && errno == EINTR)
                continue;
            if (!a && n == B * 4)
                return false;
            check(a > 0, "truncated stream");
            n -= size_t(a);
            dst += a;
        }
        return true;
    }
    ~Channel()
    {
        if (stream >= 0)
            ::close(stream);
        if (listener >= 0)
            ::close(listener);
        if (bound)
            ::unlink(name.c_str());
    }
};
struct Picture {
    std::vector<uint8_t> px = std::vector<uint8_t>(720 * 576 * 4);
    int h = 0;
    uint64_t serial = 0, ordinal = 0;
    float lock = 0;
    double line = 0;
    bool colour = false;
    Clock::time_point received{};
};
struct Mailbox {
    std::mutex lock;
    Picture latest;
    uint64_t published = 0;
    void put(Picture &p)
    {
        std::lock_guard guard(lock);
        p.serial = ++published;
        std::swap(latest, p);
    }
    bool get(Picture &p)
    {
        std::lock_guard guard(lock);
        if (p.serial == published)
            return false;
        std::swap(p, latest);
        return true;
    }
};
struct Queue {
    struct Block {
        PALGuard::Stats diag;
        std::vector<float> fm;
        Clock::time_point received;
        Block()
        {
            fm.reserve(B / 2);
        }
    };
    std::array<Block, slots> blocks;
    std::atomic<bool> stop{false}, done{false};
    std::mutex m;
    std::condition_variable wake;
    uint64_t head = 0, tail = 0, peak = 0;
    bool ended = false;
    std::atomic<int> error{0};
    PALGuard::Stats final_stats;
    void fail(int code)
    {
        int v = 0;
        error.compare_exchange_strong(v, code);
        stop = true;
        {
            std::lock_guard guard(m);
            ended = true;
        }
        wake.notify_one();
    }
};
static bool unpack(const U16 *__restrict w, kp::cf *__restrict dst)
{
    unsigned mask = 0;
    for (unsigned j = 0; j < B; j++) {
        const unsigned a = w[j * 2], b = w[j * 2 + 1];
        mask |= a | b;
        dst[j] = {(int(b ^ 8192u) - 8192) / 8192.f, (int(a ^ 8192u) - 8192) / 8192.f};
    }
    return !(mask & 0xc000);
}
struct Ahead {
    // Separate the socket and demodulator from the sample checks.
    struct alignas(64) In {
        std::array<U16, B * 2> raw;
        std::vector<float> fm;
        Clock::time_point arrival;
        In()
        {
            fm.reserve(B / 2);
        }
    };
    static constexpr unsigned N = 512;
    std::vector<In> in = std::vector<In>(N);
    uint64_t head = 0, tail = 0, peak = 0;
    bool ended = false;
    std::mutex lk;
    std::condition_variable wake;
};

static void read_iq(Channel &src, Ahead &a, Queue &q, kp::FrontEnd &fe,
                    std::atomic<uint64_t> &taken)
{
    cpu(5);
    try {
        alignas(64) std::array<kp::cf, B> x;
        for (uint64_t i = 0; !q.stop; ++i) {
            {
                std::lock_guard guard(a.lk);
                if (i - a.tail >= a.N) {
                    q.fail(14);
                    break;
                }
            }
            auto &p = a.in[i % a.N];
            if (!src.readBlock(p.raw.data()))
                break;
            p.arrival = Clock::now();
            if (!unpack(p.raw.data(), x.data())) {
                q.fail(4);
                break;
            }
            fe.demod(x.data(), B, p.fm);
            if (p.fm.size() != B / 2) {
                q.fail(13);
                break;
            }
            {
                std::lock_guard guard(a.lk);
                ++a.head;
                a.peak = std::max(a.peak, a.head - a.tail);
            }
            taken.store(i + 1, std::memory_order_relaxed);
            a.wake.notify_one();
        }
    } catch (...) {
        q.fail(2);
    }
    {
        std::lock_guard guard(a.lk);
        a.ended = true;
    }
    a.wake.notify_all();
}
static void guard_iq(Ahead &a, Queue &q)
{
    cpu(7);
    try {
        PALGuard rx;
        std::array<Clock::time_point, 8> stamps{};
        uint64_t produced = 0, consumed = 0;
        auto send = [&] {
            auto index = produced;
            {
                std::lock_guard lock(q.m);
                if (index - q.tail >= slots) {
                    q.error = 3;
                    q.stop = true;
                    return false;
                }
            }
            auto &block = q.blocks[index % slots];
            block.received = stamps[index % 8];
            rx.release(index, block.fm, block.diag);
            {
                std::lock_guard lock(q.m);
                ++q.head;
                q.peak = std::max(q.peak, q.head - q.tail);
            }
            q.wake.notify_one();
            ++produced;
            return true;
        };
        while (!q.stop) {
            {
                std::unique_lock lock(a.lk);
                a.wake.wait(lock, [&] { return a.head > a.tail || a.ended || q.stop; });
                if (q.stop || (a.ended && a.head == a.tail))
                    break;
            }
            auto &block = a.in[consumed % a.N];
            stamps[consumed % 8] = block.arrival;
            rx.accept(consumed, block.raw.data(), block.fm);
            ++consumed;
            {
                std::lock_guard lock(a.lk);
                ++a.tail;
            }
            if (consumed > PALGuard::lookahead && !send())
                break;
        }
        while (!q.stop && produced < consumed)
            if (!send())
                break;
        q.final_stats = rx.total;
        {
            std::lock_guard lock(q.m);
            q.ended = true;
        }
        q.wake.notify_one();
    } catch (...) {
        q.fail(15);
    }
}
static void video(Queue &q, kp::FrontEnd &fe, uint64_t &index, Clock::time_point &arrived)
{
    cpu(6);
    try {
        while (!q.stop) {
            {
                std::unique_lock guard(q.m);
                q.wake.wait(guard, [&] { return q.ended || q.head > q.tail; });
                if (q.ended && q.head == q.tail)
                    break;
                index = q.tail;
            }
            auto &slot = q.blocks[index % slots];
            arrived = slot.received;
            fe.decode(slot.fm);
            {
                std::lock_guard guard(q.m);
                ++q.tail;
            }
        }
    } catch (...) {
        q.fail(6);
    }
    q.done = true;
}

struct Engine {
    Channel src;
    Queue q;
    Ahead a;
    Mailbox out;
    std::atomic<bool> cancel{false}, finished{false};
    std::atomic<uint64_t> taken{0};
    std::thread worker;
    uint64_t frames = 0, losses = 0;
    void start(const std::string &dir, bool bench)
    {
        src.listenHere(dir);
        worker = std::thread([this, bench] {
            try {
                src.acceptStream(bench, cancel);
                if (src.stream >= 0)
                    run();
            } catch (...) {
                q.fail(1);
                src.abort();
            }
            src.closeListener();
            finished = true;
        });
    }
    void stop()
    {
        cancel = true;
        src.stop();
    }
    void abort()
    {
        cancel = true;
        src.abort();
        q.fail(12);
        a.wake.notify_all();
    }
    void join()
    {
        if (worker.joinable())
            worker.join();
    }
    ~Engine()
    {
        if (!finished)
            abort();
        join();
    }
    void run()
    {
        Picture next;
        Clock::time_point received{};
        uint64_t index = 0;
        kp::DecoderOpts opts;
        opts.fields = true;
        kp::PictureOpts pic;
        pic.comb = false;
        pic.smooth_lines = true;
        std::unique_ptr<kp::FrontEnd> fe;
        fe = std::make_unique<kp::FrontEnd>(
            40e6, 5e6,
            [&](const kp::Frame &f) {
                if (!f.finished() || f.width != 720 || (f.height != 484 && f.height != 576) || f.y0)
                    return;
                ++frames;
                const auto s = fe->stats();
                if (!s.acquisitions || s.acquiring || s.holding || s.lines <= 200 ||
                    s.lock_recent <= .6f || s.fields < s.fields_coasted + 2)
                    return;
                next.h = f.height;
                next.received = received;
                next.ordinal = index;
                next.colour = s.colour;
                next.lock = s.lock_recent;
                next.line = s.line_us;
                std::copy_n(f.data, 720 * f.height * 4, next.px.data());
                out.put(next);
            },
            opts, pic);
        std::thread dec, guard;
        try {
            dec =
                std::thread(video, std::ref(q), std::ref(*fe), std::ref(index), std::ref(received));
            guard = std::thread(guard_iq, std::ref(a), std::ref(q));
            read_iq(src, a, q, *fe, taken);
        } catch (...) {
            q.fail(17);
            a.wake.notify_all();
        }
        if (q.stop)
            src.abort();
        if (guard.joinable())
            guard.join();
        if (dec.joinable())
            dec.join();
        losses = fe->stats().losses;
        if (!q.stop && (q.head != q.tail || a.head != a.tail || a.head != q.head))
            q.fail(18);
    }
};

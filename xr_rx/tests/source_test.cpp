// SPDX-License-Identifier: GPL-2.0-only
// Linux, no sockets or hardware. A private POSIX shm fixture drives the real adapter.
#include "backends/xr1710g/source.h"
#include "w1700k_stream.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

void check(bool ok, const char *msg) {
    if (!ok) throw std::runtime_error(msg);
}
template<class Fn> void rejects(Fn fn) {
    try { fn(); }
    catch (const std::exception &) { return; }
    throw std::runtime_error("expected failure");
}

struct Fixture {
    static constexpr uint64_t cap = 8;
    static constexpr uint64_t bytes = 8192 + 4 * W1700K_STREAM_SLICE * cap;
    std::string name = "/test-xr-source-" + std::to_string(getpid());
    w1700k_stream_header *h;
    Fixture() {
        int fd = shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
        check(fd >= 0, "shm_open");
        void *p = ftruncate(fd, bytes) == 0 ?
            mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        ::close(fd);
        if (p == MAP_FAILED) {
            shm_unlink(name.c_str());
            throw std::runtime_error("fixture mapping failed");
        }
        h = static_cast<w1700k_stream_header *>(p);
        h->version = W1700K_STREAM_VERSION;
        h->header_bytes = W1700K_STREAM_HEADER_BYTES;
        h->slice_samples = W1700K_STREAM_SLICE;
        h->ring_slices = cap;
        h->tags_offset = W1700K_STREAM_HEADER_BYTES;
        h->samples_offset = 8192;
        h->total_bytes = bytes;
        h->magic = W1700K_STREAM_MAGIC;
        h->heartbeat_ns = w1700k_stream_now_ns();
    }
    ~Fixture() { munmap(h, bytes); shm_unlink(name.c_str()); }
    void put(uint64_t run, uint64_t idx, int16_t value, uint64_t kind = 0) {
        auto *p = w1700k_stream_slice(h, idx);
        p[0] = value;
        p[1] = -value;
        w1700k_stream_tags(h)[idx % cap] = w1700k_stream_tag(run, idx) | kind;
    }
    void publish(uint64_t run, uint64_t end) {
        h->run = run;
        h->newest = end;
        h->position_seq += 2;
        h->heartbeat_ns = w1700k_stream_now_ns();
    }
};

struct Capture {
    Fixture &f;
    sky::IqSource &source;
    std::vector<int> values{};
    std::vector<uint64_t> firsts{};
    unsigned stop_after = 4;
    sky::Sink sink() {
        return {this, [](const int16_t *iq, uint32_t n, uint64_t first, void *ctx) {
            auto &c = *static_cast<Capture *>(ctx);
            check(n == W1700K_STREAM_SLICE && iq[0] == -iq[1], "CS16 pair");
            c.values.push_back(iq[0]);
            c.firsts.push_back(first);
            if (c.firsts.size() == 3) {
                c.f.put(2, 0, 44);
                c.f.publish(2, 1);
            }
            if (c.firsts.size() == c.stop_after) c.source.cancel();
        }, [](void *ctx) { static_cast<Capture *>(ctx)->values.push_back(-1); }};
    }
};

} // namespace

int main() try {
    Fixture f;
    auto src = sky::make_xr1710g(f.name);
    constexpr sky::StreamConfig cfg{5'806'000'000ULL};
    rejects([&] { src->open({0}); });
    rejects([&] { src->open({cfg.center_hz, 160'000'000}); });
    rejects([&] { src->open({cfg.center_hz, sky::sample_rate, 1}); });
    f.h->radio_sample_rate = 160'000'000;
    rejects([&] { src->open(cfg); });
    f.h->radio_sample_rate = 0; // Unknown rate permitted with caller's declaration.
    f.h->ring_slices = 16;
    rejects([&] { src->open(cfg); });
    f.h->ring_slices = Fixture::cap;
    f.h->heartbeat_ns = 0;
    rejects([&] { src->open(cfg); });
    f.put(1, 0, 11);
    f.put(1, 1, 0, W1700K_STREAM_TAG_EVENT);
    f.put(1, 2, 22, W1700K_STREAM_TAG_FLAT);
    f.put(1, 3, 0, W1700K_STREAM_TAG_LOST);
    f.put(1, 4, 33);
    f.publish(1, 5);
    f.h->bytes = 400;
    f.h->datagrams = 4;
    f.h->before_start = 1;
    f.h->lost = 1;
    f.h->overruns = 1;
    check(!src->open(cfg).live_tuning, "fixed center");
    rejects([&] { src->tune(5'769'000'000ULL); });
    Capture c{f, *src};
    src->run(c.sink());
    const auto stats = src->close();
    check(stats.bytes == 400 && stats.packets == 4 && stats.filtered_packets == 1 &&
          stats.errors == 1, "publisher totals");
    check(c.values == std::vector<int>{11,22,-1,33,-1,44}, "event, lost, run change");
    check(c.firsts == std::vector<uint64_t>{0,2048,6144,8192}, "pair time");

    f.h->radio_sample_rate = sky::sample_rate;
    f.h->lost = f.h->overruns = 0;
    f.put(3, 10, 99); // slot 2 already holds a newer lap than the published frontier
    f.put(3, 3, 55);
    f.publish(3, 10);
    src->open(cfg);
    Capture delayed{f, *src};
    delayed.stop_after = 1;
    src->run(delayed.sink());
    check(delayed.values == std::vector<int>{-1,55}, "overwritten history");
    check(src->close().errors == 3, "two evicted slots and one mismatched tag");

    src->open(cfg);
    f.h->radio_sample_rate = 80'000'000;
    rejects([&] { src->run(c.sink()); });
    src->close();
    f.h->radio_sample_rate = sky::sample_rate;
    f.publish(4, 0);
    ++f.h->position_seq; // Simulate a crashed writer during publication.
    src->open(cfg);
    std::jthread cancel([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        src->cancel();
        src->cancel();
    });
    src->run(c.sink());
    cancel.join();
    src->close();
    check(!f.h->restart_requests && !f.h->flatten, "no control writes");
    std::cout << "PASS XR1710G read-only SkyTune source\n";
} catch (const std::exception &e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
}

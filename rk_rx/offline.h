// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "engine.h"
struct Replay {
    std::thread sender;
    std::atomic<bool> done{false}, requested{false};
    std::atomic<int> error{0};
    std::atomic<uint64_t> sent{0};
    void start(const std::string &file, const std::string &name, int fault = 0)
    {
        sender = std::thread([=, this] {
            cpu(3);
            int fd = -1;
            try {
                constexpr unsigned S = 1 << 25, packet = 4 * 4 * B;
                std::vector<char> raw(S);
                std::ifstream f(file, std::ios::binary);
                check(bool(f.read(raw.data(), S)) && f.peek() == EOF, "32 MiB replay");
                fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
                check(fd >= 0, "sender");
                int bytes = 1 << 20;
                setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes));
                timeval t{2, 0};
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
                sockaddr_un ad{};
                ad.sun_family = AF_UNIX;
                check(name.size() < sizeof(ad.sun_path), "socket path");
                std::strcpy(ad.sun_path, name.c_str());
                check(!::connect(fd, reinterpret_cast<sockaddr *>(&ad), sizeof(ad)), "viewer");
                struct ucred peer{};
                socklen_t n = sizeof(peer);
                check(getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &n) == 0 &&
                          peer.uid == getuid() && peer.pid == getpid(),
                      "peer");
                const auto start = Clock::now();
                for (uint64_t j = 0; j < 256ull * 1536; ++j) {
                    if (!(j % 2)) {
                        char b;
                        if (::recv(fd, &b, 1, MSG_DONTWAIT) == 0) {
                            requested = true;
                            break;
                        }
                    }
                    std::this_thread::sleep_until(start + std::chrono::nanoseconds(j * 819200));
                    auto *p = raw.data() + ((j * packet) % S);
                    unsigned left = packet;
                    if (fault == 1 && !j)
                        p[1] = char(0x80);
                    if (fault == 2 && j == 8)
                        left = 100;
                    while (left) {
                        auto w = ::send(fd, p, left, MSG_NOSIGNAL);
                        if (w < 0 && errno == EINTR)
                            continue;
                        check(w > 0, "closed");
                        p += w;
                        left -= w;
                        sent += w;
                    }
                    if (fault == 2 && j == 8)
                        break;
                }
            } catch (...) {
                error = 1;
            }
            if (fd >= 0)
                ::close(fd);
            done = true;
        });
    }
    ~Replay()
    {
        if (sender.joinable())
            sender.join();
    }
};

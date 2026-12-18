// SPDX-License-Identifier: GPL-2.0-only
// Fixed-frequency Linux receiver. Only the publisher owns a UDP socket.
#include "backends/xr1710g/source.h"
#include "w1700k_stream.h"
#include "hdz.h"
#include "video.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <complex>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> interrupted{false};
void on_signal(int) { interrupted.store(true, std::memory_order_relaxed); }

struct Options {
    std::string name = W1700K_STREAM_NAME;
    uint64_t center = 0, limit = 0;
    int offset = 0;
    bool analog = false, frames = false;
};

template<class T> T number(std::string_view s) {
    T value{};
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (error != std::errc{} || end != s.data() + s.size())
        throw std::invalid_argument("expected integer");
    return value;
}

Options parse(int argc, char **argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto value = [&]() {
            if (++i >= argc) throw std::invalid_argument("missing argument");
            return argv[i];
        };
        if (arg == "--center-hz") opt.center = number<uint64_t>(value());
        else if (arg == "--offset-hz") opt.offset = number<int>(value());
        else if (arg == "--pairs") {
            opt.limit = number<uint64_t>(value());
            if (!opt.limit) throw std::invalid_argument("expected positive pair count");
        } else if (arg == "--name") opt.name = value();
        else if (arg == "--analog") opt.analog = true;
        else if (arg == "--frames") opt.frames = true;
        else throw std::invalid_argument("unknown option " + std::string(arg));
    }
    if (!opt.center || opt.offset <= -20'000'000 || opt.offset >= 20'000'000)
        throw std::invalid_argument("declare a center frequency and an in-band offset");
    return opt;
}

class Video {
    const Options &opt;
    sky::IqSource &source;
    std::unique_ptr<hdz::Decoder> digital;
    std::unique_ptr<kp::FrontEnd> analog;
    std::vector<int16_t> probe;
    std::vector<kp::cf> samples;
    uint64_t pairs = 0, frames = 0, gaps = 0, previous_drops = 0;
    uint64_t previous_losses = 0, segment_frames = 0, unlocked = 0;
    int width = 0, height = 0;

    void frame(const uint8_t *pixels, int w, int h) {
        if (opt.frames) {
            if (frames && (w != width || h != height))
                throw std::runtime_error("picture size changed during raw video output");
            const size_t bytes = size_t(w) * h * 4;
            if (std::fwrite(pixels, 1, bytes, stdout) != bytes)
                throw std::runtime_error("video output failed");
        }
        width = w;
        height = h;
        ++frames;
        ++segment_frames;
    }
    void decode(const int16_t *data, size_t n) {
        if (opt.analog) {
            if (!analog) {
                analog = std::make_unique<kp::FrontEnd>(sky::sample_rate, opt.offset,
                    [this](const kp::Frame &f) { if (f.finished()) frame(f.data, f.width, f.height); });
            }
            samples.resize(n);
            for (size_t i = 0; i < n; ++i)
                samples[i] = {data[2*i] / 8192.f, data[2*i+1] / 8192.f};
            analog->feed(samples.data(), n);
            return;
        }

        // Keep the probe in the stream. A weak/empty prefix is not a video lock.
        if (!digital) {
            probe.insert(probe.end(), data, data + 2*n);
            if (probe.size() < 2*hdz::BandProbe::kPairs) return;
            n = probe.size()/2;
            data = probe.data();
            const auto band = hdz::band_shown(n, [data](size_t i) {
                return std::complex<float>(data[2*i], data[2*i+1]);
            });
            if (!band) {
                probe.clear();
                return;
            }
            digital = std::make_unique<hdz::Decoder>(
                hdz::DecoderOptions{double(opt.offset), 8, 1, *band});
        }
        digital->push(data, n, [this](const uint8_t *rgbx, const hdz::Mode &m) {
            frame(rgbx, m.w, m.h);
        });
        probe.clear();
        unlocked = digital->status().locked ? 0 : unlocked + n;
        // A new transmitter can use the other bandwidth without a UDP gap.
        if (unlocked >= sky::sample_rate / 2) reset(false);
    }
    void reset(bool gap) {
        if (analog) previous_losses += analog->stats().losses;
        segment_frames = unlocked = 0;
        if (digital) previous_drops += digital->status().dropped;
        digital.reset();
        analog.reset();
        probe.clear();
        if (gap) ++gaps;
    }

public:
    Video(const Options &o, sky::IqSource &s) : opt(o), source(s) {}
    sky::Sink sink() {
        return {this, [](const int16_t *iq, uint32_t n, uint64_t, void *ctx) {
            auto &self = *static_cast<Video *>(ctx);
            if (self.opt.limit) n = std::min<uint64_t>(n, self.opt.limit - self.pairs);
            self.decode(iq, n);
            self.pairs += n;
            if (self.opt.limit && self.pairs == self.opt.limit) self.source.cancel();
        }, [](void *ctx) { static_cast<Video *>(ctx)->reset(true); }};
    }
    int report(const sky::StreamStats &s) const {
        const auto h = digital ? digital->status() : hdz::Status{};
        const auto a = analog ? analog->stats() : kp::DecoderStats{};
        const bool locked = segment_frames && (opt.analog ? !a.acquiring : h.locked);
        const char *mode = !segment_frames ? "none" : opt.analog ? a.std_name : h.mode->name;
        auto &out = opt.frames ? std::cerr : std::cout;
        out << "{\"mode\":\"" << mode << "\",\"locked\":" << (locked ? "true" : "false")
            << ",\"frames\":" << frames << ",\"width\":" << width << ",\"height\":" << height
            << ",\"pairs\":" << pairs << ",\"gaps\":" << gaps
            << ",\"dropped\":" << previous_drops + h.dropped << ",\"analog_losses\":" << previous_losses + a.losses
            << ",\"filtered_packets\":" << s.filtered_packets << ",\"errors\":" << s.errors
            << ",\"packets\":" << s.packets << "}\n";
        return opt.limit && pairs != opt.limit ? 2 : locked ? 0 : 3;
    }
};
} // namespace

int main(int argc, char **argv) try {
    if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
        std::cerr << "skytune-xr --center-hz HZ [--offset-hz HZ] [--name /ring] "
                     "[--pairs N] [--analog] [--frames]\n"
                     "Declare a 40 MS/s single-chain input. No tuning. --frames writes RGBX.\n";
        return argc == 1 ? 2 : 0;
    }
    const auto opt = parse(argc, argv);
    auto source = sky::make_xr1710g(opt.name);
    source->open({opt.center, sky::sample_rate, 0});
    Video video(opt, *source);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::jthread monitor([&](std::stop_token stop) {
        while (!stop.stop_requested() && !interrupted)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (interrupted) source->cancel();
    });
    source->run(video.sink());
    monitor.request_stop();
    monitor.join();
    return video.report(source->close());
} catch (const std::exception &e) {
    std::cerr << "skytune-xr: " << e.what() << '\n';
    return 1;
}

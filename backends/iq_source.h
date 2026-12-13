// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace sky {
enum class Device { MT7921, XR1710G };
constexpr uint32_t sample_rate = 40'000'000;
constexpr uint32_t block_pairs = 65'536;

struct StreamConfig {
    uint64_t center_hz;
    uint32_t rate = sample_rate;
    unsigned chain = 0;
    int gain_preset = 1;
    bool suppress = true;
    bool mock = false;        // require the test DLL if set
    bool bench = false;       // require the specific tested adapter for hardware tests
};

struct SourceInfo {
    std::string name;
    bool live_tuning = false;
    uint32_t settling_pairs = 0;
};

struct StreamStats {
    uint64_t bytes = 0;
    uint64_t packets = 0;
    uint64_t errors = 0;
    uint64_t filtered_packets = 0;
};

// Serial calls from the stream thread. CS16 I,Q pairs in host order, 8192
// counts per unit. Borrowed data expires on return. first is a pair index,
// beginning at zero. Call gap() before the first block after lost continuity.
struct Sink {
    void *context;
    void (*samples)(const int16_t *iq, uint32_t pairs, uint64_t first, void *context);
    void (*gap)(void *context);
};

class IqSource {
public:
    virtual ~IqSource() = default;
    // Prepare the transport and accept the requested format or throw.
    // Do not start delivery before run() has installed its sink.
    virtual SourceInfo open(const StreamConfig &) = 0;
    virtual void run(Sink sink) = 0; // blocking, ends on cancel or throws
    virtual void tune(uint64_t center_hz) = 0; // control thread, during run
    virtual void cancel() noexcept = 0; // thread-safe and repeatable
    virtual StreamStats close() = 0; // after run has returned
};

// Selecting an unimplemented device must never open a different radio.
std::unique_ptr<IqSource> make_source(Device device);
} // namespace sky

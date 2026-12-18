// SPDX-License-Identifier: GPL-2.0-only
#include "source.h"
#include "w1700k_stream.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace sky {
namespace {

using Header = w1700k_stream_header;
constexpr uint32_t pairs = W1700K_STREAM_SLICE;
constexpr size_t slice_bytes = pairs * 2 * sizeof(int16_t);
static_assert(W1700K_STREAM_FULL_SCALE == 8192 && pairs <= block_pairs);

void check_layout(const Header &h, size_t size) {
    const auto n = h.ring_slices;
    // Check the complete ranges before deriving any pointers from the mapping.
    if (h.header_bytes != W1700K_STREAM_HEADER_BYTES || !n || (n & (n - 1)) ||
        h.tags_offset < h.header_bytes || h.tags_offset % alignof(uint64_t) ||
        h.samples_offset > size || h.samples_offset % alignof(int16_t) ||
        h.tags_offset > h.samples_offset ||
        n > (h.samples_offset - h.tags_offset) / sizeof(uint64_t) ||
        n > (size - h.samples_offset) / slice_bytes)
        throw std::runtime_error("XR1710G: invalid shared ring geometry");
}

void check_stream(const Header &h) {
    const auto heartbeat = w1700k_stream_load(&h.heartbeat_ns);
    const auto now = w1700k_stream_now_ns();
    if (!heartbeat || now < heartbeat || now - heartbeat >= 1'000'000'000ULL)
        throw std::runtime_error("XR1710G: w1700k-stream heartbeat expired");
    const auto rate = w1700k_stream_load(&h.radio_sample_rate);
    if (rate && rate != sample_rate)
        throw std::runtime_error("XR1710G: expected a 40 MS/s ring, no resampling enabled");
}

// Like w1700k_stream_position(), but return to the cancel/heartbeat checks
// if the publisher disappears with an odd position sequence.
bool position(const Header &h, uint64_t &run, uint64_t &end) {
    const auto seq = w1700k_stream_load(&h.position_seq);
    if (seq & 1) return false;
    run = w1700k_stream_load(&h.run);
    end = w1700k_stream_load(&h.newest);
    std::atomic_thread_fence(std::memory_order_acquire);
    return seq == w1700k_stream_load(&h.position_seq);
}

class XrSource final : public IqSource {
    std::string name_;
    Header *header_ = nullptr;
    size_t size_ = 0;
    std::atomic<bool> stop_{false};
    uint64_t reader_errors_ = 0;
    bool started_ = false;

    void unmap() noexcept {
        if (header_) munmap(header_, size_);
        header_ = nullptr;
    }

public:
    explicit XrSource(const std::string &name) : name_(name) {}
    ~XrSource() override { unmap(); }

    SourceInfo open(const StreamConfig &c) override {
        if (header_) throw std::logic_error("XR1710G: already open");
        if (!c.center_hz || c.rate != sample_rate || c.chain || c.mock || c.bench)
            throw std::invalid_argument("XR1710G: declare fixed center, single chain 0, 40 MS/s");
        if (name_.size() < 2 || name_[0] != '/' || name_.find('/', 1) != std::string::npos ||
            name_.find('\0') != std::string::npos)
            throw std::invalid_argument("XR1710G: invalid shared memory name");
        header_ = w1700k_stream_open(name_.c_str(), 0, &size_, nullptr);
        if (!header_) throw std::system_error(errno, std::generic_category(), name_);
        try {
            check_layout(*header_, size_);
            check_stream(*header_);
            started_ = false;
            stop_ = false;
            reader_errors_ = 0;
            return {"XR1710G w1700k-stream " + name_, false, 0};
        } catch (...) {
            unmap();
            throw;
        }
    }

    void run(Sink sink) override {
        if (!header_ || started_) throw std::logic_error("XR1710G: open before run");
        if (!sink.samples || !sink.gap) throw std::invalid_argument("XR1710G: missing sink callback");
        started_ = true;
        const Header &h = *header_;
        const uint64_t capacity = h.ring_slices;
        const uint64_t *tags = w1700k_stream_tags(&h);
        const auto *samples = w1700k_stream_slice(&h, 0);
        alignas(64) std::array<int16_t, 2 * pairs> block;
        uint64_t run = 0, cursor = 0, first = 0;
        bool interrupted = false;
        auto gap = [&] {
            if (!interrupted) sink.gap(sink.context);
            interrupted = true;
        };
        while (!stop_.load(std::memory_order_relaxed)) {
            check_stream(h);
            uint64_t current, end;
            if (!position(h, current, end) || !current || (current == run && cursor == end)) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                continue;
            }
            if (current != run) {
                if (run) gap();
                run = current;
                cursor = 0;
            }
            if (end < cursor) throw std::runtime_error("XR1710G: position regressed within a run");
            if (end == cursor) continue;
            if (end - cursor > capacity) {
                // The overwritten span may have contained events. Do not
                // invent a sample duration for it or replay the wrong lap.
                reader_errors_ += end - capacity - cursor;
                cursor = end - capacity;
                gap();
            }
            const uint64_t index = cursor++;
            const uint64_t slot = index & (capacity - 1);
            const uint64_t tag = w1700k_stream_load(tags + slot);
            const uint64_t expected = w1700k_stream_tag(run, index);
            if (tag == (expected | W1700K_STREAM_TAG_EVENT)) continue;
            if (tag == (expected | W1700K_STREAM_TAG_LOST)) {
                if (first) first += pairs;
                gap();
                continue;
            }
            if ((tag & ~W1700K_STREAM_TAG_FLAT) != expected) {
                ++reader_errors_;
                gap();
                continue;
            }
            std::memcpy(block.data(), samples + slot * 2 * pairs, slice_bytes);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (w1700k_stream_load(tags + slot) != tag) {
                ++reader_errors_;
                gap();
                continue;
            }
            if (stop_.load(std::memory_order_relaxed)) break;
            sink.samples(block.data(), pairs, first, sink.context);
            first += pairs;
            interrupted = false;
        }
    }

    void tune(uint64_t) override {
        throw std::logic_error("XR1710G: shared ring is fixed frequency and read-only");
    }
    void cancel() noexcept override { stop_ = true; }
    StreamStats close() override {
        if (!header_) return {};
        const Header &h = *header_;
        // Publisher counters are cumulative snapshots and can lag by 100 ms.
        // A socket drop can later cause a lost slot. This is an error sum,
        // not a count of unique missing packets. Overruns are already in lost.
        StreamStats stats;
        stats.bytes = w1700k_stream_load(&h.bytes);
        stats.packets = w1700k_stream_load(&h.datagrams);
        stats.filtered_packets = w1700k_stream_load(&h.before_start);
        stats.errors = reader_errors_ + w1700k_stream_load(&h.bad) + w1700k_stream_load(&h.pieces)
                     + w1700k_stream_load(&h.late) + w1700k_stream_load(&h.duplicates)
                     + w1700k_stream_load(&h.socket_drops) + w1700k_stream_load(&h.lost);
        unmap();
        return stats;
    }
};

}  // namespace

std::unique_ptr<IqSource> make_xr1710g() { return make_xr1710g(W1700K_STREAM_NAME); }
std::unique_ptr<IqSource> make_xr1710g(const std::string &name) { return std::make_unique<XrSource>(name); }
}  // namespace sky

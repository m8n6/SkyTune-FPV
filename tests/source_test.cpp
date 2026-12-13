// SPDX-License-Identifier: GPL-2.0-only
// Transport-neutral regression test. No USB access, input files or sockets.
#include "receiver.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace {
struct Trace {
    std::atomic<bool> stopped{false}, closed{false};
};
struct PacketSource final : sky::IqSource {
    Trace &trace;
    explicit PacketSource(Trace &t):trace(t) {}
    sky::SourceInfo open(const sky::StreamConfig &c) override {
        if(c.rate!=sky::sample_rate || c.center_hz!=5865000000ULL)
            throw std::runtime_error("Bad request");
        return {"test packets",false,0};
    }
    void run(sky::Sink sink) override {
        std::vector<int16_t> data(2*(sky::block_pairs+1));
        // Split an oversized packet, explicitly announce one gap with a
        // matching index jump, then signal another loss by index alone.
        sink.samples(data.data(),sky::block_pairs+1,0,sink.context);
        sink.gap(sink.context);
        sink.samples(data.data(),901,sky::block_pairs+11,sink.context);
        sink.samples(data.data(),100,sky::block_pairs+915,sink.context);
        for(int i=0;i<5000 && !trace.stopped;++i) std::this_thread::sleep_for(1ms);
    }
    void tune(uint64_t) override { throw std::logic_error("No live tuning"); }
    void cancel() noexcept override { trace.stopped=true; }
    sky::StreamStats close() override { trace.closed=true; return {}; }
};
}
int main() {
    try {
        auto unused=sky::make_source(sky::Device::XR1710G);
        return 1;
    } catch(const std::logic_error &e) {
        if(std::string(e.what()).find("XR1710G")==std::string::npos) return 2;
    }
    Trace t;
    rx::Receiver rx(rx::app_dir());
    rx::Config c; c.hdz=false; c.mhz=5865;
    rx.start(c,std::make_unique<PacketSource>(t));
    constexpr uint64_t count=sky::block_pairs+1002;
    for(int i=0;i<100 && rx.running() && rx.state().samples<count;++i)
        std::this_thread::sleep_for(10ms);
    std::this_thread::sleep_for(100ms);
    rx.stop();
    while(rx.running()) std::this_thread::sleep_for(5ms);
    auto s=rx.state();
    if(!t.stopped || !t.closed || s.error || s.samples!=count ||
       s.consumed!=count || s.gaps!=2 || s.overflow || s.frames) return 3;
    // Unsupported scan must fail before streaming.
    c.scan=true;
    rx.start(c,std::make_unique<PacketSource>(t));
    while(rx.running()) std::this_thread::sleep_for(5ms);
    if(!rx.state().error || rx.state().samples) return 4;
    std::puts("Source contract OK: packets, loss, cancellation, close, unsupported scan and XR1710G guard");
    return 0;
}

// SPDX-License-Identifier: GPL-2.0-only
// Offline only. Inject a tunable source so the real scanner and live handoff
// run on synthetic CS16 without loading a radio DLL.
#include "receiver.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace rx;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
class TestRadio final : public sky::IqSource {
    std::vector<int16_t> iq;
    const uint64_t station;
    const bool tone;
    std::atomic<uint64_t> center{0};
    std::atomic<bool> cancelled{false};
    std::atomic<unsigned>& closes;
    uint64_t sent=0;
public:
    TestRadio(const fs::path& path, unsigned mhz, bool mirror, bool toneOnly, std::atomic<unsigned>& count)
        : station(mhz*1000000ULL), tone(toneOnly), closes(count) {
        if(tone) return;
        std::ifstream file(path,std::ios::binary|std::ios::ate);
        const std::streamoff bytes=file.tellg();
        if(bytes<=0 || bytes%4) throw std::runtime_error("Expected a CS16 fixture");
        iq.resize(size_t(bytes)/2);
        if(!file.seekg(0).read(reinterpret_cast<char*>(iq.data()),bytes))
            throw std::runtime_error("Could not read fixture");
        if(mirror) for(size_t i=1;i<iq.size();i+=2)
            iq[i]=int16_t(std::min(32767,-int(iq[i])));
    }
    sky::SourceInfo open(const sky::StreamConfig& c) override {
        if(c.rate!=sky::sample_rate) throw std::runtime_error("Expected 40 MS/s");
        tune(c.center_hz);
        return {"Synthetic HDZero scan",true,2*sky::block_pairs};
    }
    void tune(uint64_t hz) override {center=hz;}
    void cancel() noexcept override {cancelled=true;}
    void run(sky::Sink sink) override {
        std::vector<int16_t> noise(2*sky::block_pairs);
        std::vector<int16_t> carrier(2*sky::block_pairs);
        uint64_t last=0;
        uint32_t seed=42;
        size_t pos=0;
        const auto start=Clock::now();
        while(!cancelled) {
            uint32_t n=sky::block_pairs;
            const int16_t* data;
            const uint64_t freq=center;
            if(tone && (freq==5806000000ULL || freq==5800000000ULL)) {
                // Same absolute 5806.039 MHz peak seen at two different LOs.
                if(last!=freq) {
                    last=freq;
                    const double step=2*std::numbers::pi*(5806039000.-freq)/sky::sample_rate;
                    for(size_t i=0;i<n;++i) {
                        carrier[2*i]=int16_t(800*std::cos(i*step));
                        carrier[2*i+1]=int16_t(800*std::sin(i*step));
                    }
                }
                data=carrier.data();
            } else if(!tone && station && freq==station) {
                n=uint32_t(std::min<size_t>(n,(iq.size()-pos)/2));
                data=iq.data()+pos;
                pos=(pos+2*n)%iq.size();
            } else {
                for(auto& x:noise) {
                    seed=1664525u*seed+1013904223u;
                    x=int16_t(int(seed>>24)-128);
                }
                data=noise.data();
            }
            sink.samples(data,n,sent,sink.context);
            sent+=n;
            std::this_thread::sleep_until(start+std::chrono::nanoseconds(sent*1000000000ULL/sky::sample_rate));
        }
    }
    sky::StreamStats close() override {
        ++closes;
        return {sent*4};
    }
};
}

int wmain(int argc, wchar_t** argv) try {
    const std::wstring mode=argc==3?argv[2]:L"";
    const bool cancel=mode==L"cancel", miss=mode==L"miss", analog=mode==L"analog";
    const bool tone=mode==L"tone";
    if(argc<2 || argc>3 || (!mode.empty() && !cancel && !miss && !analog && !tone && mode!=L"mirror" && mode!=L"1080")) {
        std::cerr<<"hdz_scan_test INPUT.cs16 [1080|mirror|miss|analog|tone|cancel]\n";
        return 2;
    }
    Config cfg;
    cfg.source=Source::Live;
    cfg.scan=cfg.hdz=true;
    cfg.mhz=5769;
    const bool mirrored=mode==L"mirror";
    const unsigned station=miss || cancel?0u:mirrored?5695u:5806u;
    std::atomic<unsigned> closes{0};
    Receiver receiver(app_dir());
    receiver.start(cfg,std::make_unique<TestRadio>(argv[1],station,mirrored,tone,closes));
    const auto deadline=Clock::now()+20s;
    bool cancelled=false, advanced=false;
    uint64_t first=0;
    while(receiver.running() && Clock::now()<deadline) {
        const auto s=receiver.state();
        if(cancel && s.scanning && s.scanIndex && s.samples) {
            cancelled=true;
            break;
        }
        if(s.found && !s.scanning && s.locked && s.picture && s.frames) {
            if(!first) first=s.frames;
            if(s.frames>first) {
                advanced=true;
                break;
            }
        }
        std::this_thread::sleep_for(5ms);
    }
    const bool timeout=Clock::now()>=deadline;
    receiver.stop();
    while(receiver.running()) std::this_thread::sleep_for(5ms);
    const auto s=receiver.state();
    std::wcout<<L"HDZero test "<<mode<<L" MHz="<<s.tunedMHz<<L" found="<<s.found
              <<L" scan="<<s.scanIndex<<L"/"<<s.scanTotal<<L" format="<<s.format
              <<L" frames="<<s.frames<<L" advanced="<<advanced<<L" noSignal="<<s.noSignal
              <<L" toneMHz="<<s.toneMHz<<L" cancelled="<<cancelled<<L" timeout="<<timeout<<L" closes="<<closes.load()<<std::endl;
    if(s.error) {std::wcerr<<s.detail<<std::endl; return 3;}
    if(timeout || closes!=1 || s.scanning || !s.samples) return 4;
    if(miss || analog || cancel || tone) {
        if(s.found || s.frames || s.picture || s.locked) return 5;
        if(s.toneMHz!=(tone?5806u:0u)) return 11;
        if(cancel) return cancelled && !s.noSignal?0:6;
        return s.noSignal && s.scanTotal && s.scanIndex==s.scanTotal?0:7;
    }
    if(mode==L"1080" && (s.format!=L"1080p30" || !s.picture || !s.picture->widescreen ||
        s.picture->w!=1440 || s.picture->h!=1080 || s.dropped>1 || s.gaps || s.overflow)) return 10;
    return advanced && s.found && !s.noSignal && s.tunedMHz==station && s.selectedMirror==mirrored?0:8;
} catch(const std::exception& e) {
    std::cerr<<"HDZero scan test failed: "<<e.what()<<'\n';
    return 9;
}

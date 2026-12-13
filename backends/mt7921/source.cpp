// SPDX-License-Identifier: GPL-2.0-only
#include "../iq_source.h"
#include "receiver.h"
#include "birriasdr.h"

#include <windows.h>
#include <atomic>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace {
struct Library {
    HMODULE h;
    Library() : h(LoadLibraryExW((rx::app_dir()/L"birriasdr.dll").c_str(), nullptr,
                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        if(!h) {
            const auto error=GetLastError();
            throw std::runtime_error("birriasdr.dll / USB dependency missing (Windows "+
                                     std::to_string(error)+")");
        }
    }
    Library(const Library &)=delete;
    Library &operator=(const Library &)=delete;
    ~Library(){FreeLibrary(h);}

    template<class F> F symbol(const char *name) {
        auto fn=reinterpret_cast<F>(GetProcAddress(h,name));
        if(!fn) throw std::runtime_error(std::string("Missing export: ")+name);
        return fn;
    }
};

struct Api : Library {
#define BIND(fn) decltype(&birriasdr_##fn) fn = symbol<decltype(&birriasdr_##fn)>("birriasdr_" #fn)
    BIND(get_version); BIND(get_device_count); BIND(get_device_info); BIND(strerror);
    BIND(open); BIND(close); BIND(set_center_freq); BIND(set_sample_rate);
    BIND(set_tuner_gain_mode); BIND(set_gain_codes); BIND(set_packet_detect_suppression);
    BIND(set_receive_chain); BIND(set_recovery); BIND(read_async); BIND(cancel_async);
    BIND(get_stream_stats);
#undef BIND
    void check(int rc,const char *stage) const {
        if(rc<0) throw std::runtime_error(std::string(stage)+" ("+std::to_string(rc)+") "+strerror(rc));
    }
};

std::wstring wide(const char *s) {
    std::wstring result;
    if(s) while(*s) result.push_back(static_cast<unsigned char>(*s++));
    return result;
}
} // namespace

namespace rx {
std::wstring check_backend() {
    try {Api a; return L"BirriaSDR  "+wide(a.get_version());}
    catch(const std::exception &e) {return L"USB DLL  ·  "+wide(e.what());}
}
} // namespace rx

namespace sky {
namespace {
using namespace std::chrono_literals;

class MT7921 final : public IqSource {
    Api api;
    birriasdr_dev_t *dev=nullptr;
    // Keep the handle alive for control operations. The blocking USB read
    // never holds this mutex. Only the owner of run() accesses sink/error.
    std::mutex control;
    bool running=false;
    std::atomic<bool> cancelled{false};
    Sink sink{};
    std::exception_ptr error;

    template<class Deliver> void callback(Deliver deliver) noexcept {
        if(!cancelled) {
            try {deliver(); return;}
            catch(...) {error=std::current_exception(); cancelled=true;}
        }
        // Also covers a stop in the small window between starting run()
        // and read_async() accepting requests. Never unwind across C.
        api.cancel_async(dev);
    }
public:
    ~MT7921() override {
        // As with close(), the stream owner joins run() before destruction.
        if(dev) api.close(dev);
    }

    SourceInfo open(const StreamConfig &cfg) override {
        std::lock_guard lock(control);
        if(dev) throw std::logic_error("MT7921 is already open");
        if(cfg.rate!=sample_rate || cfg.chain>1 || cfg.gain_preset<0 || cfg.gain_preset>4)
            throw std::invalid_argument("Invalid MT7921 rate, chain or gain");
        const char *version=api.get_version();
        if(!version || cfg.mock!=std::string_view(version).starts_with("MOCK"))
            throw std::runtime_error("Wrong USB backend (mock / real)");

        const int count=api.get_device_count();
        api.check(count,"USB enumeration");
        int selected=-1;
        birriasdr_device_info info{};
        for(int i=0;i<count;++i) {
            birriasdr_device_info item{};
            api.check(api.get_device_info(i,&item),"USB inspection");
            if(item.chipset!=BIRRIASDR_CHIP_MT7921 || !(item.capabilities&BIRRIASDR_CAP_RX)) continue;
            if(selected>=0) throw std::runtime_error("Connect only one MT7921 USB receiver");
            selected=i;
            info=item;
        }
        if(selected<0) throw std::runtime_error("No MT7921 USB receiver. Check USB 3 and the interface driver");
        if(cfg.bench && (info.vid!=0x0e8d || info.pid!=0x7961))
            throw std::runtime_error("Wrong USB ID");
        SourceInfo result{info.name, (info.capabilities&BIRRIASDR_CAP_LIVE_TUNING)!=0, 32*block_pairs};
        birriasdr_dev_t *d=nullptr;
        api.check(api.open(&d,selected),"open");
        try {
            api.check(api.set_sample_rate(d,cfg.rate),"sample rate");
            api.check(api.set_center_freq(d,cfg.center_hz),"tune");
            if(cfg.chain) api.check(api.set_receive_chain(d,cfg.chain),"chain");
            if(cfg.suppress) api.check(api.set_packet_detect_suppression(d,1),"suppress");
            if(cfg.gain_preset) {
                constexpr birriasdr_gain presets[]={{0,0,0},{5,7,0},{4,4,0},{5,8,0},{5,14,0}};
                api.check(api.set_tuner_gain_mode(d,1),"gain mode");
                api.check(api.set_gain_codes(d,&presets[cfg.gain_preset]),"gain codes");
            }
            api.check(api.set_recovery(d,3,[](const birriasdr_recovery_event *,void *ctx){
                auto &self=*static_cast<MT7921 *>(ctx);
                self.callback([&]{self.sink.gap(self.sink.context);});
            },this),"recovery");
        } catch(...) {
            api.close(d);
            throw;
        }
        dev=d;
        cancelled=false;
        return result;
    }

    void run(Sink target) override {
        {
            std::lock_guard lock(control);
            if(!dev || running) throw std::logic_error("MT7921 stream not ready");
            if(cancelled) return;
            if(!target.samples || !target.gap) throw std::invalid_argument("Missing IQ sink");
            sink=target;
            error=nullptr;
            running=true;
        }
        const int rc=api.read_async(dev,[](const int16_t *iq,uint32_t n,uint64_t first,void *ctx) {
            auto &self=*static_cast<MT7921 *>(ctx);
            self.callback([&]{self.sink.samples(iq,n,first,self.sink.context);});
        },this,0,block_pairs);
        std::lock_guard lock(control);
        running=false;
        sink={};
        if(error) std::rethrow_exception(error);
        api.check(rc,"stream");
        if(!cancelled) throw std::runtime_error("USB stream ended");
    }

    void tune(uint64_t center_hz) override {
        for(int attempt=0;attempt<10;++attempt) {
            {
                std::lock_guard lock(control);
                if(cancelled) return;
                if(!dev || !running) throw std::logic_error("MT7921 stream not active");
                const int rc=api.set_center_freq(dev,center_hz);
                if(rc!=BIRRIASDR_ERROR_BUSY || attempt==9) {
                    api.check(rc,"live tuning");
                    return;
                }
            }
            std::this_thread::sleep_for(10ms);
        }
    }

    void cancel() noexcept override {
        std::lock_guard lock(control);
        cancelled=true;
        if(running) api.cancel_async(dev);
    }

    StreamStats close() override {
        std::lock_guard lock(control);
        if(running) throw std::logic_error("Join MT7921 stream before closing");
        if(!dev) return {};
        birriasdr_stream_stats stats{};
        int status=api.get_stream_stats(dev,&stats);
        // The driver frees the idle handle even if its final reset fails.
        const int rc=api.close(std::exchange(dev,nullptr));
        api.check(rc,"close");
        api.check(status,"stream stats");
        return {stats.usb_bytes,stats.packets,stats.dma_errors,0};
    }
};
} // namespace

std::unique_ptr<IqSource> make_mt7921() {return std::make_unique<MT7921>();}
} // namespace sky

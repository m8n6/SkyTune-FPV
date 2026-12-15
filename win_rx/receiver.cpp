#include "receiver.h"
#include "analog_scan.h"
#include "spectrum.h"
#include "video.h"
#include "hdz.h"
#include "band.h"
#include <exception>
#include <windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace rx {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr unsigned FS = sky::sample_rate, BLOCK = sky::block_pairs;
constexpr size_t CAP = 64;
// HDZero VTX channels (docs.hd-zero.com/vtx-general). Keep the requested
// centre first so the first dwell also waits for the stream to start.
static std::vector<unsigned> hdz_centres(unsigned start) {
    std::vector<unsigned> order{start};
    for(char group:std::string_view("REFL")) for(auto &ch:kp::fpv_channels()) {
        std::string_view name(ch.name);
        if(name.front()!=group || ch.mhz==start) continue;
        if(group=='E' && name!="E1") continue;
        if(group=='F' && name!="F1" && name!="F2" && name!="F4") continue;
        order.push_back(unsigned(ch.mhz));
    }
    return order;
}
// A tone can raise the input level dramatically without carrying OFDM.
// Report it only as an unverified hint, never as a successful scan.
static double tone_mhz(std::ostream *log,unsigned mhz,const int16_t *iq) {
    constexpr int bins=2048;
    std::vector<kp::cf> x(BLOCK);
    kp::cf sum{};
    for(size_t i=0;i<x.size();++i) {
        x[i]={iq[2*i]/8192.f,iq[2*i+1]/8192.f};
        sum+=x[i];
    }
    for(auto &v:x) v-=sum/float(x.size());
    kp::Psd psd(bins);
    psd.add(x.data(),x.size());
    const auto d=psd.db();
    const auto peak=std::max_element(d.begin(),d.end());
    std::array<double,40> power{};
    double total=0;
    for(int i=0;i<bins;++i) {
        const double e=std::pow(10.,d[i]/10.);
        power[i*40/bins]+=e; total+=e;
    }
    const double offset=(peak-d.begin()-bins/2)*40./bins;
    const double fraction=std::pow(10.,*peak/10.)/total;
    if(log) {
        *log<<"hdz_psd mhz="<<mhz<<" peak_khz="<<std::lround(offset*1000.)
            <<" peak_pct="<<100.*fraction<<" relative_db_1mhz=";
        for(auto e:power) *log<<std::lround(10*std::log10(e/total))<<',';
        *log<<'\n';
    }
    return fraction>.02 && std::abs(offset)<17 ? mhz+offset : 0.;
}
// Keep the selected frequency first. A 20 MHz error puts the signal right
// on the Nyquist boundary of this adapter. Probe both sides explicitly.
static std::vector<unsigned> scan_centres(unsigned start) {
    std::vector<unsigned> order;
    auto add=[&](unsigned f) {
        if(f>=5300 && f<=5990 && std::find(order.begin(),order.end(),f)==order.end())
            order.push_back(f);
    };
    add(start); add(start-20); add(start+20);
    for(unsigned f=5720; f<=5880; f+=20) add(f);
    for(char band:std::string("RABE")) for(auto &ch:kp::fpv_channels())
        if(ch.name[0]==band) add(unsigned(ch.mhz));
    for(auto &ch:kp::fpv_channels()) if(ch.name[0]=='L') add(unsigned(ch.mhz));
    auto sorted=order;
    std::sort(sorted.begin(),sorted.end());
    for(size_t i=1;i<sorted.size();++i) {
        auto gap=sorted[i]-sorted[i-1];
        unsigned divisions=(gap+15)/16;
        for(unsigned j=1;j<divisions;++j) add(sorted[i-1]+j*gap/divisions);
    }
    return order;
}

static bool video_lock(const kp::DecoderStats &s) {
    return s.acquisitions && !s.acquiring && !s.holding && s.lines>200 &&
           s.lock_recent>.60f && s.fields>s.fields_coasted;
}
fs::path app_dir() {
    std::wstring s(32768, 0);
    s.resize(GetModuleFileNameW(nullptr, s.data(), DWORD(s.size())));
    return fs::path(s).parent_path();
}
static std::wstring widen(const char *s) {
    if (!s) return L"";
    std::wstring w;
    for (; *s; ++s) w += wchar_t((unsigned char)*s);
    return w;
}
static std::wstring stamp() {
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t s[72]{};
    swprintf_s(s, L"%04d%02d%02d-%02d%02d%02d-%03d-%lu", t.wYear,t.wMonth,t.wDay,
               t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,GetCurrentProcessId());
    return s;
}
bool save_bitmap(const fs::path &path, const Picture &image) {
    if (!image.w || !image.h) return false;
    BITMAPFILEHEADER bf{}; BITMAPINFOHEADER bi{};
    bi.biSize=sizeof bi; bi.biWidth=image.w; bi.biHeight=-image.h;
    bi.biPlanes=1; bi.biBitCount=32; bi.biSizeImage=DWORD(image.bgra.size()*4);
    bf.bfType=0x4D42; bf.bfOffBits=sizeof bf+sizeof bi; bf.bfSize=bf.bfOffBits+bi.biSizeImage;
    std::ofstream f(path, std::ios::binary);
    f.write((const char*)&bf,sizeof bf); f.write((const char*)&bi,sizeof bi);
    f.write((const char*)image.bgra.data(),bi.biSizeImage);
    f.close(); return !!f;
}

// Keep the ADC callback independent of image conversion, disk latency and the UI.
// 64 x 65536 samples = 105 ms of headroom. On overload, abandon stale work.
struct Block { std::array<int16_t, 2*BLOCK> iq; unsigned n; bool gap; };
struct Receiver::Impl {
    fs::path root;
    Config cfg;
    std::atomic<bool> quit{false}, active{false}, wantIQ{false}, finished{false};
    std::atomic<uint64_t> received{0}, gaps{0}, overflow{0};
    std::thread worker;
    std::mutex sm, qm, dm;
    State st;
    std::condition_variable ready;
    std::unique_ptr<Block[]> ring;
    size_t head=0, fill=0;
    bool discontinuity=false, discard=false;
    uint64_t expected=0;
    Clock::time_point firstArrival{},lastArrival{};
    unsigned firstCount=0;
    sky::IqSource *source=nullptr; // valid under dm during run()
    unsigned settle=0;
    std::unique_ptr<sky::IqSource> provided;
    std::ofstream log;
    std::unique_ptr<kp::FrontEnd> analog;
    std::unique_ptr<hdz::Decoder> hd;
    hdz::Band band=hdz::Band::Wide;
    hdz::BandProbe probe;
    std::vector<int16_t> prefix;
    std::vector<kp::cf> floats;
    std::shared_ptr<Picture> spare;
    uint64_t consumed=0, nframes=0, blanks=0, dropped=0, zeros=0;
    Clock::time_point lastReport{};
    double level=-120, peak=-120, ac=-120, dc=-120, clipped=0;
    Clock::time_point lastPicture{};
    std::wstring format;

    std::unique_ptr<int16_t[]> capture;
    unsigned recorded=0;
    std::atomic<bool> writing{false};
    std::thread writer;
    explicit Impl(fs::path folder):root(std::move(folder)) {}
    void phase(std::wstring p, std::wstring detail=L"", bool err=false) {
        std::lock_guard l(sm); st.phase=std::move(p); st.detail=std::move(detail); st.error=err;
    }
    void record_status(const std::wstring &s) {std::lock_guard l(sm); st.capture=s;}
    void picture(const uint8_t *p, int width, int height, const char *mode, bool wide=false) {
        if (spare.use_count()!=1) spare=std::make_shared<Picture>();
        auto &out=*spare;
        out.w=width; out.h=height; out.widescreen=wide; out.bgra.resize(size_t(width)*height);
        for(size_t i=0;i<out.bgra.size();++i) {
            uint32_t x; memcpy(&x,p+4*i,4);
            out.bgra[i]=0xff000000 | (x & 0xff00) | ((x & 0xff)<<16) | ((x>>16)&255);
        }
        ++nframes; format=widen(mode); lastPicture=Clock::now();
        std::lock_guard l(sm);
        if(nframes==1 && hd) st.droppedBeforePicture=dropped+hd->status().dropped;
        std::shared_ptr<const Picture> old=std::move(st.picture);
        st.picture=std::move(spare);
        spare=std::const_pointer_cast<Picture>(std::move(old));
        st.frames=nframes; st.format=format;
    }
    void clear_decoders() {
        if(hd) dropped+=hd->status().dropped;
        hd.reset(); analog.reset(); probe={}; prefix.clear(); zeros=0;
        band=hdz::Band::Wide;
        std::lock_guard l(sm); st.locked=false; st.colour=false; st.line=st.syncSnr=0;
        st.picture.reset();
    }
    void init_hdz(hdz::Band b) {
        if(hd) dropped+=hd->status().dropped;
        band=b;
        hd=std::make_unique<hdz::Decoder>(hdz::DecoderOptions{cfg.offsetKHz*1000.,8,1,band});
    }
    void decode(const int16_t *p, size_t n) {
        if(!cfg.hdz) {
            if(!analog) analog=std::make_unique<kp::FrontEnd>(FS, cfg.offsetKHz*1000.,
                [this](const kp::Frame &f) { if(f.finished() && video_lock(analog->stats())) picture(f.data,f.width,f.height,
                        f.height==576?"PAL":"NTSC"); });
            floats.resize(n);
            for(size_t i=0;i<n;++i) floats[i]={float(p[i*2])/8192.f,float(p[i*2+1])/8192.f};
            analog->feed(floats.data(),n);
            return;
        }
        if(!hd) {
            prefix.insert(prefix.end(),p,p+2*n);
            if(prefix.size()<2*hdz::BandProbe::kPairs) return;
            p=prefix.data(); n=prefix.size()/2;
            auto at=[p](size_t i){return std::complex<float>(p[2*i],p[2*i+1]);};
            init_hdz(hdz::band_shown(n,at).value_or(hdz::Band::Wide));
        } else if(!hd->status().locked) {
            auto next=probe.push(band,p,nullptr,n);
            if(next!=band) init_hdz(next);
        } else probe.locked();
        hd->push(p,n,[this](const uint8_t *rgb,const hdz::Mode &m){
            const auto aspect=hdz::picture_aspect(m,hd->osd());
            picture(rgb,m.w,m.h,m.name,aspect && std::string_view(aspect)=="16:9");
        });
        prefix.clear();
    }
    void report(bool force=false) {
        const auto now=Clock::now();
        if(!force && now-lastReport<80ms) return;
        const bool logNow=force || std::chrono::duration_cast<std::chrono::seconds>(
             now.time_since_epoch())!=std::chrono::duration_cast<std::chrono::seconds>(lastReport.time_since_epoch());
        lastReport=now;
        std::lock_guard l(sm);
        st.samples=received.load(); st.consumed=consumed; st.gaps=gaps.load(); st.overflow=overflow.load();
        st.dropped=dropped; st.blanks=blanks; st.level=level; st.peak=peak;
        if(!st.scanning && consumed) {st.ac=ac; st.dc=dc; st.clipped=clipped;}
        if(hd) {
            auto s=hd->status(); st.evm=s.evm_db; st.locked=s.locked; st.ppm=s.clock_ppm;
            st.carrier=s.carrier_hz; st.dropped+=s.dropped;
        } else if(analog) {
            auto s=analog->stats(); st.locked=video_lock(s);
            st.line=s.lock_recent*100.; st.colour=st.locked && s.colour; st.syncSnr=s.sync_snr;
            if(!st.locked && now-lastPicture>300ms) st.picture.reset();
        }
        if(logNow && log) log << GetTickCount64()<<" in="<<st.samples<<" dsp="<<consumed<<" frames="<<nframes
            <<" lock="<<st.locked<<" dropped="<<st.dropped<<" gap="<<st.gaps<<" overflow="<<st.overflow
            <<" blanks24="<<blanks<<" rms_dbfs="<<level<<" peak_dbfs="<<peak
            <<" evm="<<st.evm<<" ppm="<<st.ppm<<" hz="<<st.carrier<<" hsync="<<st.line
            <<" colour="<<st.colour<<" sync_snr="<<st.syncSnr<<" ac_dbfs="<<st.ac<<" dc_dbfs="<<st.dc
            <<" tuned_mhz="<<st.tunedMHz<<" burst_err="<<(analog?analog->stats().burst_err:0)
            <<" near_rail="<<st.clipped<<std::endl;
    }
    void handleIQ(const Block &b) {
        if(wantIQ.exchange(false) && !writing && !capture) {
            if(writer.joinable()) writer.join();
            capture.reset(new(std::nothrow) int16_t[2*FS]);
            if(!capture) {record_status(L"录制内存不足"); return;}
            recorded=0; record_status(L"正在缓存 1 秒 IQ");
        }
        if(!capture) return;
        if(b.gap && recorded) {
            capture.reset(); recorded=0; record_status(L"采集中断，未保存"); return;
        }
        unsigned n=std::min(FS-recorded,b.n);
        memcpy(capture.get()+2*recorded,b.iq.data(),4*n); recorded+=n;
        if(recorded==FS) {
            fs::path path=root/L"captures"/((cfg.mock?L"mock-":L"")+stamp()+L"-"+std::to_wstring(cfg.mhz)+
                                         (cfg.hdz?L"-hdz":L"-analog")+L"-40M.cs16");
            writing=true; record_status(L"正在写入 IQ");
            writer=std::thread([this,path,buf=std::move(capture)]{
                std::error_code ec; fs::create_directories(path.parent_path(),ec);
                auto partial=path; partial+=L".part";
                std::ofstream f(partial,std::ios::binary);
                if(f) f.write(reinterpret_cast<const char*>(buf.get()),4*FS);
                f.close();
                bool ok=false;
                if(f) {
                    auto info=path; info.replace_extension(".txt");
                    std::ofstream meta(info);
                    meta<<"CS16 LE IQ unshifted, 40000000 pairs, Fs=40000000\nsource="<<(cfg.mock?"MOCK":cfg.device==sky::Device::MT7921?"MT7921":"XR1710G")<<" center_MHz="<<cfg.mhz
                        <<" offset_kHz="<<cfg.offsetKHz<<" chain="<<cfg.chain<<" gainPreset="<<cfg.gain
                        <<" raw_not_mirrored=1 mirror_for_decode="<<cfg.mirror<<" pd_suppress="<<cfg.suppress<<"\n";
                    meta.close();
                    if(meta) { fs::rename(partial,path,ec); ok=!ec; }
                }
                record_status(ok?L"已保存至 captures":L"保存失败，请检查磁盘"); writing=false;
            });
        }
    }
    void process(Block &b) {
        if(b.gap) clear_decoders();
        if(cfg.source==Source::Live) handleIQ(b);
        auto p=b.iq.data();
        uint64_t power=0; int maxv=0; int64_t si=0,sq=0; unsigned nearRail=0;
        for(unsigned i=0;i<b.n;++i) {
            const int x=p[2*i],y=p[2*i+1];
            if(cfg.mirror) p[2*i+1]=int16_t(std::min(32767,-y));
            if(!(x|y)) {if(++zeros==24) ++blanks;} else zeros=0;
            if((i&15)==0) {
                si+=x; sq+=y; power+=int64_t(x)*x+int64_t(y)*y;
                const int amplitude=std::max(abs(x),abs(y));
                maxv=std::max(maxv,amplitude); nearRail+=(amplitude>=8000);
            }
        }
        const double count=(b.n+15)/16;
        clipped+=.05*(nearRail/count-clipped);
        const double total=power/(count*8192*8192);
        const double mean=(double(si)*si+double(sq)*sq)/(count*count*8192*8192);
        level=10*log10(std::max(1e-12,total));
        ac=10*log10(std::max(1e-12,total-mean)); dc=10*log10(std::max(1e-12,mean));
        peak=20*log10(std::max(1e-6,maxv/8192.));
        decode(p,b.n); consumed+=b.n; report();
    }

    void push(const int16_t *p, uint32_t n, uint64_t first) {
        if(quit) return;
        lastArrival=Clock::now();
        if(!firstCount) {firstArrival=lastArrival;firstCount=n;}
        if(first!=expected && !discontinuity) { ++gaps; discontinuity=true; }
        expected=first+n; received+=n;
        while(n) {
            const unsigned count=std::min(n,BLOCK);
            {
                std::lock_guard lock(qm);
                if(discard) return;
                if(fill==CAP) { overflow+=fill; fill=0; discontinuity=true; }
                auto &slot=ring[(head+fill)%CAP];
                memcpy(slot.iq.data(),p,count*4); slot.n=count;
                slot.gap=discontinuity; discontinuity=false;
                ++fill;
            }
            ready.notify_one(); n-=count; p+=2*count;
        }
    }
    void cancel() {
        quit=true; ready.notify_one();
        std::lock_guard lock(dm);
        if(source) source->cancel();
    }
    // Only the consumer touches the tuner. During calibration and DSP analysis
    // Input callbacks continue draining the device, without queueing stale IQ.
    void drain(bool drop) {
        std::lock_guard lock(qm);
        discard=drop;
        head=fill=0;
    }
    bool scan_read(std::vector<int16_t>& out,size_t pairs,unsigned skip) {
        out.resize(pairs*2);
        size_t pos=0;
        const auto deadline=Clock::now()+1800ms;
        drain(false);
        while(pos<pairs || skip) {
            std::unique_lock lock(qm);
            if(!ready.wait_until(lock,deadline,[&]{return fill || quit || finished;}) ||
               Clock::now()>=deadline) throw std::runtime_error("Scan: timed out waiting for continuous IQ");
            if(quit) return false;
            if(finished) throw std::runtime_error("Scan: IQ stream ended");
            auto &b=ring[head];
            if(b.gap) {pos=0; skip=settle;}
            const unsigned from=std::min(b.n,skip);
            skip-=from;
            const size_t n=std::min<size_t>(b.n-from,pairs-pos);
            if(n) memcpy(out.data()+2*pos,b.iq.data()+2*from,4*n);
            pos+=n;
            --fill; head=(head+1)%CAP;
        }
        if(pairs) drain(true);
        return !quit;
    }
    bool search_hdz(sky::IqSource &radio) {
        const auto all=hdz_centres(cfg.mhz);
        std::vector<double> tones;
        std::vector<int16_t> iq;
        {
            std::lock_guard l(sm);
            st.scanning=true; st.scanTotal=unsigned(all.size()); st.phase=L"搜索 HDZero";
            st.detail=L"检测宽带和窄带信号，解出至少两帧后开始播放";
        }
        for(unsigned f:all) {
            if(quit) return false;
            if(f!=cfg.mhz) radio.tune(f*1000000ULL);
            {std::lock_guard l(sm); ++st.scanIndex; st.tunedMHz=f;}
            // Allow a partial frame and mode acquisition before the two
            // confirmation frames, even with a 30 fps camera (~197 ms).
            if(!scan_read(iq,120*BLOCK,settle+2*BLOCK)) return false;
            const auto p=survey_analog(iq.data(),iq.size()/2);
            const double tone=tone_mhz(cfg.bench && log?&log:nullptr,f,iq.data()+iq.size()/2);
            if(tone) {
                // Cross-check the absolute peak at two distinct LO settings.
                // A fixed baseband spur moves when the tuner moves.
                const auto ch=kp::nearest_channel(tone,.25);
                if(ch && std::find(all.begin(),all.end(),unsigned(ch->mhz))!=all.end() &&
                   std::any_of(tones.begin(),tones.end(),[=](double prev){return std::abs(prev-tone)<.08;})) {
                    std::lock_guard l(sm);
                    st.toneMHz=unsigned(ch->mhz);
                    if(log) log<<"tone_only_candidate mhz="<<ch->mhz<<" measured="<<tone<<std::endl;
                }
                tones.push_back(tone);
            }
            {std::lock_guard l(sm); st.ac=p.acDbfs; st.dc=p.dcDbfs; st.clipped=p.clipped;}
            // Remove DC for prefix detection. A cyclic prefix also shows on
            // neighbouring channels and survives IQ inversion. It is only a
            // hint for the decoder, never sufficient to select a frequency.
            constexpr size_t count=hdz::BandProbe::kPairs;
            // Sample at the beginning, middle and end. A brief burst of
            // unrelated RF should not decide the OFDM mode.
            std::array<double,3> w{},n{},power{};
            for(size_t k=0;k<3;++k) {
                const auto base=iq.data()+k*(iq.size()/2-count);
                std::complex<double> sum{};
                auto at=[&](size_t i){return std::complex<float>(base[2*i],base[2*i+1]);};
                for(size_t i=0;i<count;++i) {
                    const auto x=at(i);
                    sum+=x; power[k]+=std::norm(x);
                }
                const std::complex<float> mean(sum/double(count));
                power[k]=10*std::log10(std::max(1e-12,(power[k]/count-std::norm(mean))/(8192.*8192.)));
                auto sample=[&](size_t i){return at(i)-mean;};
                w[k]=hdz::prefix_score(count,hdz::Band::Wide,sample);
                n[k]=hdz::prefix_score(count,hdz::Band::Narrow,sample);
            }
            std::sort(w.begin(),w.end()); std::sort(n.begin(),n.end());
            const double wide=w[1], narrow=n[1];
            if(log) log<<"hdz_survey mhz="<<f<<" wide="<<wide<<" narrow="<<narrow
                       <<" ac="<<p.acDbfs<<" dc="<<p.dcDbfs<<" clipped="<<p.clipped
                       <<" windows="<<power[0]<<","<<power[1]<<","<<power[2]
                       <<" peak_cp="<<std::max(w[2],n[2])<<" contrast="<<p.snr<<std::endl;
            const auto shown=hdz::band_of(wide,narrow);
            auto first=shown.value_or(narrow>wide?hdz::Band::Narrow:hdz::Band::Wide);
            bool inverted=false;
            const bool checkBoth=tone || std::max(wide,narrow)>=.1 || p.snr>=3;
            for(auto b:{first,hdz::other(first)}) {
                if(b!=first && (shown || !checkBoth)) break;
                for(bool mirror:{cfg.mirror,!cfg.mirror}) {
                    if(quit) return false;
                    if(mirror!=cfg.mirror && !checkBoth) break;
                    if(inverted!=mirror) {
                        for(size_t i=1;i<iq.size();i+=2) iq[i]=int16_t(std::min(32767,-int(iq[i])));
                        inverted=mirror;
                    }
                    auto trial=std::make_unique<hdz::Decoder>(hdz::DecoderOptions{0.,8,1,b});
                    unsigned frames=0;
                    for(size_t i=0;i<iq.size()/2 && !quit;i+=BLOCK)
                        trial->push(iq.data()+2*i,BLOCK,[&](const uint8_t *,const hdz::Mode &){++frames;});
                    const auto result=trial->status();
                    if(log) log<<"hdz_probe mhz="<<f<<" band="<<hdz::band_name(b)<<" mirror="<<mirror
                        <<" lock="<<result.locked<<" frames="<<frames<<" held="<<result.held
                        <<" evm="<<result.evm_db<<" hz="<<result.carrier_hz<<std::endl;
                    if(!result.locked || frames<2 || result.held || std::abs(result.carrier_hz)>1e6) continue;
                    // Discard test frames and acquire again on fresh live IQ.
                    cfg.mhz=f; cfg.offsetKHz=0; cfg.mirror=mirror;
                    init_hdz(b);
                    if(!scan_read(iq,0,2*BLOCK)) return false;
                    if(log) log<<"selected mhz="<<f<<" mode="<<result.mode->name<<" mirror="<<mirror
                               <<" chain="<<cfg.chain<<" gain="<<cfg.gain<<std::endl;
                    std::lock_guard l(sm);
                    st.found=true; st.selectedMirror=mirror; st.scanning=false; st.toneMHz=0;
                    st.phase=L"已找到 HDZero"; st.detail=std::to_wstring(f)+L" MHz";
                    return true;
                }
            }
        }
        return false;
    }
    bool search(sky::IqSource &radio) {
        if(cfg.hdz) return search_hdz(radio);
        const auto all=scan_centres(cfg.mhz);
        unsigned tuned=cfg.mhz;
        std::vector<int16_t> iq;
        auto tune=[&](unsigned mhz) {
            if(quit) return false;
            if(tuned!=mhz) {
                radio.tune(mhz*1000000ULL);
                if(quit) return false;
                tuned=mhz;
            }
            std::lock_guard l(sm); st.tunedMHz=mhz;
            return true;
        };
        struct Point {unsigned mhz; double rank;};
        std::vector<Point> points;
        {
            std::lock_guard l(sm);
            st.scanning=true; st.phase=L"自动搜台"; st.scanTotal=unsigned(all.size());
            st.detail=L"测量各频点的去直流功率和频谱";
        }
        for(unsigned f:all) {
            if(!tune(f)) return false;
            {std::lock_guard l(sm); ++st.scanIndex;}
            if(!scan_read(iq,4*BLOCK,settle)) return false;
            auto p=survey_analog(iq.data(),iq.size()/2);
            // A strong signal can appear at several LO settings. Prefer the
            // measurement that places its energy near the centre of the band.
            const double off=std::abs(p.phaseHz)*1e-6;
            double rank=p.acDbfs + std::clamp(p.snr,0.,32.)*.25
                + 8*p.coherence - (p.coherence>.18?2.*off:0.)
                - 12.*std::min(1.,p.clipped*8);
            if(!std::isfinite(rank)) rank=-200;
            if(log) log<<"survey mhz="<<f<<" rank="<<rank<<" ac="<<p.acDbfs<<" dc="<<p.dcDbfs
                       <<" offset_mhz="<<p.phaseHz*1e-6<<" coherence="<<p.coherence
                       <<" contrast="<<p.snr<<" clipped="<<p.clipped<<'\n';
            points.push_back({f,rank});
            std::lock_guard l(sm); st.ac=p.acDbfs; st.dc=p.dcDbfs;
        }
        std::stable_sort(points.begin(),points.end(),[](auto a,auto b){return a.rank>b.rank;});
        // Test several distinct parts of the spectrum before adjacent duplicates.
        std::vector<Point> shortlist;
        for(unsigned sep:{12u,1u}) for(auto &p:points) {
            if(shortlist.size()>=10) break;
            if(std::none_of(shortlist.begin(),shortlist.end(),[&](auto &q){
                   return std::abs(int(p.mhz)-int(q.mhz))<int(sep);
               })) shortlist.push_back(p);
        }
        struct Match {unsigned mhz; AnalogScan stats; double quality;};
        std::vector<Match> matches;
        auto trial=[&](unsigned f,bool direct,AnalogScan &v) {
            if(!tune(f) || !scan_read(iq,64*BLOCK,settle+2*BLOCK)) return false;
            if(cfg.mirror) for(size_t i=1;i<iq.size();i+=2)
                iq[i]=int16_t(std::min(32767,-int(iq[i])));
            v=direct?verify_analog(iq.data(),iq.size()/2):scan_analog(iq.data(),iq.size()/2);
            if(log) log<<(direct?"confirm":"probe")<<" mhz="<<f<<" valid="<<v.valid<<" score="<<v.score
                <<" line="<<v.line<<" colour="<<v.colour<<" sync="<<v.syncSnr<<" offset="<<v.offsetHz
                <<" ac="<<v.acDbfs<<" clipped="<<v.clipped<<std::endl;
            std::lock_guard l(sm);
            st.ac=v.acDbfs; st.dc=v.dcDbfs; st.line=v.line; st.syncSnr=v.syncSnr;
            st.bestLine=std::max(st.bestLine,v.line);
            return !quit;
        };
        for(size_t i=0;i<shortlist.size();++i) {
            {
                std::lock_guard l(sm);
                st.detail=L"检查行场同步与色锁  ·  候选 "+std::to_wstring(i+1)+L" / "+std::to_wstring(shortlist.size());
            }
            unsigned f=shortlist[i].mhz;
            AnalogScan v;
            if(!trial(f,false,v)) return false;
            if(!v.valid) continue;
            if(std::abs(v.offsetHz)>2.5e6) {
                // Use the centroid when close to the detected video, otherwise
                // use blanking. Subtract offset for mirrored input.
                double correction=v.offsetHz;
                if(v.coherence>.4 && std::abs(v.phaseHz-correction)<3e6) correction=v.phaseHz;
                f=unsigned(std::clamp(int(f)+int(std::lround((cfg.mirror?-1.:1.)*correction/1e6)),5300,5990));
            }
            if(std::any_of(matches.begin(),matches.end(),[f](auto &m){return m.mhz==f;})) continue;
            if(!trial(f,true,v)) return false;
            if(!v.valid) continue;
            const double quality=v.score+std::clamp(v.acDbfs+50.,0.,45.)*.3;
            matches.push_back({f,v,quality});
            if(v.line>90 && v.colour && v.syncSnr>=15 && v.clipped<.02 && std::abs(v.offsetHz)<2.5e6) break;
        }
        if(quit || matches.empty()) return false;
        const auto &best=*std::max_element(matches.begin(),matches.end(),
            [](auto &a,auto &b){return a.quality<b.quality;});
        if(!tune(best.mhz) || !scan_read(iq,0,settle+2*BLOCK)) return false;
        cfg.mhz=best.mhz; cfg.offsetKHz=0;
        if(log) log<<"selected mhz="<<cfg.mhz<<" quality="<<best.quality
                   <<" standard="<<best.stats.standard<<" chain="<<cfg.chain<<" gain="<<cfg.gain<<std::endl;
        std::lock_guard l(sm);
        st.found=true; st.scanning=false; st.line=st.syncSnr=0; st.phase=L"已找到图传";
        st.detail=std::to_wstring(cfg.mhz)+L" MHz  ·  "+widen(best.stats.standard.c_str());
        return true;
    }
    void live_input() {
        phase(L"打开接收设备");
        auto radio=provided?std::move(provided):sky::make_source(cfg.device);
        const auto info=radio->open({cfg.mhz*1000000ULL,FS,cfg.chain,cfg.gain,cfg.suppress,cfg.mock,cfg.bench});
        if(cfg.scan && !info.live_tuning)
            throw std::runtime_error("Scan requires live tuning");
        settle=info.settling_pairs;
        if(log) log<<"backend="<<info.name<<" rate="<<FS<<std::endl;
        ring.reset(new Block[CAP]); head=fill=0; expected=0; firstCount=0; discontinuity=discard=false; finished=false;
        if(quit) return;
        phase(L"等待首批 IQ",widen(info.name.c_str()));
        std::exception_ptr stream_failure;
        std::thread producer([&] {
            SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
            {std::lock_guard lock(dm); source=radio.get();}
            try {
                if(!quit) radio->run({this,
                    [](const int16_t *iq,uint32_t n,uint64_t start,void *ctx){
                        static_cast<Impl*>(ctx)->push(iq,n,start);
                    },
                    [](void *ctx) {
                        auto &r=*static_cast<Impl*>(ctx);
                        ++r.gaps; r.discontinuity=true;
                    }});
            } catch(...) {stream_failure=std::current_exception();}
            {std::lock_guard lock(dm); source=nullptr;}
            finished=true; ready.notify_one();
        });
        std::exception_ptr problem;
        bool missed=false;
        try {
            if(cfg.scan && !search(*radio) && !quit) {missed=true; quit=true;}
            Block b;
            auto last=Clock::now();
            bool live=false;
            for(;;) {
                std::unique_lock lock(qm);
                ready.wait_for(lock,25ms,[&]{return fill || quit || finished;});
                if(quit || (finished && !fill)) break;
                if(!fill) {
                    if(live && Clock::now()-last>400ms) {
                        lock.unlock(); live=false; phase(L"数据暂停",L"等待数据恢复");
                        std::lock_guard l(sm); st.locked=false;
                    }
                    continue;
                }
                auto &slot=ring[head]; b.n=slot.n; b.gap=slot.gap;
                memcpy(b.iq.data(),slot.iq.data(),4*b.n);
                --fill; head=(head+1)%CAP; lock.unlock();
                if(!live) {phase(L"实时接收",widen(info.name.c_str())); live=true;}
                last=Clock::now(); process(b);
            }
        } catch(...) {problem=std::current_exception(); quit=true;}
        while(!finished) {cancel(); std::this_thread::sleep_for(15ms);}
        producer.join(); ring.reset();
        const auto stats=radio->close();
        if(firstCount && lastArrival>firstArrival) {
            const auto dt=std::chrono::duration<double>(lastArrival-firstArrival).count();
            if(log) log<<"callback_seconds="<<dt<<" first_count="<<firstCount
                       <<" callback_MSps="<<(received.load()-firstCount)*1e-6/dt<<std::endl;
        }
        if(log) log<<"bytes="<<stats.bytes<<" packets="<<stats.packets
             <<" transport_errors="<<stats.errors<<" filtered_packets="<<stats.filtered_packets<<std::endl;
        if(stream_failure) std::rethrow_exception(stream_failure);
        if(problem) std::rethrow_exception(problem);
        if(!quit) throw std::runtime_error("IQ stream ended");
        if(missed) {
            std::lock_guard l(sm);
            st.noSignal=true; st.phase=L"未找到稳定图传";
            st.detail=cfg.hdz?L"未能连续解出 HDZero 视频帧  ·  网卡已释放":
                L"最高行同步 "+std::to_wstring(int(std::lround(st.bestLine)))+L"%  ·  网卡已释放";
            if(cfg.hdz && st.toneMHz) {
                if(const auto ch=kp::nearest_channel(st.toneMHz,.1))
                    st.detail=widen(ch->name)+L" / "+std::to_wstring(st.toneMHz)+L" MHz 附近有窄带峰值  ·  视频未确认  ·  网卡已释放";
            }
        }
        else phase(L"已停止",L"设备已释放");
    }
    void replay() {
        fs::path file=cfg.input;
        struct Temp {
            fs::path path;
            ~Temp(){ std::error_code e; if(!path.empty()) fs::remove(path,e); }
        } temp;
        if(cfg.source==Source::Demo) {
            phase(L"生成合成 IQ",L"离线试播，无需连接网卡");
            auto dir=fs::temp_directory_path();
            wchar_t name[MAX_PATH+1]{};
            if(!GetTempFileNameW(dir.c_str(),L"mti",0,name)) throw std::runtime_error("Cannot create demo file");
            temp.path=file=name;
            make_demo(file,cfg.demo);
        }
        std::ifstream input(file,std::ios::binary);
        if(!input) throw std::runtime_error("Cannot read IQ");
        auto size=fs::file_size(file);
        if(!size || size%4) throw std::runtime_error("Expected interleaved CS16 IQ (4 bytes per pair)");
        const bool demo=cfg.source==Source::Demo;
        phase(demo?L"合成试播":L"文件回放", demo?L"合成 IQ  ·  循环播放":file.filename().wstring());
        Block b;
        do {
            const auto start=Clock::now(); uint64_t pos=0;
            if(consumed) clear_decoders();
            input.clear(); input.seekg(0);
            while(pos<size && !quit) {
                auto bytes=std::min<uint64_t>(4*BLOCK,size-pos);
                input.read((char*)b.iq.data(),bytes);
                if(input.gcount()!=bytes) throw std::runtime_error("Truncated IQ");
                b.n=unsigned(bytes/4); b.gap=false;
                pos+=bytes; received+=b.n; process(b);
                if(!cfg.fast) {
                    auto next=start+std::chrono::nanoseconds(pos/4*25);
                    if(next>Clock::now()+2ms) std::this_thread::sleep_until(next);
                }
            }
        } while(demo && !quit && !cfg.fast);
        phase(quit?L"已停止":L"回放结束", demo?L"合成信号":file.filename().wstring());
    }
    void run() {
        try {
            std::error_code ec;
            fs::create_directories(root/L"logs",ec);
            log.open(root/L"logs"/(stamp()+L".log"));
            if(log) log<<"input="<<int(cfg.source)<<" hdz="<<cfg.hdz<<" mhz="<<cfg.mhz
                       <<" offset_khz="<<cfg.offsetKHz<<" mirror="<<cfg.mirror<<" chain="<<cfg.chain
                       <<" gain="<<cfg.gain<<" pd="<<cfg.suppress<<" demo="<<cfg.demo<<" scan="<<cfg.scan<<std::endl;
            if(cfg.source==Source::Live) live_input(); else replay();
        } catch(const std::exception &e) {
            phase(L"接收失败",widen(e.what()),true);
            if(log) log<<"error="<<e.what()<<std::endl;
        }
        if(capture) {capture.reset(); record_status(L"不足 1 秒，未保存");}
        if(writer.joinable()) writer.join();
        report(true); log.close();
        {std::lock_guard l(sm); st.scanning=false;}
        active=false;
    }
};
Receiver::Receiver(const fs::path &folder):impl(std::make_unique<Impl>(folder)) {}
Receiver::~Receiver(){stop(); if(impl->worker.joinable()) impl->worker.join();}
void Receiver::start(Config c,std::unique_ptr<sky::IqSource> input) {
    if(running()) return;
    if(impl->worker.joinable()) impl->worker.join();
    auto &r=*impl; r.cfg=c; r.provided=std::move(input);
    r.quit=false; r.active=true; r.wantIQ=false; r.finished=false;
    r.clear_decoders(); r.received=0; r.gaps=0; r.overflow=0; r.consumed=0;
    r.nframes=r.blanks=r.dropped=0; r.recorded=0; r.peak=r.level=-120; r.clipped=0; r.format.clear();
    {std::lock_guard l(r.sm); r.st=State{}; r.st.phase=L"准备中";
        r.st.scanning=c.scan; r.st.tunedMHz=c.source==Source::Live?c.mhz:0;}
    r.worker=std::thread([&r]{r.run();});
}
bool Receiver::running() const {return impl->active;}
State Receiver::state(){
    std::lock_guard l(impl->sm);
    auto state=impl->st;
    state.samples=impl->received.load();
    return state;
}
void Receiver::stop(){if(running()) impl->cancel();}
void Receiver::record(){if(running()) impl->wantIQ=true;}
}

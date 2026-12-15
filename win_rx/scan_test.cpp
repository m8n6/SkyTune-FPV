#include "receiver.h"
#include <windows.h>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <thread>

using namespace rx;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

int wmain(int argc, wchar_t **argv) try {
    Config cfg;
    cfg.source=Source::Live;
    cfg.scan=cfg.bench=true;
    cfg.hdz=false; cfg.mhz=5740; cfg.gain=1; cfg.chain=0;
    cfg.mock=argc==4 && std::wstring(argv[1])==L"--mock";
    unsigned expected=0;
    if(cfg.mock) {
        const std::wstring channel=argv[3];
        if(channel.empty() || channel.size()>4 || channel.find_first_not_of(L"0123456789")!=std::wstring::npos)
            return 2;
        expected=unsigned(std::stoul(channel));
        if(expected>1 && (expected<4500 || expected>6200)) return 2;
        cfg.input=fs::absolute(argv[2]);
        if(!fs::is_regular_file(cfg.input) || !fs::file_size(cfg.input) || fs::file_size(cfg.input)%4)
            return 2;
        // 0 = no station, 1 = cancel a scan while it is still in progress.
        if(!SetEnvironmentVariableW(L"RX_MOCK_IQ",cfg.input.c_str()) ||
           !SetEnvironmentVariableW(L"RX_MOCK_STATION",expected>1?channel.c_str():L"0") ||
           !SetEnvironmentVariableW(L"RX_MOCK_CHAIN",expected>1?L"0":L"1") ||
           !SetEnvironmentVariableW(L"RX_MOCK_GAP",L"0")) return 2;
    } else if((argc==2 || argc==4 || argc==5) && std::wstring(argv[1])==L"--hdz-live-0e8d-7961") {
        cfg.hdz=true; cfg.mhz=5769;
        if(argc>=4) {
            const std::wstring gain=argv[2], chain=argv[3];
            if(gain.size()!=1 || gain[0]<L'0' || gain[0]>L'4' || (chain!=L"0" && chain!=L"1")) return 2;
            cfg.gain=gain[0]-L'0'; cfg.chain=chain[0]-L'0';
            if(argc==5) {
                const std::wstring center=argv[4];
                if(center.size()!=4 || center.find_first_not_of(L"0123456789")!=std::wstring::npos) return 2;
                cfg.mhz=unsigned(std::stoul(center));
                if(cfg.mhz<5300 || cfg.mhz>5990) return 2;
            }
        }
    } else if(argc!=2 || std::wstring(argv[1])!=L"--live-0e8d-7961") {
        std::cerr<<"scan_test --live-0e8d-7961 | --hdz-live-0e8d-7961 [GAIN CHAIN [START_MHZ]] | --mock INPUT.cs16 MHz|0|1\n";
        return 2;
    }
    const bool noise=cfg.mock && expected==0, cancel=cfg.mock && expected==1;
    Receiver receiver(app_dir());
    const auto start=Clock::now();
    const auto deadline=start+12s;
    auto lockTime=Clock::time_point{};
    uint64_t lockFrames=0;
    bool cancelled=false, timeout=false, measured=false;
    double fps=0;
    State snapshot;
    receiver.start(cfg);
    while(receiver.running()) {
        auto s=receiver.state();
        const auto now=Clock::now();
        if(s.error) break; // let the worker finish and retain the original diagnostic
        if(now>=deadline) {
            timeout=true;
        } else if(cancel && s.scanning && s.scanIndex>=2 && s.scanIndex<s.scanTotal) {
            cancelled=true;
        } else if(!noise && !cancel && s.found && !s.scanning && s.picture && s.locked) {
            if(lockTime==Clock::time_point{}) { lockTime=now; lockFrames=s.frames; }
            if(now-lockTime>=1s) {
                measured=true;
                fps=double(s.frames-lockFrames)/std::chrono::duration<double>(now-lockTime).count();
            }
        }
        if(timeout || cancelled || measured) {
            snapshot=s;
            receiver.stop();
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    while(receiver.running()) std::this_thread::sleep_for(5ms);
    const State done=receiver.state();
    const State &s=measured?snapshot:done;
    const double elapsed=std::chrono::duration<double>(Clock::now()-start).count();
    std::wcout<<std::fixed<<std::setprecision(2)
        <<(cfg.mock?L"mock":L"live")<<L" MHz="<<(s.found?s.tunedMHz:0)<<L" found="<<s.found
        <<L" scan="<<s.scanIndex<<L"/"<<s.scanTotal<<L" format="<<s.format
        <<L" lock="<<s.locked<<L" colour="<<s.colour<<L" frames="<<s.frames<<L" fps="<<fps
        <<L" evm="<<s.evm<<L" ppm="<<s.ppm<<L" mirror="<<s.selectedMirror<<L" unconfirmed_tone_mhz="<<s.toneMHz
        <<L" syncSnr="<<s.syncSnr<<L" line="<<s.line<<L"% gaps="<<done.gaps
        <<L" overflow="<<done.overflow<<L" time="<<elapsed<<L"s cancelled="<<cancelled
        <<L" timeout="<<timeout<<std::endl;
    if(timeout) return 3;
    if(done.error) {std::wcerr<<done.phase<<L" "<<done.detail<<std::endl;return 4;}
    if(noise || cancel) {
        if(done.found || done.frames || done.picture || done.locked) return 5;
        if(cancel) return cancelled?0:6;
        return done.scanTotal && done.scanIndex==done.scanTotal && done.samples?0:7;
    }
    if(!measured || !s.tunedMHz || fps<=0 || (cfg.mock && expected!=s.tunedMHz)) return 8;
    const auto path=app_dir()/(cfg.hdz?L"hdz-live-"+std::to_wstring(GetTickCount64())+L".bmp":
                              cfg.mock?L"scan-mock.bmp":L"scan-live.bmp");
    if(cfg.mock && fs::exists(path) && fs::equivalent(path,cfg.input)) return 9;
    return save_bitmap(path,done.picture?*done.picture:*s.picture)?0:10;
} catch(const std::exception &e) {
    std::cerr<<"Scan test failed: "<<e.what()<<'\n';
    return 11;
}

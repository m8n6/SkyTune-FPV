#include "receiver.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>
using namespace rx;

namespace {
constexpr uint64_t rate = 40000000, blockBytes = 4 * 65536;
using Paths = std::set<fs::path>;

Paths captures() {
    Paths paths;
    const auto folder = app_dir() / L"captures";
    if(fs::exists(folder)) for(const auto &entry : fs::directory_iterator(folder)) {
        const auto &p = entry.path();
        if(p.extension()==L".cs16" && p.filename().wstring().starts_with(L"mock-"))
            paths.insert(p);
    }
    return paths;
}

// The recording may start on any callback boundary within the looping fixture.
// Check every saved byte, including the final partial block, against that loop.
bool verify_iq(const fs::path &input, const fs::path &recording) {
    const uint64_t size = fs::file_size(input);
    if(!size || size%4 || fs::file_size(recording)!=4*rate) return false;
    std::ifstream source(input, std::ios::binary), saved(recording, std::ios::binary);
    std::array<char,65536> expected{}, actual{};
    for(uint64_t start=0; start<size; start+=blockBytes) {
        source.seekg(start);
        saved.seekg(0);
        uint64_t offset=start, remaining=4*rate;
        while(remaining) {
            const auto n=std::min<uint64_t>({expected.size(),size-offset,remaining});
            if(!source.read(expected.data(),n) || !saved.read(actual.data(),n)) return false;
            if(!std::equal(expected.begin(), expected.begin()+n, actual.begin())) break;
            remaining-=n;
            offset+=n;
            if(offset==size) {source.seekg(0); offset=0;}
        }
        if(!remaining) return true;
    }
    return false;
}
}

int wmain(int argc, wchar_t** argv) try {
    if(argc==2 && std::wstring(argv[1])==L"--backend") {
        auto msg=check_backend();
        std::wcout<<msg<<std::endl;
        return !msg.starts_with(L"BirriaSDR");
    }
    if(argc!=4) {std::wcerr<<L"check.exe hdz|analog|mock-hdz|mock-analog|demo0..3|zero INPUT.cs16 OUTPUT.bmp\n"; return 2;}
    Config c;
    std::wstring mode=argv[1];
    const bool demo=mode.size()==5 && mode.starts_with(L"demo") && mode[4]>=L'0' && mode[4]<=L'3';
    if(!demo && mode!=L"hdz" && mode!=L"analog" && mode!=L"mock-hdz" && mode!=L"mock-analog" && mode!=L"zero")
        return 2;
    c.mock=mode.starts_with(L"mock-"); c.hdz=!mode.ends_with(L"analog"); c.fast=true;
    c.source=c.mock?Source::Live:Source::File;
    if(demo) {
        c.source=Source::Demo; c.demo=mode.back()-'0'; c.hdz=!c.demo||c.demo==3;
    }
    c.input=argv[2];
    if(!demo && fs::exists(argv[3]) && fs::equivalent(c.input,argv[3])) {
        std::wcerr<<L"Refusing to overwrite input IQ with a bitmap.\n";
        return 2;
    }
    Paths before;
    bool inject=false;
    if(c.mock) {
        c.input=fs::absolute(c.input);
        if(!fs::is_regular_file(c.input) || !fs::file_size(c.input) || fs::file_size(c.input)%4) {
            std::wcerr<<L"Expected a non-empty CS16 file.\n";
            return 2;
        }
        wchar_t value[2]{};
        const DWORD count=GetEnvironmentVariableW(L"RX_MOCK_GAP",value,2);
        if(count && (count!=1 || (value[0]!=L'0' && value[0]!=L'1'))) {
            std::wcerr<<L"RX_MOCK_GAP must be 0 or 1.\n";
            return 2;
        }
        inject=!count || value[0]==L'1';
        if(!SetEnvironmentVariableW(L"RX_MOCK_IQ",c.input.c_str()) ||
           !SetEnvironmentVariableW(L"RX_MOCK_GAP",inject?L"1":L"0")) return 2;
        before=captures();
    }
    Receiver rx(app_dir());
    auto t0=std::chrono::steady_clock::now();
    rx.start(c);
    double recordAt=0;
    while(rx.running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count();
        if(c.mock && !recordAt && elapsed>0.6 && (!inject || rx.state().gaps)) {
            rx.record();
            recordAt=elapsed;
        }
        if(recordAt && elapsed>recordAt+1.8) rx.stop();
        if(elapsed>25) {rx.stop(); return 3;}
    }
    auto s=rx.state();
    double dt=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count();
    std::wcout<<mode<<L" "<<s.format<<L" IQ="<<s.samples<<L" consumed="<<s.consumed
       <<L" frames="<<s.frames<<L" lock="<<s.locked<<L" EVM="<<s.evm<<L" ppm="<<s.ppm
       <<L" Hsync="<<s.line<<L"% lost="<<s.dropped<<L" gaps="<<s.gaps<<L" overflow="<<s.overflow
       <<L" time="<<dt<<L"s"<<std::endl;
    if(s.error) {std::wcerr<<s.detail<<std::endl;return 4;}
    if(!c.mock && !demo && (s.samples!=fs::file_size(c.input)/4 || s.consumed!=s.samples)) return 6;
    if(mode==L"zero") return s.frames||s.locked;
    if(!s.picture || !save_bitmap(argv[3],*s.picture)) return 5;
    // HDZero initially expects 720p60. The 1080p30 fixture loses its first
    // partial frame during mode acquisition. Never excuse a later drop.
    const bool initial1080=s.format==L"1080p30" && s.droppedBeforePicture==1 && s.dropped==1;
    if(s.frames<8 || !s.locked || s.overflow || (!c.mock && (s.gaps || (s.dropped && !initial1080)))) return 6;
    if(c.mock) {
        if(s.gaps!=uint64_t(inject)) return 7;
        const auto pid=L"-"+std::to_wstring(GetCurrentProcessId())+L"-";
        Paths created;
        for(const auto &p:captures())
            if(!before.contains(p) && p.filename().wstring().find(pid)!=std::wstring::npos) created.insert(p);
        if(!recordAt || created.size()!=1 || !verify_iq(c.input,*created.begin())) {
            std::wcerr<<L"Expected one fresh mock capture with exactly one second of matching IQ.\n";
            return 8;
        }
        std::wcout<<L"Capture OK: 160000000 bytes verified, 40 MS/s CS16\n";
    }
    return 0;
} catch(const std::exception &e) {
    std::cerr<<"Check failed: "<<e.what()<<'\n';
    return 9;
}

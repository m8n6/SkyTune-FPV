#pragma once
#include "iq_source.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace rx {
namespace fs = std::filesystem;
enum class Source { Live, File, Demo };
struct Config {
    Source source = Source::Live;
    sky::Device device = sky::Device::MT7921;
    bool hdz = true, mirror = false, suppress = true, fast = false, mock = false, bench = false;
    bool scan = false;
    unsigned mhz = 5769, chain = 0;
    int gain = 1, offsetKHz = 0; // 0 = default, 1 = 5/7, 2 = 4/4, 3 = 5/8, 4 = 5/14
    int demo = 0; // 0 720p60, 1 NTSC, 2 PAL, 3 narrow 540p60
    fs::path input;
};
struct Picture {
    std::vector<uint32_t> bgra;
    int w = 0, h = 0;
    bool widescreen = false;
};
struct State {
    std::wstring phase = L"等待输入", detail, format, capture;
    bool locked = false, error = false;
    bool scanning = false, colour = false, found = false;
    bool noSignal = false, selectedMirror = false;
    double clipped = 0;
    unsigned scanIndex = 0, scanTotal = 0, tunedMHz = 0;
    unsigned toneMHz = 0; // Unverified narrow peak only. Never used for tuning.
    double ac = -120, dc = -120, syncSnr = 0, bestLine = 0;
    uint64_t frames = 0, samples = 0, consumed = 0, gaps = 0, overflow = 0, dropped = 0;
    uint64_t droppedBeforePicture = 0;
    double evm = 0, ppm = 0, carrier = 0, line = 0, level = -120, peak = -120;
    unsigned long long blanks = 0;
    std::shared_ptr<const Picture> picture;
};
class Receiver {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    explicit Receiver(const fs::path &folder);
    ~Receiver();
    void start(Config c, std::unique_ptr<sky::IqSource> input = {});
    bool running() const;
    void stop();
    State state();
    void record();
};
fs::path app_dir();
std::wstring check_backend(); // DLL and ABI only
void make_demo(const fs::path &output, int demo);
bool save_bitmap(const fs::path &file, const Picture &frame);
}

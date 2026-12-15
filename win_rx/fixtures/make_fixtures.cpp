// Offline IQ only. This program opens files and has no interface to a radio.
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "hdz_tx.h"
// Use the upstream signal fixture for offline simulation, without running
// the upstream self-tests or copying their NTSC/PAL timing tables.
#define main kepyur_decoder_test_main
#include "../../kepyur/native/tests/decoder_tests.cpp"
#undef main
#undef CHECK

namespace fs = std::filesystem;
namespace {
static_assert(std::endian::native == std::endian::little);
constexpr size_t pairs = 12 * 1024 * 1024;  // 0.3145728 s at 40 MS/s
constexpr size_t chunk = 8192;
static_assert(pairs % chunk == 0);
using Samples = std::array<int16_t, 2 * chunk>;

template<class Fill>
void save_iq(const fs::path &path, Fill fill) {
  std::ofstream file;
  file.exceptions(std::ios::badbit | std::ios::failbit);
  file.open(path, std::ios::binary);
  Samples iq{};
  for (size_t pos = 0; pos < pairs; pos += chunk) {
    fill(iq, pos);
    file.write(reinterpret_cast<const char *>(iq.data()), sizeof(iq));
  }
  file.close();
  std::printf("%s: %zu complex samples, 40 MS/s, little-endian CS16\n",
              path.filename().string().c_str(), pairs);
  std::fflush(stdout);
}

void save_hdz(const fs::path &path, const hdz::Mode &mode, double offset_hz) {
  kp::hdztx::Options o;
  o.mode = &mode;
  o.status = kp::hdztx::vtx_byte(mode);
  o.clock_ppm = 40;
  o.offset_hz = offset_hz;
  kp::hdztx::Transmitter reference(o);
  save_iq(path, [&](Samples &iq, size_t) {
    reference.next(iq.data(), nullptr, chunk);
    // Left-aligned 12-bit synthetic IQ to BirriaSDR's unshifted 14-bit range.
    for (auto &v : iq) v /= 4;
  });
}

void save_analog(const fs::path &path, const Tv &tv) {
  constexpr double rate = 40e6;
  static_assert(kFs * 2 == rate);
  const Signal s = bar_video(tv, (pairs + 8) / rate);
  if (s.d.size() <= pairs / 2) throw std::runtime_error("short analog reference");
  double phase = 0;
  save_iq(path, [&](Samples &iq, size_t pos) {
    for (size_t i = 0; i < chunk; ++i) {
      const size_t j = (pos + i) / 2;
      // Linear interpolation from Kepyur's 20 MS/s discriminator output (MHz).
      const double deviation = (i & 1) ? 0.5 * (double(s.d[j]) + s.d[j + 1]) : s.d[j];
      phase += 2 * M_PI * 1e6 / rate * deviation;
      iq[2 * i] = static_cast<int16_t>(std::lround(4096 * std::cos(phase)));
      iq[2 * i + 1] = static_cast<int16_t>(std::lround(4096 * std::sin(phase)));
    }
  });
}
}  // namespace

#ifdef RX_EMBED
#include "../receiver.h"
void rx::make_demo(const fs::path &output, int demo) {
  if (demo == 1) save_analog(output, kNtscTv);
  else if (demo == 2) save_analog(output, kPalTv);
  else if (demo == 3) save_hdz(output, hdz::k540p60, 0);
  else save_hdz(output, hdz::k720p60, 50000);
}
#else
#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
#else
int main(int argc, char **argv) {
#endif
  try {
    const bool full = argc == 3 && fs::path(argv[2]) == "--all";
    if (argc < 2 || argc > 3 || (argc == 3 && !full && fs::path(argv[2]) != "--narrow")) {
      std::fputs("Usage: make_fixtures OUTPUT_DIR [--narrow|--all]\n", stderr);
      return 2;
    }
    const fs::path dir(argv[1]);
    fs::create_directories(dir);
    for (const char *name : {"hdz.cs16", "ntsc.cs16", "pal.cs16", "hdz540.cs16", "hdz1080.cs16"}) {
      if (argc == 2 && std::string_view(name) == "hdz540.cs16") continue;
      if (!full && std::string_view(name) == "hdz1080.cs16") continue;
      if (fs::exists(dir / name)) {
        std::fprintf(stderr, "%s already exists. Choose a new output directory.\n", name);
        return 1;
      }
    }
    save_hdz(dir / "hdz.cs16", hdz::k720p60, 50000);
    save_analog(dir / "ntsc.cs16", kNtscTv);
    save_analog(dir / "pal.cs16", kPalTv);
    if (argc == 3) save_hdz(dir / "hdz540.cs16", hdz::k540p60, 0);
    if (full) save_hdz(dir / "hdz1080.cs16", hdz::k1080p30, -35000);
    return 0;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "Could not generate fixtures: %s\n", e.what());
    return 1;
  }
}
#endif

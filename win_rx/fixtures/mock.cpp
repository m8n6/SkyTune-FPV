// Test DLL only. One synthetic MT7921 interface, no USB or driver access.
// RX_MOCK_IQ points to a 40 MS/s little-endian CS16 file. RX_MOCK_GAP=1
// injects one source overrun between the first and second passes.
// Set RX_MOCK_STATION to an integer MHz value (0 or unset = any frequency)
// and/or RX_MOCK_CHAIN to 0 or 1 (unset = either). Other tunings get noise.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <new>
#include <thread>
#include <vector>
#include "../../BirriaSDR-windows/include/birriasdr.h"

// The public C header omits DLL attributes. Add them only to the ABI subset
// the receiver imports and let the compiler check every function signature.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wdll-attribute-on-redeclaration"
#endif
#define EXPORT extern "C" __declspec(dllexport)

namespace {
constexpr uint32_t rate = 40000000, block = 65536;
enum State { idle, reading, cancelling };
constexpr uint32_t caps = BIRRIASDR_CAP_RX | BIRRIASDR_CAP_RAW_GAIN |
    BIRRIASDR_CAP_TUNING | BIRRIASDR_CAP_LIVE_TUNING |
    BIRRIASDR_CAP_CHAIN_SELECT | BIRRIASDR_CAP_PD_SUPPRESS;

bool enabled() { return GetEnvironmentVariableW(L"RX_MOCK_IQ", nullptr, 0) > 1; }

bool optionalNumber(const wchar_t *name, int &value) {
  wchar_t buf[10]{};
  const DWORD length = GetEnvironmentVariableW(name, buf, 10);
  if (!length) return true;
  if (length >= 10) return false;
  value = 0;
  for (DWORD i = 0; i < length; ++i) {
    if (buf[i] < L'0' || buf[i] > L'9') return false;
    value = value * 10 + (buf[i] - L'0');
  }
  return true;
}

// Reproducible broadband noise, local to a read. Use disjoint bits of each
// SplitMix64 draw for I and Q, each with zero mean and about 18 counts RMS.
class Noise {
  uint64_t seed = 0;
  static int16_t component(uint32_t x) {
    return int16_t(int(x & 31) + int((x >> 5) & 31) +
                   int((x >> 10) & 31) + int((x >> 15) & 31) - 62);
  }
 public:
  void fill(int16_t *iq, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
      uint64_t z = (seed += 0x9e3779b97f4a7c15ULL);
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
      z ^= z >> 31;
      iq[2 * i] = component(uint32_t(z));
      iq[2 * i + 1] = component(uint32_t(z >> 32));
    }
  }
};

// Keep individual calls close to 1.6384 ms apart even with Windows' coarse
// default sleep interval. Absolute deadlines avoid accumulating timer drift.
class Pacer {
  using Clock = std::chrono::steady_clock;
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE);
  Clock::time_point start = Clock::now();
 public:
  ~Pacer() { if (timer) CloseHandle(timer); }
  void wait(uint64_t samples) const {
    const auto deadline = start + std::chrono::nanoseconds(samples * (1000000000 / rate));
    const auto remaining = deadline - Clock::now();
    if (remaining <= Clock::duration::zero()) return;
    LARGE_INTEGER due{};
    due.QuadPart = -1 - std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count() / 100;
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, 20);
    } else {
      std::this_thread::sleep_until(deadline);
    }
  }
};
}  // namespace

struct birriasdr_dev {
  std::atomic<State> state{idle};
  std::atomic<uint64_t> center_hz{0};
  std::atomic<int> chain{BIRRIASDR_CHAIN_0};
  birriasdr_stream_stats stats{};
  birriasdr_recovery_cb_t recovery = nullptr;
  void *recovery_ctx = nullptr;
  std::atomic<bool> manual{false};
};

EXPORT const char *birriasdr_get_version() { return "MOCK-CS16 1.0 (no USB)"; }
EXPORT const char *birriasdr_strerror(int error) {
  switch (error) {
    case 0: return "OK";
    case BIRRIASDR_ERROR_INVALID: return "Mock: invalid argument";
    case BIRRIASDR_ERROR_NO_DEVICE: return "Mock: check RX_MOCK_IQ";
    case BIRRIASDR_ERROR_BUSY: return "Mock: read active";
    case BIRRIASDR_ERROR_UNSUPPORTED: return "Mock: only single-chain 40 MS/s supported";
    case BIRRIASDR_ERROR_IO: return "Mock: missing or invalid CS16 file";
    case BIRRIASDR_ERROR_OVERRUN: return "Mock: injected overrun";
    case BIRRIASDR_ERROR_STATE: return "Mock: invalid state";
    default: return "Mock: simulated receiver error";
  }
}
EXPORT int birriasdr_get_device_count() { return enabled() ? 1 : 0; }
EXPORT int birriasdr_get_device_info(uint32_t index, birriasdr_device_info *out) {
  if (!out) return BIRRIASDR_ERROR_INVALID;
  if (index || !enabled()) return BIRRIASDR_ERROR_NO_DEVICE;
  *out = {0x0e8d, 0x7961, 1, 1, BIRRIASDR_CHIP_MT7921, caps, "MOCK MT7921AU (CS16 file, no USB)"};
  return 0;
}
EXPORT int birriasdr_open(birriasdr_dev_t **out, uint32_t index) {
  if (!out) return BIRRIASDR_ERROR_INVALID;
  *out = nullptr;
  if (index || !enabled()) return BIRRIASDR_ERROR_NO_DEVICE;
  *out = new (std::nothrow) birriasdr_dev_t;
  return *out ? 0 : BIRRIASDR_ERROR_NO_MEMORY;
}
EXPORT int birriasdr_close(birriasdr_dev_t *d) {
  if (!d) return BIRRIASDR_ERROR_INVALID;
  if (d->state != idle) return BIRRIASDR_ERROR_BUSY;
  delete d;
  return 0;
}
EXPORT uint32_t birriasdr_get_capabilities(const birriasdr_dev_t *d) {
  return d ? caps : 0;
}
EXPORT int birriasdr_set_center_freq(birriasdr_dev_t *d, uint64_t hz) {
  if (!d) return BIRRIASDR_ERROR_INVALID;
  if (hz < 4500000000ULL || hz > 6200000000ULL) return BIRRIASDR_ERROR_UNSUPPORTED;
  d->center_hz = hz;
  return 0;
}
EXPORT uint64_t birriasdr_get_center_freq(const birriasdr_dev_t *d) {
  return d ? d->center_hz.load() : 0;
}
EXPORT int birriasdr_set_sample_rate(birriasdr_dev_t *d, uint32_t hz) {
  if (!d) return BIRRIASDR_ERROR_INVALID;
  return hz == rate ? 0 : BIRRIASDR_ERROR_UNSUPPORTED;
}
EXPORT int birriasdr_set_receive_chain(birriasdr_dev_t *d, int chain) {
  if (!d) return BIRRIASDR_ERROR_INVALID;
  if (chain != 0 && chain != 1) return BIRRIASDR_ERROR_UNSUPPORTED;
  if (d->state != idle) return BIRRIASDR_ERROR_BUSY;
  d->chain = chain;
  return 0;
}
EXPORT int birriasdr_get_receive_chain(const birriasdr_dev_t *d) {
  return d ? d->chain.load() : BIRRIASDR_CHAIN_0;
}
EXPORT int birriasdr_set_tuner_gain_mode(birriasdr_dev_t *d, int manual) {
  if (!d) return BIRRIASDR_ERROR_INVALID;
  d->manual = manual != 0;
  return 0;
}
EXPORT int birriasdr_set_gain_codes(birriasdr_dev_t *d, const birriasdr_gain *g) {
  if (!d || !g || g->lna > 5 || g->lpf > 15 || g->digital > 12) return BIRRIASDR_ERROR_INVALID;
  return d->manual ? 0 : BIRRIASDR_ERROR_STATE;
}
EXPORT int birriasdr_set_packet_detect_suppression(birriasdr_dev_t *d, int) {
  return d ? 0 : BIRRIASDR_ERROR_INVALID;
}
EXPORT int birriasdr_set_recovery(birriasdr_dev_t *d, uint32_t budget,
                                  birriasdr_recovery_cb_t cb, void *ctx) {
  if (!d || (budget && !cb)) return BIRRIASDR_ERROR_INVALID;
  if (d->state != idle) return BIRRIASDR_ERROR_BUSY;
  d->recovery = budget ? cb : nullptr;
  d->recovery_ctx = ctx;
  return 0;
}
EXPORT int birriasdr_cancel_async(birriasdr_dev_t *d) {
  if (!d) return BIRRIASDR_ERROR_INVALID;
  State expected = reading;
  d->state.compare_exchange_strong(expected, cancelling);
  return expected == idle ? BIRRIASDR_ERROR_STATE : 0;
}
EXPORT int birriasdr_get_stream_stats(birriasdr_dev_t *d, birriasdr_stream_stats *out) {
  if (!d || !out) return BIRRIASDR_ERROR_INVALID;
  if (d->state != idle) return BIRRIASDR_ERROR_BUSY;
  *out = d->stats;
  return 0;
}

EXPORT int birriasdr_read_async(birriasdr_dev_t *d, birriasdr_read_async_cb_t cb,
                                void *ctx, uint32_t, uint32_t) {
  if (!d || !cb) return BIRRIASDR_ERROR_INVALID;
  State expected = idle;
  if (!d->state.compare_exchange_strong(expected, reading)) return BIRRIASDR_ERROR_BUSY;
  struct Reset {
    birriasdr_dev_t *dev;
    ~Reset() { dev->state = idle; }
  } reset{d};
  auto &st = d->stats;
  st = {};
  try {
    std::vector<wchar_t> path(32768);
    const DWORD length = GetEnvironmentVariableW(L"RX_MOCK_IQ", path.data(), DWORD(path.size()));
    if (!length || length >= path.size()) return BIRRIASDR_ERROR_NO_DEVICE;
    std::ifstream file(std::filesystem::path(path.data()), std::ios::binary | std::ios::ate);
    const std::streamoff size = file.tellg();
    if (size <= 0 || size % 4) return BIRRIASDR_ERROR_IO;
    wchar_t flag[2]{};
    bool gap = GetEnvironmentVariableW(L"RX_MOCK_GAP", flag, 2) == 1 && flag[0] == L'1';
    int station = 0, chain = -1;
    if (!optionalNumber(L"RX_MOCK_STATION", station) ||
        !optionalNumber(L"RX_MOCK_CHAIN", chain) || chain > 1) return BIRRIASDR_ERROR_INVALID;
    const uint64_t station_hz = uint64_t(station) * 1000000ULL;
    Noise noise;
    std::vector<int16_t> iq(2 * block);
    st.stage = BIRRIASDR_STAGE_STREAM;
    const Pacer pacer;
    while (d->state == reading) {
      file.seekg(0);
      for (uint64_t left = uint64_t(size) / 4; left && d->state == reading;) {
        const uint32_t n = uint32_t(std::min<uint64_t>(left, block));
        if (!file.read(reinterpret_cast<char *>(iq.data()), n * 4)) return BIRRIASDR_ERROR_IO;
        // Keep the fixture timeline, pacing and gap events running off-channel.
        if ((station_hz && d->center_hz != station_hz) || (chain >= 0 && d->chain != chain))
          noise.fill(iq.data(), n);
        pacer.wait(st.samples + n);
        if (d->state != reading) break;
        cb(iq.data(), n, st.samples, ctx);
        st.samples += n;
        st.packets += (n + 2047) / 2048;
        st.usb_bytes = st.packets * 8240;
        left -= n;
      }
      if (gap && d->state == reading) {
        gap = false;
        st.firmware_state = 9;
        if (!d->recovery) return BIRRIASDR_ERROR_OVERRUN;
        const birriasdr_recovery_event event{st.samples, 1, BIRRIASDR_ERROR_OVERRUN, st};
        d->recovery(&event, d->recovery_ctx);
        st.firmware_state = 0;
      }
    }
    st.stage = BIRRIASDR_STAGE_VERIFY;
    st.firmware_state = 3;
    return 0;
  } catch (const std::bad_alloc &) {
    return BIRRIASDR_ERROR_NO_MEMORY;
  } catch (...) {
    return BIRRIASDR_ERROR_IO;
  }
}

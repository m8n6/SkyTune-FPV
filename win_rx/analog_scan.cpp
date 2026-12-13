#include "analog_scan.h"

#include "spectrum.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <string_view>
#include <vector>

namespace rx {
namespace {
constexpr double fs = 40e6;
constexpr double limitHz = 11e6; // leave room for the FM sidebands
constexpr size_t block = 65536;

void convert(const int16_t *iq, size_t count, kp::cf *x) {
    for (size_t i = 0; i < count; ++i)
        x[i] = {iq[2*i] / 8192.f, iq[2*i+1] / 8192.f};
}

// Sample four stretches across the dwell so one vertical interval or transient
// cannot dominate the power estimate. Remove the adapter's DC before ranking.
double survey(const int16_t *iq, size_t pairs, kp::cf *x, AnalogScan &out) {
    constexpr size_t part = block / 4;
    std::complex<double> sum{};
    double power = 0;
    size_t clipped = 0;
    for (size_t k = 0; k < 4; ++k)
        convert(iq + 2 * (k * (pairs / 4)), part, x + k * part);
    for (size_t i = 0; i < block; ++i) {
        sum += x[i];
        power += std::norm(std::complex<double>(x[i]));
        clipped += std::max(std::abs(x[i].real()), std::abs(x[i].imag())) >= 8000.f / 8192.f;
    }
    const auto mean = sum / double(block);
    const double dc = std::norm(mean);
    const double ac = std::max(0., power / block - dc);
    out.dcDbfs = 10 * std::log10(std::max(1e-12, dc));
    out.acDbfs = 10 * std::log10(std::max(1e-12, ac));
    out.clipped = double(clipped) / block;
    if (ac == 0) return 0;

    // A quiet picture can have an extremely narrow or fragmented spectrum.
    // Keep a second mixer estimate from the mean adjacent-sample phase step.
    std::complex<double> lag{};
    for (size_t i = 0; i < block; ++i) {
        x[i] -= kp::cf(mean);
        if (i % part) lag += x[i] * std::conj(x[i-1]);
    }
    const double hz = std::arg(lag) * fs / (2 * std::numbers::pi);
    out.coherence = std::abs(lag) / (block * ac);
    out.phaseHz = hz;
    return std::abs(lag) > 0.2 * block * ac && std::abs(hz) <= limitHz ? hz : 0;
}

AnalogScan check(const int16_t *iq, size_t pairs, kp::cf *x, double shift, AnalogScan result) {
    kp::FrontEnd video(fs, shift, nullptr);
    for (size_t start = 0; start < pairs; start += block) {
        const auto count = std::min(block, pairs - start);
        convert(iq + 2*start, count, x);
        video.feed(x, count);
    }
    const auto s = video.stats();
    result.line = 100. * s.lock_recent;
    result.syncSnr = s.sync_snr;
    const double period = std::string_view(s.std_name) == kp::kPal.name ? kp::kPal.T_us : kp::kNtsc.T_us;
    const double depth = s.blank - s.tip;
    // An acquisition, or a frame emitted while coasting, can be pure snow.
    // Require actual horizontal pulses and at least one non-coasted field.
    if (!s.acquisitions || s.acquiring || s.holding || s.lines <= 200 ||
        s.lock_recent <= 0.60f || s.lines_locked < 0.55 * s.lines ||
        s.fields <= s.fields_coasted || std::abs(s.line_us - period) > 0.20 ||
        depth < 0.2 || depth > 5.5) return result;

    // The spectral centroid changes with scene brightness. Compare adjacent
    // tuning steps using the same point on the FM waveform (blanking). This
    // can differ from the VTX's nominal channel by a few MHz.
    result.offsetHz = shift + s.sign * s.blank * 1e6;
    if (std::abs(result.offsetHz) > limitHz) return result;
    result.valid = true;
    result.standard = s.std_name;
    result.colour = s.colour;
    // Prefer stable sync and colour, retain genuine monochrome video. A loud
    // carrier alone never qualifies. Avoid clipping and the edge of the band.
    result.score = 60. * s.lock_recent + (s.colour ? 15. : 0.)
                 + 10. * std::clamp(std::log1p(std::max(0.,result.syncSnr)) / 5., 0., 1.)
                 + 10. * std::clamp(result.snr / 25., 0., 1.)
                 + 5. * (1. - std::abs(result.offsetHz) / limitHz)
                 - 15. * std::min(1., 20. * result.clipped);
    return result;
}
} // namespace

AnalogScan survey_analog(const int16_t *iq,size_t pairs) {
    AnalogScan out;
    if(!iq || pairs<block) return out;
    std::vector<kp::cf> x(block);
    survey(iq,pairs,x.data(),out);
    kp::Psd psd(1024);
    psd.add(x.data(),block);
    out.snr=kp::carrier_snr(psd.db(),fs,16.5e6);
    return out;
}

// Use exactly the mixer setting that will be used for live video. A lock
// obtained only after digitally moving a sideband is insufficient.
AnalogScan verify_analog(const int16_t *iq,size_t pairs) {
    if(!iq || pairs<3600000) return {};
    std::vector<kp::cf> x(block);
    return check(iq,pairs,x.data(),0,survey_analog(iq,pairs));
}

AnalogScan scan_analog(const int16_t *iq, size_t pairs, double knownOffsetHz) {
    AnalogScan base;
    if (!iq || pairs < 3600000) return base; // 60 ms acquisition + 30 ms of line/field evidence
    std::vector<kp::cf> x(block);
    const double phaseHz = survey(iq, pairs, x.data(), base);
    if (base.acDbfs <= -120) return base;
    if (!std::isfinite(knownOffsetHz) || std::abs(knownOffsetHz) > limitHz) knownOffsetHz = 0;

    kp::Psd psd(1024);
    psd.add(x.data(), block);
    const auto db = psd.db();
    base.snr = kp::carrier_snr(db, fs, 16.5e6);
    auto humps = kp::find_humps(db, fs, 18e6);
    std::sort(humps.begin(), humps.end(), [](const auto &a, const auto &b) {
        return a.snr_db > b.snr_db;
    });
    AnalogScan best = base;
    std::vector<double> tried;
    auto attempt = [&](double shift, double snr) {
        if (std::abs(shift) > limitHz) return;
        for (double prev : tried) if (std::abs(prev - shift) < 3e6) return;
        tried.push_back(shift);
        auto candidate = base;
        candidate.snr = snr;
        candidate = check(iq, pairs, x.data(), shift, candidate);
        if (candidate.score > best.score || (!best.valid && candidate.line > best.line))
            best = candidate;
    };
    for (const auto &h : humps) {
        attempt(h.offset_hz, h.snr_db);
        if (tried.size() == 2) break;
    }
    if (!best.valid && phaseHz != 0 && tried.size() < 2) attempt(phaseHz, base.snr);
    if (!best.valid && tried.size() < 2) attempt(knownOffsetHz, base.snr);
    return best;
}

} // namespace rx

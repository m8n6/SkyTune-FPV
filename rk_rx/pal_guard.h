// SPDX-License-Identifier: GPL-2.0-only
// 40 MS/s Q14/I14 -> Kepyur 20 MS/s PAL. Limited to hard invalid slots and
// the finite support of the receiver filters. Delay 2 x 204.8 us.
// A small private history keeps originals so masked data never feed back.
#pragma once
#include <array>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <vector>

struct PALGuard {
    static constexpr unsigned F = 4096, ring = 8 * F, wrap = ring - 1, H = 1280;
    // FrontEnd includes a 23-tap decimating halfband (5.5 output samples),
    // a 23-tap channel filter (11, even when bypassed), and a discriminator (0.5).
    static constexpr unsigned center = 17, pad = 10, lookahead = 2;
    struct Stats {
        uint64_t zeros = 0, rails = 0, marked = 0, changed = 0, spikes_before = 0, spikes_after = 0;
        uint64_t fallback = 0;
        double power = 0;
    };
    std::array<float, ring> hist{};
    std::array<uint8_t, ring> bad{};
    std::array<Stats, 8> meta{};
    std::array<uint8_t, 48> spill{};
    // A signed 32-bit demod position runs out after 107.37 s at 20 MS/s.
    // Keep the absolute position and the ring subscript separate.
    int64_t limit = 0;
    Stats total{};
    static void add(Stats &a, const Stats &s)
    {
        a.zeros += s.zeros;
        a.rails += s.rails;
        a.marked += s.marked;
        a.changed += s.changed;
        a.spikes_before += s.spikes_before;
        a.spikes_after += s.spikes_after;
        a.power += s.power;
        a.fallback += s.fallback;
    }
    // A clipped input has a distinctive code in these 14-bit slots.
    void accept(uint64_t chunk, const uint16_t *raw, const std::vector<float> &demod)
    {
        unsigned base = (chunk * F) & wrap;
        auto &s = meta[chunk % 8];
        s = {};
        std::copy_n(demod.data(), F, &hist[base]);
        std::array<uint8_t, F + 48> valid{};
        std::copy(spill.begin(), spill.end(), valid.begin());
        unsigned blank = 0, rail = 0;
        uint64_t sampled_power = 0;
        // Examine both complex input samples that contribute at one output tick.
        for (unsigned j = 0; j < 2 * F; j++) {
            const uint16_t a = raw[j * 2], b = raw[j * 2 + 1];
            const bool z = (a | b) == 0;
            const bool clip = (unsigned(a) - 8188u <= 8u) || (unsigned(b) - 8188u <= 8u);
            if (z || clip) {
                blank += z;
                rail += clip;
                std::fill_n(&valid[j / 2 + center - pad], 2 * pad + 1, 1);
            }
        }
        for (unsigned j = 0; j < 2 * F; j += 16) {
            const int a = int(raw[j * 2] ^ 8192) - 8192;
            const int b = int(raw[j * 2 + 1] ^ 8192) - 8192;
            sampled_power += a * a + b * b;
        }
        std::copy_n(valid.data(), F, &bad[base]);
        std::copy_n(&valid[F], spill.size(), spill.data());
        s.zeros = blank;
        s.rails = rail;
        s.power = double(sampled_power) * 16;
        limit = (chunk + 1) * F;
    }
    bool good(int64_t j) const
    {
        return j >= 0 && j < limit && (limit - j <= ring) && !bad[j & wrap];
    }
    // Same PAL chroma orientation after four lines. Prefer two nearby
    // independent observations. Bridge only short holes with good endpoints.
    void release(uint64_t chunk, std::vector<float> &out, Stats &diag)
    {
        const int64_t base = static_cast<int64_t>(chunk) * F;
        const unsigned slot = base & wrap;
        auto s = meta[chunk % 8];
        out.resize(F);
        std::copy_n(hist.data() + slot, F, out.data());
        for (unsigned p = 0; p < F;) {
            if (!bad[slot + p]) {
                ++p;
                continue;
            }
            unsigned b = p;
            while (p < F && bad[slot + p])
                ++p;
            s.marked += p - b;
            int64_t left = base + b - 1, right = base + p;
            int max_gap = 160;
            for (int j = 0; j < max_gap && left >= 0 && !good(left); ++j)
                --left;
            for (int j = 0; j < max_gap && right < limit && !good(right); ++j)
                ++right;
            if (!good(left) || !good(right) || right - left > max_gap)
                continue;
            float l = 0, r = 0;
            int nl = 0, nr = 0;
            for (int j = 0; j < 10; j++) {
                if (good(left - j)) {
                    l += hist[(left - j) & wrap];
                    nl++;
                }
                if (good(right + j)) {
                    r += hist[(right + j) & wrap];
                    nr++;
                }
            }
            l /= nl;
            r /= nr;
            for (unsigned k = b; k < p; k++) {
                int64_t t = base + k;
                int64_t a = t - 4 * H, c = t + 4 * H;
                bool ga = good(a), gc = good(c);
                const float interp = l + (r - l) * float(t - left) / (right - left);
                float probe = interp;
                if (ga && gc)
                    probe = (hist[a & wrap] + hist[c & wrap]) * .5f;
                else if (ga || gc)
                    probe = hist[(ga ? a : c) & wrap];
                else
                    ++s.fallback;
                const float blend = std::clamp(
                    1.f - std::max(0.f, std::abs(probe - interp) - .55f) * .45f, .1f, 1.f);
                out[k] = interp + blend * (probe - interp);
                ++s.changed;
            }
        }
        unsigned before = 0, after = 0;
        for (unsigned k = 0; k < F; k++) {
            before += std::abs(hist[slot + k]) > 5.8f;
            after += std::abs(out[k]) > 5.8f;
        }
        s.spikes_before = before;
        s.spikes_after = after;
        add(total, s);
        diag = total;
    }
};

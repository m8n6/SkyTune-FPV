// SPDX-License-Identifier: GPL-2.0-only
#include "pal_guard.h"
#include <array>
#include <stdexcept>
#include <cstdio>
struct Result {
    std::vector<float> fm;
    PALGuard::Stats stats;
};
static Result replay(uint64_t first)
{
    Result out{};
    PALGuard g;
    std::array<uint16_t, 2 * 2 * PALGuard::F> raw{};
    std::vector<float> d(PALGuard::F), buf;
    for (unsigned n = 0; n < 16; ++n) {
        raw.fill(100);
        for (unsigned k = 0; k < d.size(); ++k)
            d[k] = float((k + 119 * n) % 254) / 255;
        if (n == 7 || n == 8) {
            for (auto pos : {0u, 4020u, 4090u}) {
                raw[pos * 4] = 8191;
                d[(pos + 17) % PALGuard::F] = 9.f;
            }
        }
        g.accept(first + n, raw.data(), d);
        if (n >= 2) {
            g.release(first + n - 2, buf, out.stats);
            out.fm.insert(out.fm.end(), buf.begin(), buf.end());
        }
    }
    return out;
}
int main()
{
    const Result ref = replay(0);
    if (!ref.stats.changed)
        return 1;
    for (uint64_t n : {1ull << 19, 1ull << 20, 1ull << 32, 1ull << 38}) {
        auto r = replay(n - 8);
        if (r.fm != ref.fm || r.stats.changed != ref.stats.changed ||
            r.stats.marked != ref.stats.marked)
            return 2;
    }
    std::puts("PASS: identical repairs across 2^31, 2^32 sample and 2^32, 2^38 chunk boundaries.");
}

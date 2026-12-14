// SPDX-License-Identifier: GPL-2.0-only
#include "engine.h"

int main()
{
    std::array<U16, 2 * B> words{};
    std::array<kp::cf, B> out{};
    for (unsigned base : {0u, B}) {
        for (unsigned i = 0; i < B; ++i) {
            words[i * 2] = base + i;
            words[i * 2 + 1] = 0x3fff - (base + i);
        }
        if (!unpack(words.data(), out.data()))
            return 1;
        for (unsigned i = 0; i < B; ++i) {
            auto signed14 = [](int v) { return (v - (v >= 8192 ? 16384 : 0)) / 8192.f; };
            if (out[i].real() != signed14(words[2 * i + 1]) ||
                out[i].imag() != signed14(words[2 * i]))
                return 2;
        }
    }
    for (unsigned k : {0u, 1u, 2 * B - 2, 2 * B - 1}) {
        for (unsigned bit : {0x4000u, 0x8000u}) {
            words[k] |= bit;
            if (unpack(words.data(), out.data()))
                return 3;
            words[k] &= 0x3fff;
        }
    }
    std::puts("Verified Q,I order and all signed 14-bit component values.");
}

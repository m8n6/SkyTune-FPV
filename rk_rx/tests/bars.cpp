// SPDX-License-Identifier: GPL-2.0-only
// Reference signal only. Reuse Kepyur's synthetic colour bars without
// running its tests. The FM and 14-bit complex sampling below are separate.
#define main kepyur_decoder_test_main
#include "native/tests/decoder_tests.cpp"
#undef main

int main(int argc, char **argv)
{
    if (argc != 3 || (std::string_view(argv[1]) != "PAL" && std::string_view(argv[1]) != "NTSC"))
        return 1;
    const Tv &tv = std::string_view(argv[1]) == "PAL" ? kPalTv : kNtscTv;
    const double rate = std::atof(argv[2]);
    if (rate != 40e6)
        return 1;
    const Signal s = bar_video(tv, 0.22);
    double phase = 0;
    uint16_t iq[4096]; // 2048 complex samples
    size_t n = 0;
    for (size_t i = 0; i < 8388608; i++) {
        const double at = i * kFs / rate;
        const size_t a = static_cast<size_t>(at);
        if (a + 1 >= s.d.size())
            break;
        const double deviation = s.d[a] + (at - a) * (s.d[a + 1] - s.d[a]);
        // The camera is 5 MHz above the LO in the RK receiver.
        phase = std::remainder(phase + 2 * M_PI * 1e6 / rate * (deviation + 5.0), 2 * M_PI);
        iq[n++] = static_cast<uint16_t>(std::lround(4096 * std::sin(phase))) & 0x3fff;
        iq[n++] = static_cast<uint16_t>(std::lround(4096 * std::cos(phase))) & 0x3fff;
        if (n == 4096) {
            if (std::fwrite(iq, sizeof(uint16_t), n, stdout) != n)
                return 1;
            n = 0;
        }
    }
    return std::fwrite(iq, sizeof(uint16_t), n, stdout) == n ? 0 : 1;
}

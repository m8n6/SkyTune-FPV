#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace rx {

struct AnalogScan {
    bool valid = false;
    double score = 0;       // 0..100, rank only valid results
    double offsetHz = 0;    // estimated FM blanking frequency relative to the hardware LO
    double line = 0;        // recently locked horizontal syncs, percent
    double snr = 0;         // smoothed carrier / local spectrum floor, dB
    bool colour = false;
    std::string standard;   // PAL or NTSC if valid
    double acDbfs = -120, dcDbfs = -120;
    double clipped = 0;     // fraction of pairs near a 14-bit rail
    double syncSnr = 0;     // sync depth / noise, linear
    double phaseHz = 0, coherence = 0;
};

// One continuous 40 MS/s CS16 capture after tuning has settled. Use ~105 ms
// (4,194,304 pairs). knownOffsetHz is a fallback mixer hint, relative to the LO.
AnalogScan scan_analog(const int16_t *iq, size_t pairs, double knownOffsetHz = 0);
AnalogScan survey_analog(const int16_t *iq, size_t pairs);
AnalogScan verify_analog(const int16_t *iq, size_t pairs);

} // namespace rx

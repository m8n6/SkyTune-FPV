// SPDX-License-Identifier: GPL-2.0-only
#include "iq_source.h"
#include <stdexcept>

namespace sky {
std::unique_ptr<IqSource> make_mt7921();
std::unique_ptr<IqSource> make_xr1710g();

std::unique_ptr<IqSource> make_source(Device device) {
    switch(device) {
    case Device::MT7921: return make_mt7921();
    case Device::XR1710G: return make_xr1710g();
    }
    throw std::invalid_argument("Unknown IQ source");
}
} // namespace sky

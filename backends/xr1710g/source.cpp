// SPDX-License-Identifier: GPL-2.0-only
#include "../iq_source.h"
#include <stdexcept>

namespace sky {
// Windows build (2026-12-18). The Linux CLI links shm.cpp instead.
// Never substitute the USB radio for a different requested input.
std::unique_ptr<IqSource> make_xr1710g() {
    throw std::logic_error("XR1710G requires the separate Linux shared memory receiver");
}
} // namespace sky

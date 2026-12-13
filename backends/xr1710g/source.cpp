// SPDX-License-Identifier: GPL-2.0-only
#include "../iq_source.h"
#include <stdexcept>

namespace sky {
// Reserved extension point. Never substitute the USB radio or start a
// network session when the requested backend has not been implemented.
std::unique_ptr<IqSource> make_xr1710g() {
    throw std::logic_error("XR1710G is planned and has no transport implementation yet");
}
} // namespace sky

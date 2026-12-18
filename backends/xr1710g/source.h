// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../iq_source.h"

namespace sky {
// Read-only Linux consumer of the local w1700k-stream v1 shared ring.
// The caller declares a fixed center and one 40 MS/s chain. No radio control.
std::unique_ptr<IqSource> make_xr1710g();
std::unique_ptr<IqSource> make_xr1710g(const std::string &name);
}  // namespace sky

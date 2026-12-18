// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/material_commands.hpp"

namespace adi::clip_edit {
/// Worker only. Capture all contributing audio tracks together before devices
/// and mixer, then prepare a single range replacement for commitMaterial.
[[nodiscard]] MaterialEdit prepareAudioConsolidation(Store&, const RangeSelection&, std::uint32_t sampleRate,
                                                     render::Control = {});
}

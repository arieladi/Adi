// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace adi {
// SC-56. User-facing values are one-based. Zero denotes an unset selector.
struct MidiProgram {
    int bank = 0, subBank = 0, program = 0;
    bool operator==(const MidiProgram&) const = default;
};
} // namespace adi

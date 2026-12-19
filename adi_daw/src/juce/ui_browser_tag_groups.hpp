// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <set>
#include <string>
#include <string_view>

namespace adi::ui::browser_tags {
using TagSet = std::set<std::string>;
inline const TagSet soundTags{"Bass", "Brass", "Guitar & Plucked", "Lead", "Mallets", "Pad", "Piano & Keys", "Strings",
                    "Voice", "Woodwind", "Ambience & FX"};
inline const TagSet character{"Acoustic", "Analog", "Arpeggiated", "Basic", "Bright", "Chord", "Cinematic", "Evolving",
                       "Lo-fi & Vinyl", "Spacious", "Stab", "Synthetic", "Textural"};
inline std::string_view groupOf(const std::string &tag) {
    if (soundTags.contains(tag)) return "Sounds";
    if (character.contains(tag)) return "Character";
    return tag == "Drums" ? "Drums" : "Tags";
}
} // namespace adi::ui::browser_tags

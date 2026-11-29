// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>

namespace juce { class File; }

namespace adi::backup {

// Recycle one expired backup, leaving it in place when recycling is unavailable.
[[nodiscard]] bool moveToTrash(const juce::File&);

}  // namespace adi::backup

namespace adi::foundry {

// Native adapter for Session::discard. Recycle the owned folder as one item.
[[nodiscard]] bool moveSessionToTrash(const std::filesystem::path&);

}  // namespace adi::foundry

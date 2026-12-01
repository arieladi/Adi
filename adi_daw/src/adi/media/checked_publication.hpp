// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/publish_file.hpp"

namespace adi::media::detail {

// Atomic no-clobber delivery. Run the check after file sync on each native
// publication attempt. An error leaves the staged file and destination alone.
[[nodiscard]] PublishResult publishCheckedFile(const std::filesystem::path& source,
                                               const std::filesystem::path& target,
                                               PublishHooks,
                                               const std::function<std::error_code()>& beforeRename) noexcept;

} // namespace adi::media::detail

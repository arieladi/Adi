// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#if defined(_WIN32)
#include <filesystem>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace adi::media::detail {
// The caller has already checked FILE_ATTRIBUTE_REPARSE_POINT.
[[nodiscard]] bool permitsWindowsFilter(HANDLE file) noexcept;
// Accept only regular files. When a filter serves the contents, replace
// the no-follow handle with one verified against the same native file ID.
[[nodiscard]] bool openWindowsContents(HANDLE& file, const std::filesystem::path& path,
                                       DWORD sharing, bool append = false, bool* filtered = nullptr) noexcept;
}
#endif

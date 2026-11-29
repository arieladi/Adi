// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/foundry/sound_record.hpp"
#include "adi/ui/library_query.hpp"

#include <map>

namespace adi::foundry {

/// The same immutable file projection as the Browser's other Places, with
/// recipe lookup by the selected audio file. Scan on the library worker.
class BrowserSource {
public:
    [[nodiscard]] const ui::BrowserLibrarySnapshot& files() const noexcept { return files_; }
    [[nodiscard]] const SoundRecord* recipeFor(const std::filesystem::path&) const;
    void appendTo(ui::LibraryListing&) const;

private:
    using Recipes = std::map<std::filesystem::path, SoundRecord>;
    friend BrowserSource scanBrowserSource(const std::filesystem::path&, std::stop_token);
    BrowserSource(ui::LibraryListing, Recipes);
    ui::BrowserLibrarySnapshot files_;
    Recipes recipes_;
};

/// Native ADI's default session location. Resolving it alone creates nothing.
[[nodiscard]] std::filesystem::path defaultSessionRoot();
[[nodiscard]] BrowserSource scanBrowserSource(const std::filesystem::path& sessionRoot, std::stop_token = {});

} // namespace adi::foundry

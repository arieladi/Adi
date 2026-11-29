// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/walk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <stdexcept>
#include <string_view>

namespace {

using namespace adi::foundry;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

double value(const Candidate& candidate, std::string_view id) {
    const auto setting = std::ranges::find(candidate.settings, id, &Setting::id);
    require(setting != candidate.settings.end(), "expected candidate setting");
    return setting->value;
}

} // namespace

int main() {
    try {
        const auto parameters = oneShotParameters();
        require(parameters.size() == 41, "enumerate all 41 writable OneShot parameters");
        std::set<std::string_view> ids;
        for (const auto& parameter : parameters) {
            require(ids.insert(parameter.id).second && !parameter.name.empty() &&
                        std::isfinite(parameter.minimum) && std::isfinite(parameter.maximum) &&
                        parameter.minimum <= parameter.defaultValue && parameter.defaultValue <= parameter.maximum,
                    "report unique IDs and finite ranges with their actual defaults");
        }

        const auto candidates = walkOneShot(29);
        require(candidates.size() == 12 && candidates == walkOneShot(29), "a seed repeats its exact walk");
        require(candidates != walkOneShot(30), "a changed seed changes the generated patches");
        require(walkOneShot(29, 1).front() == candidates.front(), "later candidates do not change the seed's prefix");
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const auto& candidate = candidates[index];
            require(candidate.ordinal == index + 1 && value(candidate, "1") == 1 &&
                        value(candidate, "5") == 0 && value(candidate, "11") == 0 && value(candidate, "32") == 0,
                    "fix one-shot trigger, loop and LFO across the whole walk");
            require(value(candidate, "19") == std::round(value(candidate, "19")), "transpose uses declared steps");
            require(candidate.settings.size() == parameters.size(), "a patch carries all exposed control settings");
            for (std::size_t settingIndex = 0; settingIndex < candidate.settings.size(); ++settingIndex) {
                const auto& setting = candidate.settings[settingIndex];
                const auto& parameter = parameters[settingIndex];
                require(setting.id == parameter.id && setting.value >= parameter.minimum &&
                            setting.value <= parameter.maximum,
                        "patch settings follow catalogue order and the actual control ranges");
            }
        }
        require(value(candidates.front(), "2") == 0 && value(candidates.front(), "3") == 100 &&
                    value(candidates.front(), "12") == 0 && value(candidates.front(), "33") == 0,
                "sample cuts, slicing and LFO shape keep their defaults");
        try {
            (void)walkOneShot(0, 0);
            throw std::runtime_error("zero candidates were accepted");
        } catch (const std::invalid_argument&) {}
        std::puts("PASS: Foundry OneShot inventory and seeded walk");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}

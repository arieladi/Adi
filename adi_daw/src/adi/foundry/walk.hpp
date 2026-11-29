// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace adi::device {
class DeviceInstance;
struct PdDeclarations;
}

namespace adi::foundry {

inline constexpr std::string_view kInstrumentUid = "org.adidaw.builtin.oneshot";
inline constexpr std::string_view kInstrumentVersion = "1";

struct Parameter {
    std::string id;
    std::string name;
    std::string unit;
    double minimum;
    double maximum;
    double defaultValue;
    std::int32_t steps;
};

struct Setting {
    std::string id;
    double value; // The instrument's real units.
    friend bool operator==(const Setting&, const Setting&) = default;
};

struct Candidate {
    std::uint32_t ordinal = 0;
    std::vector<Setting> settings;
    friend bool operator==(const Candidate&, const Candidate&) = default;
};

/// Read writable finite ranges from the same host the renderer uses.
[[nodiscard]] std::vector<Parameter> oneShotParameters();

/// A reproducible walk over the playable subset of those ranges.
[[nodiscard]] std::vector<Candidate> walkOneShot(std::uint64_t seed, std::size_t count = 12);

namespace detail {
[[nodiscard]] std::unique_ptr<device::DeviceInstance> makeOneShot();
[[nodiscard]] const device::PdDeclarations& oneShotDeclarations();
void validateCandidate(const Candidate&);
}

} // namespace adi::foundry

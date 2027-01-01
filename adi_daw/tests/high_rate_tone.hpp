// SPDX-License-Identifier: MIT
#pragma once
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

namespace adi::test {
inline std::vector<float> tone768(double hz, double amplitude) {
    std::vector<float> samples(32768);
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / 768000.));
    return samples;
}

// Ignore the attack when comparing the two steady signals.
inline double tailRms(const std::vector<float> &samples) {
    double sum = 0;
    const auto start = samples.size() / 2;
    for (std::size_t i = start; i < samples.size(); ++i)
        sum += static_cast<double>(samples[i]) * samples[i];
    return std::sqrt(sum / static_cast<double>(samples.size() - start));
}
} // namespace adi::test

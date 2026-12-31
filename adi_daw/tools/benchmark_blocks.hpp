// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace adi::bench {
struct Summary {
    double p50, p99, maximum;
    std::size_t deadlineMisses;
};

inline Summary summarize(std::vector<double> times, double deadline) {
    if (times.empty()) throw std::runtime_error("no measured callbacks");
    std::sort(times.begin(), times.end());
    const auto percentile = [&](std::size_t percent) {
        // Nearest rank; even a single observation has a well-defined rank.
        const std::size_t rank = (times.size() * percent + 99) / 100;
        return times[rank - 1];
    };
    return {percentile(50), percentile(99), times.back(),
            static_cast<std::size_t>(std::count_if(times.begin(), times.end(),
                [deadline](double value) { return value > deadline; }))};
}

int playback(int argc, char** argv);
} // namespace adi::bench

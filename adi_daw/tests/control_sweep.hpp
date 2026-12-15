// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

namespace adi::test {
// Use the real patch endpoints, including every intermediate menu choice.
// Measure the natural output slope at BOTH levels so a gain increase isn't
// itself called a click. Include the boundary sample and delayed echoes.
template<class Device, class Configure, class Check>
void sweepControls(const char* patch, Configure configure, Check check) {
    std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() / "pd/devices" / patch);
    std::string line;
    int seen = 0;
    while (std::getline(file, line)) {
        const auto pos = line.find("adi.param ");
        if (pos == std::string::npos) continue;
        std::istringstream row(line.substr(pos));
        std::string word, unit, kind, name;
        int id;
        double low, high, initial;
        if (!(row >> word >> word >> id >> low >> high >> initial >> unit >> kind >> name)) continue;
        ++seen;
        const auto param = static_cast<typename Device::Param>(id - 1);
        auto move = [&](double from, double to) {
            auto d = std::make_unique<Device>();
            std::size_t warm = 12000, watch = 4800;
            configure(*d, param, warm, watch);
            d->set(param, from);
            d->prepare(48000);
            warm += 54; // change near a crest
            std::vector<float> x(warm + watch + 4800), l(x.size()), r(x.size());
            for (std::size_t i = 0; i < x.size(); ++i)
                x[i] = static_cast<float>(.5 * std::sin(2 * std::numbers::pi * 220 * double(i) / 48000));
            auto play = [&](std::size_t at, std::size_t n) {
                auto* a = x.data() + at;
                if constexpr (requires { d->process(a,a,a,a,n,a,a); })
                    d->process(a, a, l.data()+at, r.data()+at, n, a, a);
                else
                    d->process(a, a, l.data()+at, r.data()+at, n);
            };
            play(0, warm);
            d->set(param, to);
            play(warm, x.size() - warm);
            double normal = 0, peak = 0;
            std::size_t offset = 0;
            bool finite = true;
            for (std::size_t i = warm - 4800; i < x.size(); ++i) {
                const double step = std::max(std::abs(l[i] - l[i-1]), std::abs(r[i] - r[i-1]));
                finite &= std::isfinite(l[i]) && std::isfinite(r[i]);
                if (i < warm || i >= warm + watch) normal = std::max(normal, step);
                else if (step > peak) {
                    peak = step;
                    offset = i - warm;
                }
            }
            const bool ok = finite && peak <= 2 * normal + 1e-6;
            if (!ok) std::printf("%s %s %g -> %g step %.7f at +%zu (natural %.7f)\n",
                                 patch, name.c_str(), from, to, peak, offset, normal);
            check(ok, "no click across a live control change");
        };
        move(low, high);
        move(high, low);
        if (kind == "menu")
            for (double v = low + 1; v < high; ++v) {
                move(low, v);
                move(v, low);
            }
    }
    check(seen == Device::Count, "every patch control was exercised");
}
} // namespace adi::test

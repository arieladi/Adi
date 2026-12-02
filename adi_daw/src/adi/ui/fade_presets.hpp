// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The fade editor's presets (sheet fades-1, 3: "Presets", Save, Delete, "Make this the fade new fades start
// from"). A preset is a saved fade: its curve's points, and its length in the unit it was typed in. Like the
// Export page's presets (export_presets.hpp) it is no project state: the user's fades live in one file of the
// app's data, as JSON, never in the settings registry. The fade new fades start from is kept in the same file.
// No JUCE: the editor uses it and the tests read and write it.
#pragma once
#include "adi/clip_fade_shapes.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <vector>
namespace adi::ui {
struct FadePreset {
    engine::FadeShape shape;
    double length = 0; // 0: the preset keeps the fade's length as it is
    std::string unit = "ms";
    bool operator==(const FadePreset &) const = default;
};
class FadePresets {
  public:
    static constexpr int kVersion = 1;
    static nlohmann::json toJson(const FadePreset &preset) {
        auto points = nlohmann::json::array();
        for (const auto &point : preset.shape)
            points.push_back({{"position", point.position}, {"gain", point.gain}, {"tension", point.tension}});
        return {{"shape", points}, {"length", preset.length}, {"unit", preset.unit}};
    }
    // A preset as saved; none when it is not one this version reads, or its curve is not a valid fade.
    static std::optional<FadePreset> fromJson(const nlohmann::json &saved) {
        try {
            if (!saved.is_object())
                return std::nullopt;
            FadePreset preset;
            for (const auto &point : saved.at("shape"))
                preset.shape.push_back({point.at("position").get<double>(), point.at("gain").get<double>(),
                                        point.at("tension").get<double>()});
            clip_fade_shapes::validate(preset.shape);
            if (preset.shape.size() < 2)
                return std::nullopt;
            preset.length = saved.value("length", 0.);
            preset.unit = saved.value("unit", std::string("ms"));
            if (!std::isfinite(preset.length) || preset.length < 0 || (preset.unit != "ms" && preset.unit != "beats"))
                return std::nullopt;
            return preset;
        } catch (const std::exception &) {
            return std::nullopt;
        }
    }
    // The user's fades in their file's text; a file that cannot be read gives none.
    void load(const std::string &text) {
        presets_.clear();
        start_.reset();
        try {
            const auto file = nlohmann::json::parse(text);
            if (!file.is_object() || file.value("version", 0) != kVersion)
                return;
            if (file.contains("presets") && file.at("presets").is_object())
                for (const auto &[name, saved] : file.at("presets").items())
                    if (auto preset = fromJson(saved); preset && !name.empty())
                        presets_[name] = std::move(*preset);
            if (file.contains("start"))
                start_ = fromJson(file.at("start"));
        } catch (const nlohmann::json::exception &) {
        }
    }
    std::string dump() const {
        nlohmann::json saved = nlohmann::json::object();
        for (const auto &[name, preset] : presets_)
            saved[name] = toJson(preset);
        nlohmann::json file{{"version", kVersion}, {"presets", saved}};
        if (start_)
            file["start"] = toJson(*start_);
        return file.dump(2);
    }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto &entry : presets_)
            out.push_back(entry.first);
        return out;
    }
    const FadePreset *find(const std::string &name) const {
        const auto at = presets_.find(name);
        return at == presets_.end() ? nullptr : &at->second;
    }
    void put(const std::string &name, FadePreset preset) { presets_[name] = std::move(preset); }
    bool erase(const std::string &name) { return presets_.erase(name) > 0; }
    // The fade a new fade starts from: its curve is given to a fade made where a clip had none.
    const std::optional<FadePreset> &start() const noexcept { return start_; }
    void setStart(std::optional<FadePreset> preset) { start_ = std::move(preset); }

  private:
    std::map<std::string, FadePreset> presets_;
    std::optional<FadePreset> start_;
};
} // namespace adi::ui

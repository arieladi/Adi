// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/ui/parameter_feed.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace juce { class Graphics; class String; template <typename Value> class Rectangle; }
namespace adi::engine { struct Snapshot; }

namespace adi::ui::builtin_card {

// Card body coordinates are thousandths of its width and height.
struct Area {
    int x = 0, y = 0, w = 0, h = 0;
};

enum class Style { Knob, Main, Mod, Switch, Choices, Menu, Field };
struct Control {
    std::string_view id;
    Area area;
    Style style = Style::Knob;
    std::string_view label{};
    std::span<const std::string_view> choices{};
    int select = -1; // an edit also selects this index in selection[0]
    int choiceColumns = 0;
    double dialCentre = .5; // stored normalised value at half of the dial travel
    // Sparse choices retain their original wire values for older projects.
    std::span<const double> positions{};
    double choiceValue(std::size_t index, std::size_t count) const noexcept {
        return positions.size() == count ? positions[index] : static_cast<double>(index) / static_cast<double>(count - 1);
    }
};

struct Selection {
    std::array<int, 3> index{};
};
struct Selector {
    Area area;
    int index;
    std::span<const std::string_view> labels;
    std::span<const std::string_view> (*resolveLabels)(const DevicePanelData &, const Selection &) noexcept = nullptr;
    std::uint32_t colour = 0;
};
struct Handle {
    float x = 0.f, y = 0.f;
    std::string_view xParameter{}, yParameter{};
    int select = -1;
    std::uint32_t colour = 0;
    std::string_view label{};
    bool relativeY = false;
};
enum class Signal { Spectrum, Waveform, None };
using Curve = double (*)(const DevicePanelData &, const Selection &, double x) noexcept;
using Handles = std::size_t (*)(const DevicePanelData &, const Selection &, std::span<Handle>) noexcept;
using Resolve = std::string_view (*)(std::string_view, const DevicePanelData &, const Selection &) noexcept;
using DragValue = double (*)(std::string_view, const DevicePanelData &, const Selection &, double value) noexcept;
using Decoration = void (*)(juce::Graphics &, juce::Rectangle<float>, const DevicePanelData &,
                            const Selection &, const engine::Snapshot *);
using Enabled = bool (*)(std::string_view id, const DevicePanelData &, const Selection &) noexcept;
using Tint = std::uint32_t (*)(std::string_view id, const DevicePanelData &, const Selection &) noexcept;
using SliderText = juce::String (*)(std::string_view id, const DevicePanelData &, const Selection &);
using CurveSamples = void (*)(const DevicePanelData &, const Selection &, double sampleRate,
                              std::span<float> values) noexcept;
using SnapshotCurve = bool (*)(const DevicePanelData &, const engine::Snapshot *, std::span<float>) noexcept;
struct View {
    int width = 0; // width at a 230 px body height
    std::span<const Control> controls{};
    Area graph{}, sample{}, meter{20, 50, 35, 650};
    std::span<const Selector> selectors{};
    bool complete = false; // all controls are reachable within the authored layout and its selectors
    Area decoration{};
};
struct Profile {
    std::string_view uid;
    View face, opened{};
    Signal signal = Signal::Spectrum;
    Curve curve = nullptr;
    Curve secondCurve = nullptr;
    Handles handles = nullptr;
    Resolve resolve = nullptr;
    DragValue dragValue = nullptr;
    bool existingOpenedView = false;
    Selection initial{};
    Decoration decorate = nullptr;
    Enabled enabled = nullptr;
    Tint tint = nullptr;
    SliderText sliderText = nullptr;
    CurveSamples curveSamples = nullptr;
    std::uint32_t curveTint = 0;
    SnapshotCurve snapshotCurve = nullptr;
};

// Empty id yields no control. Unknown ids can be omitted by a view.
[[nodiscard]] const panel::Record *record(const DevicePanelData &, std::string_view) noexcept;
[[nodiscard]] double value(const DevicePanelData &, std::string_view, double fallback = 0.) noexcept;
[[nodiscard]] std::string_view numericId(int) noexcept;
[[nodiscard]] const Profile *profileFor(std::string_view uid) noexcept;

} // namespace adi::ui::builtin_card

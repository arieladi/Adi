// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/walk.hpp"

#include "adi/builtin_catalog.hpp"
#include "adi/dsp/oneshot.hpp"
#include "juce/builtin_host.hpp"
#include "juce/pd_declarations.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace adi::foundry {
namespace {

using OneShot = device::OneShot;

struct WalkRule {
    OneShot::Param parameter;
    int minimum;
    int maximum;
    int divisor = 1;
};

constexpr std::uint32_t kMaxCandidates = 256;

// Pitch is in semitones/cents, gain in dB, fades in milliseconds, and the
// low-pass frequency/resonance in Hz/percent. Others keep the host default.
constexpr WalkRule kWalk[] {
    {OneShot::Mode, 1, 1},      // One-Shot
    {OneShot::LoopOn, 0, 0},
    {OneShot::Snap, 0, 0},
    {OneShot::Gate, 0, 0},      // Trigger
    {OneShot::Gain, -30, 0, 10},
    {OneShot::Volume, -110, -40, 10},
    {OneShot::Transpose, -9, 9},
    {OneShot::Detune, -100, 100, 10},
    {OneShot::FadeIn, 1, 15, 10},
    {OneShot::FadeOut, 4, 20},
    {OneShot::FilterOn, 1, 1},
    {OneShot::FilterType, 0, 0}, // Low-pass
    {OneShot::Slope, 0, 0},      // 12 dB
    {OneShot::Cutoff, 3600, 15800},
    {OneShot::Resonance, 0, 18},
    {OneShot::LfoOn, 0, 0},
};

const WalkRule* ruleFor(std::int32_t id) {
    const auto rule = std::ranges::find_if(kWalk, [id](const WalkRule& entry) {
        return static_cast<int>(entry.parameter) + 1 == id;
    });
    return rule == std::end(kWalk) ? nullptr : rule;
}

// SplitMix64 with explicit unsigned arithmetic. Standard-library
// distributions need not give the same sequence across platforms.
std::uint64_t next(std::uint64_t& state) {
    auto z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

double valueInRealUnits(int value, int divisor) {
    return static_cast<double>(value) / divisor;
}

} // namespace

std::unique_ptr<device::DeviceInstance> detail::makeOneShot() {
    rows::PluginRef reference;
    reference.id = 1;
    reference.format = "internal";
    reference.uid = kInstrumentUid;
    reference.name = "OneShot";
    reference.vendor = "ADI";
    reference.version = kInstrumentVersion;
    engine::DeviceRequest request;
    request.ref = &reference;
    std::string error;
    auto instance = device::makeBuiltinDevice(request, error);
    if (!instance || !instance->loaded() || instance->eventFlow() != engine::EventFlow::Consume)
        throw std::runtime_error("could not load Foundry's built-in OneShot: " + error);
    return instance;
}

const device::PdDeclarations& detail::oneShotDeclarations() {
    static const auto declarations = device::parsePdDeclarations(builtinDeclarations(kInstrumentUid));
    if (declarations.params.size() != static_cast<std::size_t>(OneShot::Count) || !declarations.problems.empty())
        throw std::runtime_error("Foundry needs the complete OneShot control declarations");
    return declarations;
}

std::vector<Parameter> oneShotParameters() {
    auto instance = detail::makeOneShot();
    std::vector<Parameter> parameters;
    for (std::int32_t index = 0; index < instance->paramCount(); ++index) {
        const auto* param = instance->paramAt(index);
        if (!param || param->id.empty() || param->missing || !param->hasRealRange ||
            !param->defaultValue.hasReal || !std::isfinite(param->minReal) || !std::isfinite(param->maxReal) ||
            param->minReal >= param->maxReal || !std::isfinite(param->defaultValue.real) ||
            param->defaultValue.real < param->minReal || param->defaultValue.real > param->maxReal ||
            !instance->setParam(param->id, param->defaultValue))
            continue;
        parameters.push_back({param->id, param->name, param->unit, param->minReal, param->maxReal,
                              param->defaultValue.real, param->stepCount});
    }
    return parameters;
}

std::vector<Candidate> walkOneShot(std::uint64_t seed, std::size_t count) {
    if (count == 0 || count > kMaxCandidates)
        throw std::invalid_argument("invalid Foundry candidate count");
    const auto inventory = oneShotParameters();
    const auto& declared = detail::oneShotDeclarations().params;
    if (inventory.size() != declared.size())
        throw std::runtime_error("Foundry needs all OneShot controls to be writable");
    std::vector<const WalkRule*> rules;
    for (std::size_t index = 0; index < inventory.size(); ++index) {
        const auto& parameter = inventory[index];
        const auto& declaration = declared[index];
        const auto* rule = ruleFor(declaration.id);
        if (parameter.id != std::to_string(declaration.id) || parameter.defaultValue != declaration.def ||
            (rule && (parameter.minimum > valueInRealUnits(rule->minimum, rule->divisor) ||
                      parameter.maximum < valueInRealUnits(rule->maximum, rule->divisor) ||
                      (parameter.steps > 0 && rule->divisor != 1))))
            throw std::runtime_error("OneShot changed Foundry parameter " + parameter.id);
        rules.push_back(rule);
    }

    std::vector<Candidate> candidates;
    for (std::size_t ordinal = 1; ordinal <= count; ++ordinal) {
        Candidate candidate{static_cast<std::uint32_t>(ordinal), {}};
        for (std::size_t index = 0; index < inventory.size(); ++index) {
            const auto* rule = rules[index];
            auto value = inventory[index].defaultValue;
            if (rule) {
                auto choice = rule->minimum;
                if (rule->minimum != rule->maximum) {
                    const auto width = static_cast<std::uint64_t>(rule->maximum - rule->minimum + 1);
                    choice += static_cast<int>(next(seed) % width);
                }
                value = valueInRealUnits(choice, rule->divisor);
            }
            candidate.settings.push_back({inventory[index].id, value});
        }
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

void detail::validateCandidate(const Candidate& candidate) {
    const auto& declared = oneShotDeclarations().params;
    if (candidate.ordinal == 0 || candidate.ordinal > kMaxCandidates ||
        candidate.settings.size() != declared.size())
        throw std::invalid_argument("invalid Foundry patch shape");
    for (std::size_t index = 0; index < candidate.settings.size(); ++index) {
        const auto& setting = candidate.settings[index];
        const auto& parameter = declared[index];
        if (setting.id != std::to_string(parameter.id) || !std::isfinite(setting.value) ||
            setting.value < parameter.min || setting.value > parameter.max)
            throw std::invalid_argument("invalid Foundry parameter value or order");
        if (const auto* rule = ruleFor(parameter.id)) {
            const auto scaled = setting.value * rule->divisor;
            if (scaled < rule->minimum - 1e-9 || scaled > rule->maximum + 1e-9 ||
                std::abs(scaled - std::round(scaled)) > 1e-9)
                throw std::invalid_argument("Foundry parameter is outside its walk range");
        } else if (setting.value != parameter.def) {
            throw std::invalid_argument("Foundry parameter must use its declared default");
        }
    }
}

} // namespace adi::foundry

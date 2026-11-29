// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix_preset_runtime.hpp"
#include "adi/audio/io_audit.hpp"
#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <stdexcept>
namespace adi::mix {
namespace {
void require(bool yes, const char *why) {
    if (!yes)
        throw std::runtime_error(why);
}
void identity(device::DeviceInstance &instance, Function kind) {
    const auto *info = functionInfo(kind);
    require(info && instance.loaded() && instance.identity().format == "internal" &&
                instance.identity().uid == info->uid,
            "native preset function is unavailable");
}
} // namespace
std::optional<FunctionPreset> captureFunctionPreset(device::DeviceInstance &instance, Function kind,
                                                    std::string &error, bool undoBaseline) {
    error.clear();
    try {
        require(!audio::onAudioThread, "preset capture belongs off audio");
        identity(instance, kind);
        FunctionPreset image;
        image.kind = kind;
        require(instance.paramCount() >= 0 && instance.paramCount() <= 65536,
                "excessive native controls");
        for (std::int32_t i = 0; i < instance.paramCount(); ++i) {
            const auto *p = instance.paramAt(i);
            require(p != nullptr, "native parameter declaration is unavailable");
            if (p->missing || (!p->automatable && !p->configurable))
                continue;
            require(image.parameters.emplace(p->id, instance.getParam(p->id).normalized).second,
                    "duplicate native parameter identity");
        }
        const auto roles = instance.stateRoles();
        require(roles.size() <= 16, "excessive native state roles");
        for (const auto &role : roles) {
            auto bytes = undoBaseline ? instance.saveState(role) : instance.savePresetState(role);
            require(!bytes.empty(), "native function returned no authored state");
            require(image.states.emplace(role, std::move(bytes)).second,
                    "duplicate native state role");
        }
        if (!validatePreset(image, error))
            return {};
        return image;
    } catch (const std::exception &e) {
        error = e.what();
        return {};
    }
}
std::optional<FunctionPreset> preflightFunctionPreset(const FunctionPreset &wanted,
                                                      const engine::DeviceLoader &loader,
                                                      const engine::SessionSpec &spec,
                                                      std::string &error) {
    error.clear();
    try {
        require(!audio::onAudioThread, "preset preflight belongs off audio");
        if (!validatePreset(wanted, error))
            return {};
        require(static_cast<bool>(loader), "native preset loader is unavailable");
        const auto &info = *functionInfo(wanted.kind);
        rows::PluginRef ref;
        ref.format = "internal";
        ref.uid = info.uid;
        ref.name = info.name;
        ref.subtype = "effect";
        rows::Device row;
        row.name = info.name;
        engine::DeviceRequest request{&row,           &ref,          spec.sampleRate,
                                      spec.maxFrames, spec.channels, spec.exporting, spec.offline};
        auto instance = loader(request, error);
        require(instance != nullptr, "native preset loader refused the function");
        identity(*instance, wanted.kind);
        const auto roles = instance->stateRoles();
        for (const auto &[role, bytes] : wanted.states) {
            require(std::find(roles.begin(), roles.end(), role) != roles.end(),
                    "unknown native state role");
            require(instance->loadState(role, bytes), "native function refused preset state");
        }
        const auto controlCount = instance->paramCount();
        require(controlCount >= 0 && controlCount <= 65536, "excessive native controls");
        std::unordered_set<std::string> editable;
        for (std::int32_t i = 0; i < controlCount; ++i) {
            const auto *control = instance->paramAt(i);
            require(control != nullptr, "native parameter declaration is unavailable");
            if (!control->missing && (control->automatable || control->configurable))
                require(editable.insert(control->id).second, "duplicate native parameter identity");
        }
        for (const auto &[id, value] : wanted.parameters) {
            require(editable.contains(id), "unknown or read-only preset parameter");
            // Preserve exact physical-float chunks when the numeric mirror is
            // already equal. Never run every control through exp/log again.
            if (instance->getParam(id).normalized != value)
                require(instance->setParam(id, device::ParamValue::fromNormalized(value)),
                        "native function refused preset parameter");
        }
        instance->willBeHanded(spec.precision);
        instance->prepare(spec.sampleRate, spec.maxFrames);
        auto canonical = captureFunctionPreset(*instance, wanted.kind, error);
        if (canonical)
            canonical->enabled = wanted.enabled;
        return canonical;
    } catch (const std::exception &e) {
        if (error.empty())
            error = e.what();
        return {};
    }
}
} // namespace adi::mix

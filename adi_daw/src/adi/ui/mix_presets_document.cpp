// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/media_ops.hpp"
#include "adi/mix_preset_file.hpp"
#include "adi/mix_preset_runtime.hpp"
#include "adi/ui/project_document.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <set>
#include <stdexcept>
namespace adi::ui {
bool ProjectDocument::captureNativePresets(std::int64_t track, std::optional<std::int64_t> only,
                                           std::vector<mix::PresetBaseline> &output, bool recall) {
    output.clear();
    if (!synchronise())
        return false;
    SQLite::Statement channel(store_->db(), "SELECT 1 FROM tracks WHERE id=?");
    channel.bind(1, track);
    if (!channel.executeStep()) {
        error_ = "That channel no longer exists.";
        return false;
    }
    std::set<mix::Function> seen;
    const auto pending = parameterOps_.pendingGestures();
    for (std::size_t i = 0; i < session_.entryCount(); ++i) {
        const auto &entry = session_.entryAt(i);
        if (entry.retired || entry.trackId != track || (only && *only != entry.deviceId))
            continue;
        const auto *info = mix::functionForReference(entry.resolvedFormat, entry.resolvedUid);
        if (!info)
            continue;
        if (!seen.insert(info->kind).second) {
            error_ = "That channel has duplicate native functions.";
            return false;
        }
        const auto held = std::any_of(pending.begin(), pending.end(), [&](const auto &gesture) {
            return gesture.deviceId == entry.deviceId;
        });
        const auto editing = parameterWrites_.lower_bound({entry.deviceId, {}});
        const bool recordingParameter = editing != parameterWrites_.end() && editing->first.first == entry.deviceId;
        const auto recordingNative = std::any_of(nativeWrites_.begin(), nativeWrites_.end(), [&](const auto &pass) {
            return pass.target.ownerId == entry.deviceId;
        });
        if (held || recordingParameter || recordingNative) {
            error_ = "Finish the current function edit before using a preset.";
            return false;
        }
        auto *instance = session_.instanceFor(entry.deviceId);
        if (entry.placeholder || entry.parked || !instance || !instance->loaded()) {
            error_ = "A native function is unavailable; the preset was not applied.";
            return false;
        }
        if (recall && !instance->stateRecallReady()) {
            error_ = "The function is finishing a configuration change. Try the preset again.";
            return false;
        }
        auto image = mix::captureFunctionPreset(*instance, info->kind, error_, recall);
        if (!image)
            return false;
        SQLite::Statement enabled(store_->db(), "SELECT enabled FROM devices WHERE id=?");
        enabled.bind(1, entry.deviceId);
        if (!enabled.executeStep()) {
            error_ = "That function disappeared.";
            return false;
        }
        image->enabled = enabled.getColumn(0).getInt() != 0;
        output.push_back({entry.deviceId, std::move(*image)});
    }
    if (only && output.size() != 1) {
        error_ = "That native function is no longer available.";
        return false;
    }
    if (!only) {
        // Some stored devices, including children of unrealised racks, have no Session entry.
        // Saving their siblings alone would later delete the omitted functions on replacement.
        SQLite::Statement stored(store_->db(),
            "WITH RECURSIVE chains(id) AS (SELECT id FROM device_chains WHERE track_id=? "
            "UNION SELECT child.id FROM chains JOIN devices rack ON rack.chain_id=chains.id "
            "JOIN device_chains child ON child.parent_device_id=rack.id) "
            "SELECT d.id,p.uid FROM chains JOIN devices d ON d.chain_id=chains.id "
            "JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE p.format='internal'");
        stored.bind(1, track);
        std::size_t matched = 0;
        while (stored.executeStep()) {
            const auto *kind = mix::functionForUid(stored.getColumn(1).getString());
            if (!kind)
                continue;
            const auto id = stored.getColumn(0).getInt64();
            const auto present = std::any_of(output.begin(), output.end(), [&](const auto &capture) {
                return capture.device == id && capture.image.kind == kind->kind;
            });
            if (!present) {
                error_ = "A native function on this channel is unavailable. Move it out of its rack or restore it before using a Mix Set.";
                return false;
            }
            ++matched;
        }
        if (matched != output.size()) {
            error_ = "The channel's functions changed. Open the Mix Set again.";
            return false;
        }
    }
    return true;
}
bool ProjectDocument::applyNativePreset(mix::PreparedPresetLoad prepared) {
    if (!prepared.ok) {
        error_ = prepared.error;
        return false;
    }
    const auto result = ops_.commitPrepared(
        std::move(prepared), [](Store &store, mix::PreparedPresetLoad &p, Actor actor) {
            return mix::commitPresetLoad(store, p, actor);
        });
    error_ = result.error;
    if (!result.ok || !synchronise())
        return false;
    // Existing instances receive the common applied-batch receipt on the normal
    // owner drain. New functions are restored by Session's existing load path.
    // No parallel setters, separate snapshot commit or private Undo authority.
    feed_.publish(session_, realisedGeneration_);
    return true;
}
bool ProjectDocument::saveFunctionPreset(const DevicePanelData &expected,
                                         const std::filesystem::path &file, bool replace) {
    try {
        if (!deviceTargetCurrent(expected.id, expected.runtime, expected.instance)) {
            error_ = "That function changed while choosing a preset file.";
            return false;
        }
        std::vector<mix::PresetBaseline> images;
        if (!captureNativePresets(expected.track, expected.id, images, false))
            return false;
        auto result = mix::writePreset(
            file, {mix::PresetScope::Function, {{std::move(images[0].image)}}}, replace);
        error_ = result.ok ? result.warning : result.error;
        return result.ok;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}
bool ProjectDocument::saveMixSetPreset(std::int64_t track, const std::filesystem::path &file,
                                       bool replace) {
    try {
        std::vector<mix::PresetBaseline> images;
        if (!captureNativePresets(track, {}, images, false))
            return false;
        mix::MixSetPreset set;
        for (auto &image : images)
            set.functions.push_back(std::move(image.image));
        const auto result =
            mix::writePreset(file, {mix::PresetScope::MixSet, std::move(set)}, replace);
        error_ = result.ok ? result.warning : result.error;
        return result.ok;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}
bool ProjectDocument::loadFunctionPreset(const DevicePanelData &expected,
                                         const std::filesystem::path &file) {
    try {
        if (!deviceTargetCurrent(expected.id, expected.runtime, expected.instance)) {
            error_ = "That function changed while choosing a preset file.";
            return false;
        }
        const auto document = mix::readPreset(file, error_);
        if (!document)
            return false;
        if (document->scope != mix::PresetScope::Function) {
            error_ = "Choose a single-function preset.";
            return false;
        }
        std::vector<mix::PresetBaseline> images;
        if (!captureNativePresets(expected.track, expected.id, images, true))
            return false;
        if (images[0].image.kind != document->set.functions[0].kind) {
            error_ = "That preset belongs to a different function.";
            return false;
        }
        const auto canonical = mix::preflightFunctionPreset(document->set.functions[0],
                                                            renderLoader_, session_.spec(), error_);
        if (!canonical)
            return false;
        return applyNativePreset(mix::prepareFunctionPreset(*store_, expected.id, *canonical,
                                                            &images[0].image, media::pathUtf8(file.stem())));
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}
bool ProjectDocument::loadMixSetPreset(std::int64_t track, const std::filesystem::path &file) {
    try {
        const auto document = mix::readPreset(file, error_);
        if (!document)
            return false;
        if (document->scope != mix::PresetScope::MixSet) {
            error_ = "Choose a channel Mix Set preset.";
            return false;
        }
        std::vector<mix::PresetBaseline> images;
        if (!captureNativePresets(track, {}, images, true))
            return false;
        mix::MixSetPreset canonical;
        for (const auto &function : document->set.functions) {
            auto prepared =
                mix::preflightFunctionPreset(function, renderLoader_, session_.spec(), error_);
            if (!prepared)
                return false;
            canonical.functions.push_back(std::move(*prepared));
        }
        return applyNativePreset(mix::prepareMixSetPreset(*store_, track, canonical, images, retainedDeviceId()));
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}
} // namespace adi::ui

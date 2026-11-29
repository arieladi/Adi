// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/sampler_layers.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/sampler_declarations.hpp"
#include "adi/store.hpp"
#include "juce/builtin_samples.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
namespace adi::sampler {
namespace {
constexpr const char* kZonesHint = "adi.sampler.zones.cbor.v1";
constexpr const char* kSampleHint = "adi.builtin.sample.cbor.v1";
void checkSlot(std::int32_t slot) {
    if (slot < 1 || slot > kLayerSlots) throw std::invalid_argument("a Sampler layer is slot 1 to 32");
}
const char* rangeName(RangeKind kind) {
    switch (kind) {
    case RangeKind::Key: return "key";
    case RangeKind::Velocity: return "velocity";
    case RangeKind::Select: return "select";
    }
    return "key";
}
Payload positions(std::int32_t low, std::int32_t high) { return Payload::array({low, high, low, high}); }
std::int32_t slotOf(const Payload& layer) { return layer.at("slot").get<std::int32_t>(); }
// Equal parts of 0..127 for `count` layers: part i is [128 i / count, 128 (i+1) / count - 1].
std::int32_t partStart(std::size_t i, std::size_t count) {
    return static_cast<std::int32_t>((128 * i) / count);
}
std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
std::optional<std::vector<std::uint8_t>> stateBytes(Store& store, std::int64_t device, const std::string& role) {
    SQLite::Statement row(store.db(), "SELECT state_hash FROM plugin_state WHERE device_id=? AND stream_role=?");
    row.bind(1, device);
    row.bind(2, role);
    if (!row.executeStep()) return std::nullopt;
    const auto blob = store.getStateBlob(row.getColumn(0).getString());
    if (!blob) throw std::runtime_error("a Sampler state row names content the project does not hold");
    std::vector<std::uint8_t> bytes(blob->size());
    if (!bytes.empty()) std::memcpy(bytes.data(), blob->data(), bytes.size());
    return bytes;
}
void requireSampler(Store& store, std::int64_t device) {
    SQLite::Statement selected(store.db(),
        "SELECT p.format,p.uid FROM devices d JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE d.id=?");
    selected.bind(1, device);
    if (!selected.executeStep() || selected.getColumn(0).getString() != "internal" ||
        selected.getColumn(1).getString() != device::samplerUid)
        throw std::runtime_error("this edit belongs to a Sampler");
}
// The start of every project edit: the checks and the journal's head.
PreparedSampleAssignment startEdit(Store& store, std::int64_t device) {
    if (audio::onAudioThread) throw std::runtime_error("a Sampler layer edit belongs off the audio thread");
    if (store.readOnly()) throw std::runtime_error("project is read-only");
    requireSampler(store, device);
    PreparedSampleAssignment result;
    result.deviceId = device;
    result.sourceFile = media::pathUtf8(store.path());
    result.options.expectHead.emplace(OpJournal(store).headSeq());
    return result;
}
void addState(PreparedSampleAssignment& prepared, const std::string& role, const Payload& value,
              const char* hint, std::string_view label) {
    auto bytes = Payload::to_cbor(value);
    const auto hash = media::blake3Bytes(std::as_bytes(std::span(bytes)));
    if (!hash) throw std::runtime_error("Sampler state hashing failed");
    prepared.blobs.push_back({hash.hex, std::move(bytes)});
    OpRequest request;
    request.opType = "device.loadState";
    request.label = std::string(label);
    request.targetKind = "device";
    request.targetId = prepared.deviceId;
    request.payload = {{"dev", prepared.deviceId}, {"role", role}, {"hash", hash.hex}, {"hint", hint}};
    prepared.requests.push_back(std::move(request));
}
std::string sampleRole(std::int32_t slot) { return "sample:" + std::to_string(slot); }
// A slot's sample state written as the project's new value of that slot. A
// slot that had no row first gets the empty sample (the opener of
// sample_slots.cpp), so Undo empties the running slot before the row goes.
void putSample(PreparedSampleAssignment& prepared, Store& store, std::int32_t slot, Payload sample,
               std::string_view label) {
    sample["slot"] = slot;
    if (!stateBytes(store, prepared.deviceId, sampleRole(slot)))
        addState(prepared, sampleRole(slot), device::emptyBuiltinSample(device::samplerUid, slot), kSampleHint, label);
    addState(prepared, sampleRole(slot), sample, kSampleHint, label);
}
template <class Edit> PreparedSampleAssignment guarded(Edit edit) {
    try {
        auto result = edit();
        result.ok = true;
        return result;
    } catch (const std::exception& error) {
        PreparedSampleAssignment refused;
        refused.error = error.what();
        return refused;
    }
}
} // namespace

Payload freshTable() { return {{"version", 1}, {"zones", Payload::array()}}; }

Payload layerOf(const Payload& table, std::int32_t slot) {
    checkSlot(slot);
    for (const auto& layer : table.at("zones"))
        if (slotOf(layer) == slot) return layer;
    return {{"slot", slot}};
}

Payload withLayer(Payload table, Payload layer) {
    const auto slot = slotOf(layer);
    checkSlot(slot);
    table = withoutLayer(std::move(table), slot);
    auto& zones = table.at("zones");
    auto at = zones.begin();
    while (at != zones.end() && slotOf(*at) < slot) ++at;
    zones.insert(at, std::move(layer));
    return table;
}

Payload withoutLayer(Payload table, std::int32_t slot) {
    checkSlot(slot);
    auto& zones = table.at("zones");
    for (auto it = zones.begin(); it != zones.end(); ++it) {
        if (slotOf(*it) == slot) {
            zones.erase(it);
            break;
        }
    }
    return table;
}

Positions rangeOf(const Payload& layer, RangeKind kind) {
    const char* name = rangeName(kind);
    if (!layer.contains(name)) return {0, 127, 0, 127};
    const auto& r = layer.at(name);
    return {r.at(0).get<std::int32_t>(), r.at(1).get<std::int32_t>(), r.at(2).get<std::int32_t>(),
            r.at(3).get<std::int32_t>()};
}

Payload distributeEvenly(const Payload& table, std::span<const std::int32_t> slots, RangeKind kind) {
    auto edited = table;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        auto layer = layerOf(edited, slots[i]);
        layer[rangeName(kind)] = positions(partStart(i, slots.size()), partStart(i + 1, slots.size()) - 1);
        edited = withLayer(std::move(edited), std::move(layer));
    }
    return edited;
}

Payload distributeAroundRoots(const Payload& table, std::span<const std::int32_t> slots) {
    // The roots in use, each with its layers.
    std::map<std::int32_t, std::vector<std::int32_t>> byRoot;
    for (auto slot : slots) byRoot[layerOf(table, slot).value("root", 60)].push_back(slot);
    auto edited = table;
    std::int32_t low = 0;
    for (auto it = byRoot.begin(); it != byRoot.end(); ++it) {
        const auto next = std::next(it);
        // Halfway to the next root; of an odd gap's two middle keys, the lower to this layer.
        const std::int32_t high = next == byRoot.end() ? 127 : (it->first + next->first) / 2;
        for (auto slot : it->second) {
            auto layer = layerOf(edited, slot);
            layer["key"] = positions(low, high);
            edited = withLayer(std::move(edited), std::move(layer));
        }
        low = high + 1;
    }
    return edited;
}

std::vector<std::int32_t> matchingRange(const Payload& table, std::int32_t slot, RangeKind kind,
                                        std::span<const std::int32_t> candidates) {
    const auto wanted = rangeOf(layerOf(table, slot), kind);
    std::vector<std::int32_t> matching;
    for (auto candidate : candidates)
        if (rangeOf(layerOf(table, candidate), kind) == wanted) matching.push_back(candidate);
    return matching;
}

Payload renamed(const Payload& table, std::int32_t slot, std::string_view name) {
    auto layer = layerOf(table, slot);
    if (name.empty()) layer.erase("name");
    else layer["name"] = std::string(name);
    return withLayer(table, std::move(layer));
}

std::array<double, 2> samplePeaks(const Payload& sample, double start, double end) {
    std::array<double, 2> peak{0, 0};
    if (!filled(sample) || !sample.contains("source_f32le")) return peak;
    const auto& bytes = sample.at("source_f32le").get_binary();
    const auto channels = static_cast<std::size_t>(std::max<std::int64_t>(1, sample.value("channels", 1)));
    const std::size_t frames = bytes.size() / (4 * channels);
    const auto first = static_cast<std::size_t>(std::clamp(start, 0., 1.) * static_cast<double>(frames));
    const auto last = static_cast<std::size_t>(std::clamp(end, 0., 1.) * static_cast<double>(frames));
    for (std::size_t f = first; f < last && f < frames; ++f) {
        for (std::size_t c = 0; c < channels && c < 2; ++c) {
            const std::size_t at = 4 * (f * channels + c);
            std::uint32_t bits = 0;
            for (unsigned b = 0; b < 4; ++b) bits |= static_cast<std::uint32_t>(bytes[at + b]) << (8 * b);
            float value = 0;
            std::memcpy(&value, &bits, sizeof value);
            if (std::isfinite(value)) peak[c] = std::max(peak[c], std::abs(static_cast<double>(value)));
        }
    }
    if (channels == 1) peak[1] = peak[0];
    return peak;
}

Payload normalizedGain(const Payload& table, std::int32_t slot, std::array<double, 2> peaks) {
    const double peak = std::max(peaks[0], peaks[1]);
    if (!(peak > 0)) return table;
    auto layer = layerOf(table, slot);
    layer["gain"] = std::clamp(-20 * std::log10(peak), -90., 24.);
    return withLayer(table, std::move(layer));
}

Payload normalizedPan(const Payload& table, std::int32_t slot, std::array<double, 2> peaks) {
    // Left heard as L sqrt(1 - pan), right as R sqrt(1 + pan): equal when
    // pan = (L^2 - R^2) / (L^2 + R^2).
    const double l = peaks[0] * peaks[0], r = peaks[1] * peaks[1];
    if (!(l + r > 0)) return table;
    auto layer = layerOf(table, slot);
    layer["pan"] = std::clamp((l - r) / (l + r), -1., 1.);
    return withLayer(table, std::move(layer));
}

Payload readZones(Store& store, std::int64_t device) {
    const auto bytes = stateBytes(store, device, std::string(device::samplerZonesRole));
    if (!bytes) return freshTable();
    auto table = Payload::from_cbor(*bytes);
    if (!table.is_object() || !table.contains("zones") || !table.at("zones").is_array())
        throw std::runtime_error("the Sampler's zone table is not one");
    return table;
}

Payload readSample(Store& store, std::int64_t device, std::int32_t slot) {
    checkSlot(slot);
    const auto bytes = stateBytes(store, device, sampleRole(slot));
    if (!bytes) return device::emptyBuiltinSample(device::samplerUid, slot);
    return Payload::from_cbor(*bytes);
}

bool filled(const Payload& sample) { return sample.is_object() && !sample.value("empty", true); }

std::string layerName(Store& store, const Payload& table, const Payload& sample, std::int32_t slot) {
    const auto layer = layerOf(table, slot);
    if (layer.contains("name") && layer.at("name").is_string()) return layer.at("name").get<std::string>();
    if (!filled(sample) || !sample.contains("mediaHash")) return {};
    SQLite::Statement named(store.db(), "SELECT orig_name FROM media_files WHERE hash_blake3=? ORDER BY id LIMIT 1");
    named.bind(1, sample.at("mediaHash").get<std::string>());
    return named.executeStep() ? named.getColumn(0).getString() : std::string{};
}

PreparedSampleAssignment prepareZones(Store& store, std::int64_t device, const Payload& table, std::string_view label) {
    return guarded([&] {
        auto result = startEdit(store, device);
        addState(result, std::string(device::samplerZonesRole), table, kZonesHint, label);
        return result;
    });
}

PreparedSampleAssignment prepareDeleteLayers(Store& store, std::int64_t device, std::span<const std::int32_t> slots) {
    return guarded([&] {
        constexpr std::string_view label = "Delete Sampler Layers";
        auto result = startEdit(store, device);
        auto table = readZones(store, device);
        for (auto slot : slots) {
            if (filled(readSample(store, device, slot)))
                addState(result, sampleRole(slot), device::emptyBuiltinSample(device::samplerUid, slot), kSampleHint, label);
            table = withoutLayer(std::move(table), slot);
        }
        addState(result, std::string(device::samplerZonesRole), table, kZonesHint, label);
        return result;
    });
}

PreparedSampleAssignment prepareDuplicateLayers(Store& store, std::int64_t device, std::span<const std::int32_t> slots) {
    return guarded([&] {
        constexpr std::string_view label = "Duplicate Sampler Layers";
        auto result = startEdit(store, device);
        auto table = readZones(store, device);
        std::array<bool, kLayerSlots> taken{};
        for (std::int32_t slot = 1; slot <= kLayerSlots; ++slot)
            taken[static_cast<std::size_t>(slot - 1)] = filled(readSample(store, device, slot));
        for (auto slot : slots) {
            const auto sample = readSample(store, device, slot);
            if (!filled(sample)) continue;
            const auto vacant = std::find(taken.begin(), taken.end(), false);
            if (vacant == taken.end()) throw std::runtime_error("all 32 Sampler slots are filled");
            *vacant = true;
            const auto target = static_cast<std::int32_t>(vacant - taken.begin()) + 1;
            putSample(result, store, target, sample, label);
            auto layer = layerOf(table, slot);
            layer["slot"] = target;
            table = withLayer(std::move(table), std::move(layer));
        }
        addState(result, std::string(device::samplerZonesRole), table, kZonesHint, label);
        return result;
    });
}

PreparedSampleAssignment prepareSortLayers(Store& store, std::int64_t device, SortBy by, bool descending) {
    return guarded([&] {
        constexpr std::string_view label = "Sort Sampler Layers";
        auto result = startEdit(store, device);
        const auto table = readZones(store, device);
        struct Entry {
            std::int32_t slot;
            Payload sample, layer;
            std::string name;
            Positions range;
        };
        std::vector<Entry> layers;
        for (std::int32_t slot = 1; slot <= kLayerSlots; ++slot) {
            auto sample = readSample(store, device, slot);
            if (!filled(sample)) continue;
            Entry entry{slot, sample, layerOf(table, slot), {}, {}};
            if (by == SortBy::Name) entry.name = lower(layerName(store, table, sample, slot));
            else entry.range = rangeOf(entry.layer, by == SortBy::Key ? RangeKind::Key
                                                  : by == SortBy::Velocity ? RangeKind::Velocity : RangeKind::Select);
            layers.push_back(std::move(entry));
        }
        std::vector<std::size_t> order(layers.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t i, std::size_t j) {
            const Entry& a = layers[i];
            const Entry& b = layers[j];
            if (by == SortBy::Name) return descending ? b.name < a.name : a.name < b.name;
            const std::array<std::int32_t, 2> x{a.range[0], a.range[1]}, y{b.range[0], b.range[1]};
            return descending ? y < x : x < y;
        });
        auto edited = table;
        for (const auto& entry : layers) edited = withoutLayer(std::move(edited), entry.slot);
        for (std::size_t i = 0; i < layers.size(); ++i) {
            const auto target = layers[i].slot;
            const Entry& moved = layers[order[i]];
            auto layer = moved.layer;
            layer["slot"] = target;
            if (layer.size() > 1) edited = withLayer(std::move(edited), std::move(layer));
            if (moved.slot != target) putSample(result, store, target, moved.sample, label);
        }
        addState(result, std::string(device::samplerZonesRole), edited, kZonesHint, label);
        return result;
    });
}

PreparedSampleAssignment prepareNormalize(Store& store, std::int64_t device, std::span<const std::int32_t> slots, bool pan) {
    return guarded([&] {
        auto result = startEdit(store, device);
        auto table = readZones(store, device);
        for (auto slot : slots) {
            const auto layer = layerOf(table, slot);
            const auto peaks = samplePeaks(readSample(store, device, slot), layer.value("start", 0.), layer.value("end", 1.));
            table = pan ? normalizedPan(table, slot, peaks) : normalizedGain(table, slot, peaks);
        }
        addState(result, std::string(device::samplerZonesRole), table, kZonesHint,
                 pan ? "Normalize Sampler Pan" : "Normalize Sampler Volume");
        return result;
    });
}
} // namespace adi::sampler

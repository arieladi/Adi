// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/render.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/engine/graph.hpp"
#include "adi/media/blake3.hpp"
#include "juce/builtin_samples.hpp"
#include "juce/builtin_values.hpp"
#include "juce/device_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <system_error>

namespace adi::foundry {
namespace {

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw RenderCancelled();
}

} // namespace

void detail::verifyBundledSample(const std::filesystem::path& path) {
    // The pinned file is short. Refuse other sizes and non-regular inputs
    // before opening any caller-supplied path for hashing.
    constexpr std::uintmax_t bundledSize = 33644;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) ||
        std::filesystem::file_size(path, error) != bundledSize || error)
        throw std::invalid_argument("Foundry needs the original bundled Snare Dry sample");
    const auto hash = media::blake3File(path);
    if (!hash || hash.hex != kBundledSampleBlake3)
        throw std::invalid_argument("Foundry needs the original bundled Snare Dry sample");
}

void detail::validateRenderSpec(const RenderSpec& spec) {
    const auto& note = spec.note;
    if (spec.sampleRate < 8000 || spec.sampleRate > 768000 || spec.channels != 2 ||
        spec.blockFrames != 64 || spec.frames != spec.sampleRate ||
        note.key > 127 || !std::isfinite(note.velocity) || note.velocity <= 0 || note.velocity > 1 ||
        note.startFrame >= note.endFrame || note.endFrame >= spec.frames)
        throw std::invalid_argument("invalid Foundry render configuration");
}

RenderSpec renderSpecForRate(std::uint32_t sampleRate) {
    RenderSpec spec;
    spec.sampleRate = sampleRate;
    spec.frames = sampleRate; // v1 captures one second, without rounding.
    spec.note.endFrame = sampleRate / 2;
    detail::validateRenderSpec(spec);
    return spec;
}

Pcm renderOneShot(const Candidate& candidate, const RenderSpec& spec,
                  const std::filesystem::path& bundledSample, std::stop_token stop) {
    checkStop(stop);
    detail::validateCandidate(candidate);
    detail::validateRenderSpec(spec);
    detail::verifyBundledSample(bundledSample);
    auto instance = detail::makeOneShot();
    const auto sample = device::captureBuiltinSample(kInstrumentUid, 1, bundledSample, bundledSample, spec.sampleRate);
    if (device::inspectBuiltinSample(sample).mediaHash != kBundledSampleBlake3 ||
        !instance->loadState("sample:1", Payload::to_cbor(sample)))
        throw std::runtime_error("could not load Foundry's bundled OneShot sample");
    const auto& declared = detail::oneShotDeclarations().params;
    for (std::size_t i = 0; i < candidate.settings.size(); ++i) {
        const auto& setting = candidate.settings[i];
        const auto position = device::builtin_values::normalized(declared[i], setting.value);
        if (!instance->setParam(setting.id, device::ParamValue::withReal(position, setting.value)))
            throw std::runtime_error("OneShot refused Foundry parameter " + setting.id);
    }
    checkStop(stop);

    // The same Graph and DeviceNode that run ADI's offline Session, with one
    // instrument node and a finite event schedule. Fresh preparation gives
    // each candidate its own DSP history, voices and event state.
    device::DeviceNode node(*instance);
    node.setAlwaysProcess(true);
    engine::Graph graph;
    graph.setChannels(spec.channels);
    graph.setMaxPolyphony(1);
    const auto instrument = graph.addNode(node);
    graph.setOutput(instrument);
    graph.prepare(spec.sampleRate, static_cast<std::int32_t>(spec.blockFrames));
    if (!graph.error().empty()) throw std::runtime_error("could not prepare the Foundry graph: " + graph.error());

    std::array<float, 64> left{}, right{};
    const std::array<float*, 2> outputs{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs.data();
    io.numOut = spec.channels;
    io.exporting = true;
    Pcm pcm{spec.sampleRate, spec.channels, {}};
    pcm.interleaved.reserve(static_cast<std::size_t>(spec.frames) * spec.channels);
    for (std::uint32_t start = 0; start < spec.frames; start += spec.blockFrames) {
        checkStop(stop);
        const auto frames = std::min(spec.blockFrames, spec.frames - start);
        io.frames = static_cast<std::int32_t>(frames);
        io.streamTimeSamples = start;
        const auto sendNote = [&](std::uint32_t at, engine::EventType type, double value) {
            if (at >= start && at - start < frames &&
                !graph.pushInputEvent(instrument, {static_cast<std::int32_t>(at - start),
                                                  type, 0, spec.note.key, 1, 0, value}))
                throw std::runtime_error("Foundry could not schedule its MIDI note");
        };
        sendNote(spec.note.startFrame, engine::EventType::NoteOn, spec.note.velocity);
        sendNote(spec.note.endFrame, engine::EventType::NoteOff, 0);
        {
            const audio::CallbackScope callback;
            graph.process(io);
        }
        for (std::size_t i = 0; i < frames; ++i) {
            if (!std::isfinite(left[i]) || !std::isfinite(right[i]))
                throw std::runtime_error("Foundry produced non-finite audio");
            pcm.interleaved.push_back(left[i]);
            pcm.interleaved.push_back(right[i]);
        }
    }
    checkStop(stop);
    return pcm;
}

} // namespace adi::foundry

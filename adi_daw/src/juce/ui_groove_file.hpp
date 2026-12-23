// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/groove.hpp"
#include <juce_core/juce_core.h>
#include <algorithm>
#include "ui_decimal.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace adi::ui {
// SC-240. Import the pattern and its own controls. Global Amount belongs to the song.
inline groove::Pattern readGrooveFile(const std::filesystem::path &path) {
    const auto invalid = [] { return std::runtime_error("This groove file is incomplete or unsupported."); };
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = input.tellg();
    if (size < 18 || size > 4 * 1024 * 1024) throw invalid();
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!input.seekg(0).read(bytes.data(), static_cast<std::streamsize>(size))) throw invalid();
    // Bound the allocation from the gzip trailer. Ask for one more byte so the
    // inflater must reach its checksum and a false short length cannot succeed.
    const auto length = juce::ByteOrder::littleEndianInt(bytes.data() + bytes.size() - 4);
    if (length == 0 || length > 8 * 1024 * 1024) throw invalid();
    juce::MemoryInputStream packed(bytes.data(), bytes.size(), false);
    juce::GZIPDecompressorInputStream gzip(&packed, false, juce::GZIPDecompressorInputStream::gzipFormat);
    std::string text(static_cast<std::size_t>(length) + 1, '\0');
    if (gzip.read(text.data(), static_cast<int>(text.size())) != static_cast<int>(length) ||
        !gzip.isExhausted() || text.find('\0') != length || text.find("<!DOCTYPE") != std::string::npos ||
        !juce::CharPointer_UTF8::isValidString(text.data(), static_cast<int>(length)))
        throw invalid();
    const auto xml = juce::XmlDocument::parse(juce::String::fromUTF8(text.data(), static_cast<int>(length)));
    if (!xml || !xml->hasTagName("Ableton")) throw invalid();
    const auto child = [&](const juce::XmlElement &element, const char *tag) -> const juce::XmlElement & {
        const auto *value = element.getChildByName(tag);
        if (!value) throw invalid();
        return *value;
    };
    const auto number = [&](const juce::XmlElement &element, const char *attribute) {
        const auto value = decimal::parse(element.getStringAttribute(attribute).toStdString());
        if (!value) throw invalid();
        return *value;
    };
    const auto field = [&](const juce::XmlElement &element, const char *tag) {
        return number(child(element, tag), "Value");
    };
    const auto tick = [&](double beats) -> groove::Tick {
        const double ticks = beats * static_cast<double>(textproj::kPPQ);
        if (std::abs(ticks) > 0x1p52) throw invalid();
        return std::llround(ticks);
    };
    const auto midi = [&](double value) {
        if (value < 0 || value > 127) throw invalid();
        return static_cast<std::uint8_t>(std::lround(value));
    };
    const auto &source = child(*xml, "Groove");
    const double grid = field(source, "Grid");
    if (grid < 0 || grid >= static_cast<double>(groove::divisions.size()) || grid != std::floor(grid)) throw invalid();
    groove::Pattern pattern;
    pattern.name = child(source, "Name").getStringAttribute("Value").toStdString();
    pattern.base = groove::divisions[static_cast<std::size_t>(grid)].ticks;
    pattern.quantize = field(source, "QuantizationAmount");
    pattern.timing = field(source, "TimingAmount");
    pattern.random = field(source, "RandomAmount");
    pattern.velocity = field(source, "VelocityAmount");
    const auto &clip = child(child(child(source, "Clip"), "Value"), "MidiClip");
    const auto &loop = child(clip, "Loop");
    const auto start = tick(field(loop, "LoopStart"));
    pattern.length = tick(field(loop, "LoopEnd")) - start;
    const auto &tracks = child(child(clip, "Notes"), "KeyTracks");
    for (const auto *track : tracks.getChildWithTagNameIterator("KeyTrack")) {
        const auto pitch = field(*track, "MidiKey");
        if (pitch != std::floor(pitch)) throw invalid();
        const auto key = midi(pitch);
        for (const auto *event : child(*track, "Notes").getChildWithTagNameIterator("MidiNoteEvent")) {
            const auto time = tick(number(*event, "Time")) - start;
            if (time < 0 || time >= pattern.length) continue;
            const auto duration = tick(number(*event, "Duration"));
            const auto on = midi(number(*event, "Velocity"));
            const auto off = midi(event->hasAttribute("OffVelocity") ? number(*event, "OffVelocity") : 64.);
            pattern.notes.push_back({time, duration, pattern.notes.size() + 1, key, on, off, 0, 0, 10000, 0, 0});
        }
    }
    std::stable_sort(pattern.notes.begin(), pattern.notes.end(), [](const auto &a, const auto &b) {
        return a.start_ticks < b.start_ticks;
    });
    return pattern; // groove::edit validates the resulting notes, length and amounts as a unit.
}
} // namespace adi::ui

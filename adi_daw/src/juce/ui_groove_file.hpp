// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/groove.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include <juce_core/juce_core.h>
#include <algorithm>
#include "ui_decimal.hpp"
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <vector>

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
// SC-240 (LIVE-READINGS-20-December-2026): save a groove pattern as gzipped Live .agr XML without
// Global Amount, choosing a free numbered filename so an existing file is never overwritten.
inline std::filesystem::path saveGrooveFile(const std::filesystem::path &folder, const groove::Pattern &pattern) {
    groove::validate(pattern);
    const auto div = std::ranges::find(groove::divisions, pattern.base, &groove::Division::ticks);
    if (div == groove::divisions.end())
        throw std::runtime_error("This groove uses a grid division that cannot be saved.");
    const auto gridIndex = static_cast<int>(div - groove::divisions.begin());
    const auto beats = [](groove::Tick ticks) {
        return decimal::format(static_cast<double>(ticks) / static_cast<double>(textproj::kPPQ));
    };
    const auto addValue = [](juce::XmlElement &parent, const char *tag, const juce::String &value) {
        auto *child = parent.createNewChildElement(tag);
        child->setAttribute("Value", value);
    };
    juce::XmlElement ableton("Ableton");
    auto *grooveXml = ableton.createNewChildElement("Groove");
    addValue(*grooveXml, "Name", juce::String::fromUTF8(pattern.name.c_str()));
    addValue(*grooveXml, "Annotation", "");
    addValue(*grooveXml, "Grid", juce::String(gridIndex));
    addValue(*grooveXml, "QuantizationAmount", juce::String(decimal::format(pattern.quantize)));
    addValue(*grooveXml, "TimingAmount", juce::String(decimal::format(pattern.timing)));
    addValue(*grooveXml, "RandomAmount", juce::String(decimal::format(pattern.random)));
    addValue(*grooveXml, "VelocityAmount", juce::String(decimal::format(pattern.velocity)));
    auto *clipVal = grooveXml->createNewChildElement("Clip")->createNewChildElement("Value");
    auto *midiClip = clipVal->createNewChildElement("MidiClip");
    auto *loop = midiClip->createNewChildElement("Loop");
    addValue(*loop, "LoopStart", "0");
    addValue(*loop, "LoopEnd", juce::String(beats(pattern.length)));
    auto *keyTracks = midiClip->createNewChildElement("Notes")->createNewChildElement("KeyTracks");
    std::map<std::uint8_t, std::vector<const NoteRecord *>> byKey;
    for (const auto &note : pattern.notes)
        byKey[note.key].push_back(&note);
    for (auto &[key, notes] : byKey) {
        std::stable_sort(notes.begin(), notes.end(), [](const NoteRecord *a, const NoteRecord *b) {
            return a->start_ticks < b->start_ticks;
        });
        auto *track = keyTracks->createNewChildElement("KeyTrack");
        addValue(*track, "MidiKey", juce::String(static_cast<int>(key)));
        auto *notesXml = track->createNewChildElement("Notes");
        for (const auto *note : notes) {
            auto *ev = notesXml->createNewChildElement("MidiNoteEvent");
            ev->setAttribute("Time", juce::String(beats(note->start_ticks)));
            ev->setAttribute("Duration", juce::String(beats(note->dur_ticks)));
            ev->setAttribute("Velocity", juce::String(static_cast<int>(note->vel_on)));
            ev->setAttribute("OffVelocity", juce::String(static_cast<int>(note->vel_off)));
        }
    }
    const auto text = ableton.toString(juce::XmlElement::TextFormat().withoutHeader());
    juce::MemoryOutputStream compressed;
    {
        juce::GZIPCompressorOutputStream gzip(compressed, 6, juce::GZIPCompressorOutputStream::windowBitsGZIP);
        if (!gzip.write(text.toRawUTF8(), text.getNumBytesAsUTF8()))
            throw std::runtime_error("Could not compress groove file.");
    }
    static std::atomic<std::uint64_t> serial{0};
    const auto stage = folder / media::pathFromUtf8(
        ".adi-groove-" + std::to_string(juce::Time::currentTimeMillis()) + "-" + std::to_string(++serial) + ".tmp");
    {
        std::ofstream out(stage, std::ios::binary | std::ios::trunc);
        if (!out.write(static_cast<const char *>(compressed.getData()),
                       static_cast<std::streamsize>(compressed.getDataSize())) || !out.flush()) {
            std::error_code ignore;
            std::filesystem::remove(stage, ignore);
            throw std::runtime_error("Could not write groove file.");
        }
    }
    auto stem = juce::File::createLegalFileName(juce::String::fromUTF8(pattern.name.c_str())).trim();
    if (stem.endsWithIgnoreCase(".agr"))
        stem = stem.dropLastCharacters(4).trim();
    while (stem.endsWithChar('.') || stem.endsWithChar(' '))
        stem = stem.dropLastCharacters(1);
    if (stem.isEmpty() || stem == "." || stem == "..")
        stem = "Groove";
    const auto stemUtf8 = stem.toStdString();
    for (int index = 1; index <= 9999; ++index) {
        const auto name = index == 1 ? stemUtf8 + ".agr" : stemUtf8 + " " + std::to_string(index) + ".agr";
        const auto target = folder / media::pathFromUtf8(name);
        const auto published = media::publishFile(stage, target);
        if (published.status == media::PublishStatus::published)
            return target;
        if (published.status != media::PublishStatus::exists) {
            std::error_code ignore;
            std::filesystem::remove(stage, ignore);
            throw std::runtime_error(published.error.empty() ? "Could not save groove file." : published.error);
        }
    }
    std::error_code ignore;
    std::filesystem::remove(stage, ignore);
    throw std::runtime_error("Too many groove files share that name in this folder.");
}
} // namespace adi::ui

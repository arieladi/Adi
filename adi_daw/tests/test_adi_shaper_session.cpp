// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/dsp/adi_shaper.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/param_ops.hpp"
#include "adi/ops.hpp"
#include "adi/blob.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "juce/builtin_host.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace adi;
using namespace adi::engine;

constexpr int sampleRate = 48000;
constexpr int sourceLatency = 379;
constexpr int markerFrame = 65536;
constexpr std::array levels{0.5f, -0.25f};

// A stereo step with a one-frame gap. Both emerge 379 frames late. The gap
// falls in the open part of the gate so the physical delay is audible.
class DelayedSignal final : public Node {
public:
    std::int32_t latencySamples() const noexcept override { return sourceLatency; }

    void process(const NodeIo& io) noexcept override {
        const int silent = std::clamp(sourceLatency - rendered_, 0, io.frames);
        const int gap = sourceLatency + markerFrame - rendered_;
        for (std::size_t c = 0; c < levels.size(); ++c) {
            float* output = io.out[c] + io.blockOffset;
            std::fill_n(output, silent, 0.0f);
            std::fill_n(output + silent, io.frames - silent, levels[c]);
            if (gap >= 0 && gap < io.frames) output[gap] = 0.0f;
        }
        rendered_ += io.frames;
    }

private:
    int rendered_ = 0;
};

void render(const Store& store, int blockSize, bool compensate) {
    DelayedSignal source;
    Session session;
    session.graph().setFadeFrames(0);
    session.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&source} : std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.sampleRate = sampleRate;
    spec.maxFrames = blockSize;
    spec.delayCompensation = compensate;
    if (!session.load(store, device::withBuiltinDevices(), spec))
        throw std::runtime_error(session.error());
    auto* shaper = session.instanceFor(1);
    if (!shaper || !shaper->loaded() || session.graph().currentGraph()->latencySamples() != sourceLatency)
        throw std::runtime_error("expected the stock ADI-Shaper after the delayed source");

    using S = dsp::AdiShaper;
    for (auto point : {S::Point1, S::Point2, S::Point3, S::Point4}) {
        const int id = 1 + S::bandParam(S::Stage::Volume, S::Band::Mid, point);
        if (!shaper->setParam(std::to_string(id), device::ParamValue::fromNormalized(0)))
            throw std::runtime_error("could not program the first two quarters of the gate");
    }

    // The first quarter is 16,384 frames; each following quarter is 32,768.
    // Work in samples independently of the Session's tempo/transport code.
    // A segment starting between ticks can round the first sample exactly on
    // an edge to the preceding plateau when converting seconds back to beats.
    constexpr int start = 4096;
    const int offset = compensate ? sourceLatency : 0;
    const int opens = 16384 + 32768 + offset;
    const int closes = 16384 + 3 * 32768 + offset;
    const int end = closes + 1500;
    session.transport().locate(start);
    session.transport().play();
    std::array<std::vector<float>, 2> buffers;
    for (auto& buffer : buffers) buffer.resize(static_cast<std::size_t>(blockSize));
    float* planes[]{buffers[0].data(), buffers[1].data()};
    AudioIo io;
    io.out = planes;
    io.numOut = 2;
    for (int at = start; at < end; at += io.frames) {
        io.frames = std::min(blockSize, end - at);
        session.process(io);
        for (int i = 0; i < io.frames; ++i) {
            const int sample = at + i;
            const bool open = sample >= opens && sample < closes && sample != start + markerFrame + sourceLatency;
            for (std::size_t c = 0; c < levels.size(); ++c) {
                const float expected = open ? levels[c] : 0.0f;
                const auto actual = planes[c][i];
                const bool edge = sample == opens || sample == closes;
                const bool onPrecedingPlateau = edge && std::abs(actual - (levels[c] - expected)) <= 1.0e-6f;
                if (!(std::abs(actual - expected) <= 1.0e-6f || onPrecedingPlateau)) {
                    std::printf("block %d, PDC %d, sample %d, channel %zu: got %.8f, want %.8f\n",
                                blockSize, static_cast<int>(compensate), sample, c, actual, expected);
                    throw std::runtime_error("Volume gate did not follow its receiving beat");
                }
            }
        }
    }
}
using StereoCapture = std::array<std::array<float, 8192>, 2>;

StereoCapture renderProjectState(Store& store, int blockSize, bool record, bool reverseOrder) {
    DelayedSignal input;
    Session session;
    session.graph().setFadeFrames(0);
    session.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&input} : std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.sampleRate = sampleRate;
    spec.maxFrames = blockSize;
    if (!session.load(store, device::withBuiltinDevices(), spec))
        throw std::runtime_error(session.error());
    auto* instance = session.instanceFor(1);
    if (!instance || !instance->loaded() || session.stats().statesLoaded != (record ? 0 : 1))
        throw std::runtime_error("shaper project state did not reach the registered device");

    // Persist independent values for Time height, Noise level and pitch, and room send and return.
    // These are the stable project IDs on either side of the space reserved for Pitch.
    struct Setting { int id; double value; };
    constexpr std::array settings{
        Setting{2, 0.}, Setting{416, 1.}, Setting{442, .625}, Setting{443, .875},
        Setting{536, 1.}, Setting{570, .5}, Setting{577, .25}, Setting{585, .375}, Setting{594, 1.},
        Setting{626, 1.}, Setting{660, .75}, Setting{666, .5}, Setting{674, .875},
        Setting{723, 1.}, Setting{725, 0.}, Setting{726, 64. / 127.}};
    if (record) {
        ParamOps edits;
        if (edits.attachSession(session) != 1) throw std::runtime_error("cannot attach shaper project capture");
        for (const auto& setting : settings)
            if (!instance->setParam(std::to_string(setting.id), device::ParamValue::fromNormalized(setting.value)))
                throw std::runtime_error("cannot set shaper project parameter " + std::to_string(setting.id));
        std::vector<OpRequest> requests;
        if (edits.snapshot(1, 1000, requests) == 0) throw std::runtime_error("empty shaper project snapshot");
        const auto result = OpJournal(store).commit(requests);
        if (!result.ok) throw std::runtime_error(result.error);
    }
    for (const auto& setting : settings)
        if (std::abs(instance->getParam(std::to_string(setting.id)).normalized - setting.value) > 1.e-6)
            throw std::runtime_error("shaper parameter changed on project recall " + std::to_string(setting.id));
    if (reverseOrder) {
        if (!instance->setParam("723", device::ParamValue::fromNormalized(0.)) ||
            !instance->setParam("725", device::ParamValue::fromNormalized(1.)))
            throw std::runtime_error("cannot reverse Time and Noise in the recalled shaper");
    }
    StereoCapture out{};
    session.transport().play();
    for (int frame = 0; frame < static_cast<int>(out[0].size()); frame += blockSize) {
        float* channels[]{out[0].data() + frame, out[1].data() + frame};
        AudioIo io;
        io.frames = blockSize;
        io.numOut = 2;
        io.out = channels;
        session.process(io);
    }
    return out;
}

void reopenedStages(std::unique_ptr<Store>& store, const std::filesystem::path& file) {
    const auto before = renderProjectState(*store, 256, true, false);
    if (!store->close()) throw std::runtime_error("could not close the staged shaper project");
    store.reset();
    StoreError error{};
    auto reopened = Store::open(file, error);
    if (!reopened) throw std::runtime_error(toString(error));
    if (renderProjectState(*reopened, 256, false, false) != before)
        throw std::runtime_error("reopened Time, Noise and room differ from the saved render");
    const auto large = renderProjectState(*reopened, 2048, false, false);
    const auto reversed = renderProjectState(*reopened, 2048, false, true);
    double orderEnergy = 0.;
    for (std::size_t ch = 0; ch < before.size(); ++ch) {
        for (std::size_t frame = 0; frame < before[ch].size(); ++frame) {
            if (!(std::abs(before[ch][frame] - large[ch][frame]) < 1.e-5))
                throw std::runtime_error("reopened shaper changed with callback size");
            const double delta = static_cast<double>(large[ch][frame]) - reversed[ch][frame];
            orderEnergy += delta * delta;
        }
    }
    if (!(orderEnergy > 1.e-5 * before[0].size()))
        throw std::runtime_error("restoring the reverse stage order made no audible difference");
}

// A carrier with a reproducible stereo spectrum keeps the filter/drive order
// audible and lets the gate test identify the exact first sample of each note.
class Carrier final : public Node {
  public:
    void process(const NodeIo& io) noexcept override {
        for (int i = 0; i < io.frames; ++i, ++frame_) {
            io.out[0][io.blockOffset + i] = level(frame_);
            io.out[1][io.blockOffset + i] = -.5f * level(frame_);
        }
    }
    static float level(int frame) noexcept { return frame % 19 < 10 ? .5f : .25f; }
  private:
    int frame_ = 0;
};

using Settings = std::vector<std::pair<int, double>>;

void saveSettings(Store& store, const Settings& settings) {
    Session writer;
    if (!writer.load(store, device::withBuiltinDevices(), {})) throw std::runtime_error(writer.error());
    ParamOps capture;
    if (capture.attachSession(writer) != 1) throw std::runtime_error("cannot attach the registered shaper");
    auto* instance = writer.instanceFor(1);
    for (const auto& [id, value] : settings)
        if (!instance->setParam(std::to_string(id), device::ParamValue::fromNormalized(value)))
            throw std::runtime_error("cannot program shaper parameter " + std::to_string(id));
    std::vector<OpRequest> requests;
    if (!capture.snapshot(1, 1000, requests)) throw std::runtime_error("expected a changed shaper state");
    const auto saved = OpJournal(store).commit(requests);
    if (!saved.ok) throw std::runtime_error(saved.error);
}

std::array<std::vector<float>, 2> captureProject(Store& store, int frames, int blockSize) {
    Carrier carrier;
    Session reader;
    reader.graph().setFadeFrames(0);
    reader.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&carrier} : std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.sampleRate = sampleRate;
    spec.maxFrames = blockSize;
    if (!reader.load(store, device::withBuiltinDevices(), spec)) throw std::runtime_error(reader.error());
    reader.transport().play();
    std::array<std::vector<float>, 2> result;
    for (auto& lane : result) lane.resize(static_cast<std::size_t>(frames));
    for (int start = 0; start < frames;) {
        float* output[]{result[0].data() + start, result[1].data() + start};
        AudioIo io;
        io.out = output;
        io.numOut = 2;
        io.frames = std::min(blockSize, frames - start);
        io.streamTimeSamples = start;
        reader.process(io);
        start += io.frames;
    }
    return result;
}

void clipGateAndOrder(const std::filesystem::path& file) {
    StoreError error{};
    auto store = Store::createEmpty(file, error);
    if (!store) throw std::runtime_error(toString(error));
    auto& db = store->db();
    db.exec("UPDATE project SET sample_rate=48000;"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Signal',0),(9,'master','Main',1);"
            "INSERT INTO mixer_strip(track_id) VALUES(1),(9);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'internal','org.adidaw.builtin.adi-shaper','ADI-Shaper','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'ADI-Shaper');"
            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0)");
    constexpr std::array starts{137, 3137, 6137};
    for (int clip = 0; clip < 3; ++clip) {
        SQLite::Statement insert(db, "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) "
                                     "VALUES(?,1,'midi',0,?,?)");
        insert.bind(1, clip + 1);
        insert.bind(2, static_cast<std::int64_t>(clip) * textproj::kPPQ / 8);
        insert.bind(3, textproj::kPPQ / 8);
        insert.exec();
        NoteRecord note{};
        note.note_id = static_cast<std::uint64_t>(clip + 1);
        note.start_ticks = std::llround(137. * textproj::kPPQ / 24000.);
        note.dur_ticks = textproj::kPPQ / 64;
        note.key = static_cast<std::uint8_t>(60 + clip);
        note.vel_on = 100;
        note.probability = 10000;
        const std::array notes{note};
        if (!store->putEventStream(clip + 1, "notes", writeStream<NoteRecord>(FourCC::Notes, notes)))
            throw std::runtime_error("could not save a clip's notes");
    }

    // A linear rise and fall over one eighth. At 48 kHz the complete cycle
    // takes exactly 16,000 frames at 90 BPM and 11,250 at 128 BPM.
    Settings pump{{20, 1. / 3.}, {22, 1.}};
    for (int vertex = 0; vertex < 8; ++vertex)
        pump.emplace_back(23 + vertex, 1. - std::abs(1. - vertex / 4.));
    saveSettings(*store, pump);
    for (const int tempo : {90, 128}) {
        db.exec("UPDATE tempo_map SET bpm=" + std::to_string(tempo));
        const int period = sampleRate * 30 / tempo;
        for (const int blockSize : {256, 2048}) {
            const auto signal = captureProject(*store, 2 * period, blockSize);
            for (int frame = 0; frame < 2 * period; ++frame) {
                const double gain = 1. - std::abs(1. - 2. * (frame % period) / period);
                const double expected = Carrier::level(frame) * gain;
                const auto index = static_cast<std::size_t>(frame);
                if (std::abs(signal[0][index] - expected) > 2.e-5 ||
                    std::abs(signal[1][index] + .5 * expected) > 2.e-5)
                    throw std::runtime_error("eighth-note pump at " + std::to_string(tempo) +
                        " BPM diverged at frame " + std::to_string(frame));
            }
        }
    }
    db.exec("UPDATE tempo_map SET bpm=120");

    using Bank = dsp::AdiShaperWaveBank;
    const int curve = dsp::AdiShaper::waveCurve(dsp::AdiShaper::Stage::Volume, dsp::AdiShaper::Band::Mid);
    const std::array points{Bank::Point{0, 1, 0, Bank::Shape::Hold}, Bank::Point{.5f, 0, 0, Bank::Shape::Hold}};
    Settings gate{{20, 0.}, {755, 1.}, {942, 1.}};
    for (std::size_t index = 0; index < points.size(); ++index) {
        const int addressId = Bank::firstId + 2 * static_cast<int>(index);
        gate.emplace_back(addressId, static_cast<double>(Bank::address(curve, points[index])) / Bank::wordMax);
        gate.emplace_back(addressId + 1, static_cast<double>(Bank::value(points[index])) / Bank::wordMax);
    }
    saveSettings(*store, gate);
    store.reset();
    store = Store::open(file, error);
    if (!store) throw std::runtime_error(toString(error));
    for (int blockSize : {256, 2048}) {
        const auto heard = captureProject(*store, 7000, blockSize);
        for (int frame = 0; frame < 7000; ++frame) {
            const bool open = std::any_of(starts.begin(), starts.end(), [frame](int onset) {
                return frame >= onset && frame < onset + 376;
            });
            for (std::size_t channel = 0; channel < heard.size(); ++channel) {
                const float wanted = open ? Carrier::level(frame) * (channel == 0 ? 1.f : -.5f) : 0.f;
                if (std::abs(heard[channel][static_cast<std::size_t>(frame)] - wanted) > 1.e-6f)
                    throw std::runtime_error("reopened MIDI clip gate at frame " + std::to_string(frame) +
                        " block " + std::to_string(blockSize) + " got " +
                        std::to_string(heard[channel][static_cast<std::size_t>(frame)]) + " expected " + std::to_string(wanted));
            }
        }
    }
    // Clear the gate for the serial-order witness. Save the two ranks with
    // the effect so undoing the next, single journal edit restores that order.
    Settings serial{{755, 0.}, {2049, 0.}, {2051, 0.}, {134, 1.}, {287, 1.}, {309, .5}};
    for (int i = 0; i < 8; ++i) {
        serial.emplace_back(170 + i, .45);
        serial.emplace_back(315 + i, .85);
    }
    saveSettings(*store, serial);
    const auto forward = captureProject(*store, 8192, 256);
    OpRequest move;
    move.opType = "device.setParam";
    move.payload = {{"dev", 1}, {"param", "721"}, {"norm", 0.}, {"real", 0.}};
    const auto moved = OpJournal(*store).commit(move);
    if (!moved.ok) throw std::runtime_error(moved.error);
    const auto reverse = captureProject(*store, 8192, 256);
    if (forward == reverse) throw std::runtime_error("Drive before Filter must change the rendered signal");
    const auto undone = History(*store).undo();
    if (!undone.ok || captureProject(*store, 8192, 256) != forward)
        throw std::runtime_error("one journal undo must restore the Filter-Drive render sample for sample");
}

// Track 1 carries stereo programme with nonzero mid and side. Track 2 holds
// separated impulses before a silent fader. Its signal can reach the detector
// only through the saved pre-FX route.
class KeyGraphSource final : public Node {
public:
    explicit KeyGraphSource(bool impulseTrack) : impulseTrack_(impulseTrack) {}
    static constexpr std::array hitFrames{1111, 2863};
    void process(const NodeIo& io) noexcept override {
        for (int sample = 0; sample < io.frames; ++sample, ++position_) {
            const int outIndex = io.blockOffset + sample;
            io.out[0][outIndex] = impulseTrack_ ? (position_ == hitFrames[1] ? .75f : 0.f) : .375f;
            io.out[1][outIndex] = impulseTrack_ ? (position_ == hitFrames[0] ? .875f : 0.f) : -.125f;
        }
    }
private:
    bool impulseTrack_;
    int position_ = 0;
};

void routedStereoKey(const std::filesystem::path& file) {
    StoreError error{};
    auto store = Store::createEmpty(file, error);
    if (!store) throw std::runtime_error(toString(error));
    auto& db = store->db();
    db.exec("UPDATE project SET sample_rate=48000;"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
            "(1,'audio','Programme',0),(2,'audio','Key',1),(9,'master','Main',2);"
            "INSERT INTO mixer_strip(track_id,volume_db) VALUES(1,0),(2,-150),(9,0);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
            "(1,'internal','org.adidaw.builtin.adi-shaper','ADI-Shaper','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'ADI-Shaper');"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);");
    OpRequest route;
    route.opType = "routing.connect";
    route.payload = {{"id", 1}, {"srcKind", "track"}, {"src", 2}, {"dstKind", "device"},
                     {"dst", 1}, {"kind", "sidechain"}, {"keyTap", "pre_fx"}};
    route.label = "Key input";
    const auto connected = OpJournal(*store).commit(route);
    if (!connected.ok) throw std::runtime_error(connected.error);
    // External detection; restart Width from audio. At 120 BPM its cycle
    // lasts 750 frames; only the first of its eight held points has zero width.
    saveSettings(*store, {{937, 1.}, {945, 1.}, {62, 0.}, {65, 0.}});
    store.reset();
    store = Store::open(file, error);
    if (!store) throw std::runtime_error(toString(error));

    constexpr int frames = 4096;
    for (bool preFx : {true, false}) {
        if (!preFx) store->db().exec("UPDATE routing_key_taps SET tap='post_mixer' WHERE routing_id=1");
        for (const int quantum : {256, 2048}) {
            KeyGraphSource programme(false), key(true);
            Session reader;
            reader.graph().setFadeFrames(0);
            reader.setSourcesFor([&](std::int64_t owner) {
                if (owner == 1) return std::vector<Node*>{&programme};
                if (owner == 2) return std::vector<Node*>{&key};
                return std::vector<Node*>{};
            });
            SessionSpec spec;
            spec.sampleRate = sampleRate;
            spec.maxFrames = quantum;
            if (!reader.load(*store, device::withBuiltinDevices(), spec)) throw std::runtime_error(reader.error());
            const auto* effect = reader.instanceFor(1);
            if (!effect || !effect->loaded() || effect->sidechainInputChannels() != 2 || effect->latencySamples() != 672)
                throw std::runtime_error("expected the registered stereo key and detector lookahead");
            reader.transport().play();
            std::array<std::array<float, frames>, 2> capture{};
            for (int start = 0; start < frames; start += quantum) {
                float* outputs[]{capture[0].data() + start, capture[1].data() + start};
                AudioIo sink;
                sink.out = outputs;
                sink.numOut = 2;
                sink.frames = quantum;
                sink.streamTimeSamples = start;
                reader.process(sink);
            }
            for (const int marker : KeyGraphSource::hitFrames) {
                const int onset = marker + 671;
                // Width can change the side component. A key summed into the
                // output would also move mid; check every sample around its arrival.
                for (int position = marker - 1; position <= onset + 94; ++position) {
                    const auto index = static_cast<std::size_t>(position);
                    if (std::abs(.5f * (capture[0][index] + capture[1][index]) - .125f) > 2.e-6f)
                        throw std::runtime_error("external stereo key leaked into the programme or muted its mid");
                }
                for (int delta = -1; delta <= 94; ++delta) {
                    const auto index = static_cast<std::size_t>(onset + delta);
                    const bool narrowed = preFx && delta >= 0 && delta < 94;
                    const float expectedLeft = narrowed ? .125f : .375f;
                    const float expectedRight = narrowed ? .125f : -.125f;
                    if (std::abs(capture[0][index] - expectedLeft) > 2.e-6f ||
                        std::abs(capture[1][index] - expectedRight) > 2.e-6f)
                        throw std::runtime_error("session key at " + std::to_string(onset + delta) +
                            " with block " + std::to_string(quantum) + " pre FX " + std::to_string(preFx) +
                            ": " + std::to_string(capture[0][index]) + ", " + std::to_string(capture[1][index]));
                }
            }
        }
    }
}

} // namespace

int main() {
    try {
        adi::test::TempDirectory temp{"adi_shaper_session", "beat_gate"};
        adi::StoreError error{};
        auto store = adi::Store::create(temp.path() / "gate.adi", error);
        if (!store) throw std::runtime_error(adi::toString(error));
        auto& db = store->db();
        db.exec("UPDATE project SET sample_rate=48000;"
                "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Signal'),(9,'master','Main');"
                "INSERT INTO mixer_strip(track_id) VALUES(1),(9);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                "(1,'internal','org.adidaw.builtin.adi-shaper','ADI-Shaper','effect');"
                "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'ADI-Shaper');"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,175.78125,0);");
        {
            SQLite::Statement change(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(?,87.890625,0)");
            change.bind(1, adi::textproj::kPPQ);
            change.exec();
        }
        for (const int size : {256, 2048}) {
            for (const bool compensate : {true, false}) render(*store, size, compensate);
        }
        routedStereoKey(temp.path() / "routed-key.adi");
        clipGateAndOrder(temp.path() / "clips.adi");
        reopenedStages(store, temp.path() / "gate.adi");
        std::puts("ADI-Shaper Session beat gate passed at both block sizes with compensation on and off.");
        return 0;
    } catch (const std::exception& e) {
        std::printf("FAIL %s\n", e.what());
        return 1;
    }
}

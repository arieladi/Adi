// SPDX-License-Identifier: AGPL-3.0-or-later
// HI-01: real native playback and view publication, never a fake presentation.
#include "temp_directory.hpp"
#include "groove_fixture.hpp"
#include "wait_for_event.hpp"
#include "adi/applied_batches.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/automation_edits.hpp"
#include "adi/blob.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/digest.hpp"
#include "adi/engine/audio_recording.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/project_view.hpp"
#include "adi/engine/midi_hardware.hpp"
#include "adi/engine/session.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/gesture_presentation.hpp"
#include "adi/gesture_producers.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/freeze_capture.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace adi;
using namespace adi::engine;
namespace g = adi::gesture;
int checks = 0, failures = 0;
void check(bool value, const std::string& name) {
    ++checks;
    if (!value) { ++failures; std::printf("FAIL %s\n", name.c_str()); }
}
void require(bool value, const std::string& name) {
    if (!value) throw std::runtime_error(name);
}
struct Source final : Node {
    int prepares = 0;
    std::optional<int> impulse;
    std::array<double, 2> level{0.25, 0.5};
    bool rejectNext = false;
    void prepare(double, std::int32_t) override {
        ++prepares;
        if (std::exchange(rejectNext, false)) throw std::runtime_error("reject test format");
    }
    bool processesDouble() const noexcept override { return true; }
    const char* name() const noexcept override { return "gesture native source"; }
    void process(const NodeIo& io) noexcept override {
        for (int channel = 0; channel < io.channels; ++channel) {
            const double value = level[channel == 0 ? 0 : 1];
            const bool hasImpulse = impulse && *impulse >= io.blockOffset && *impulse - io.blockOffset < io.frames;
            if (io.wide()) {
                auto* out = io.out64[channel];
                std::fill_n(out + io.blockOffset, io.frames, impulse ? 0.0 : value);
                if (hasImpulse) out[*impulse] = value;
            } else {
                auto* out = io.out[channel];
                std::fill_n(out + io.blockOffset, io.frames, impulse ? 0.0f : static_cast<float>(value));
                if (hasImpulse) out[*impulse] = static_cast<float>(value);
            }
        }
    }
};
struct Probe {
    int prepares = 0, destroys = 0, floatBlocks = 0, wideBlocks = 0;
    bool duringSql = false, duringAudio = false, overflow = false;
    std::array<std::int64_t, 128> noteOns{};
    std::size_t notes = 0;
    std::int64_t clock = 0;
    int pedalUps = 0, pedalDowns = 0;
};
struct Device final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::shared_ptr<Probe> probe;
    sqlite3* database;
    bool instrument;
    Device(std::shared_ptr<Probe> observation, sqlite3* db, bool synth)
        : probe(std::move(observation)), database(db), instrument(synth) {
        identity_.format = "vst3"; identity_.uid = "test.gesture.native";
    }
    ~Device() override { ++probe->destroys; }
    const device::DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return instrument ? EventFlow::Consume : EventFlow::Through; }
    void prepare(double, std::int32_t) override {
        ++probe->prepares;
        probe->duringSql = probe->duringSql || sqlite3_get_autocommit(database) == 0;
        probe->duringAudio = probe->duringAudio || audio::onAudioThread;
    }
    void process(const NodeIo& io) noexcept override {
        if (io.wide()) ++probe->wideBlocks; else ++probe->floatBlocks;
        for (const auto& event : io.events) {
            if (event.type == EventType::Controller && event.paramId == 64) ++(event.value == 0 ? probe->pedalUps : probe->pedalDowns);
            if (event.type != EventType::NoteOn) continue;
            if (probe->notes < probe->noteOns.size()) probe->noteOns[probe->notes++] = probe->clock + event.frame;
            else probe->overflow = true;
        }
        for (int channel = 0; channel < io.channels; ++channel) {
            for (int frame = 0; frame < io.frames; ++frame) {
                const auto at = io.blockOffset + frame;
                if (io.wide()) io.out64[channel][at] = !instrument && io.in64 && io.in64[channel] ? io.in64[channel][at] : 0.0;
                else io.out[channel][at] = !instrument && io.in && io.in[channel] ? io.in[channel][at] : 0.0f;
            }
        }
    }
};
// Audits sequencing while every operation delegates to the real adapter.
class AuditPresentation final : public g::Presentation {
public:
    AuditPresentation(Store& store, ProjectView& view, engine::Session& session)
        : store_(store), native_(view, session) {}
    int captures = 0, preparations = 0, publications = 0;
    int verifiedCaptures = 0;
    bool captureInTransaction = true, laterAutocommit = true;
    std::function<void()> afterPrepare;
    g::PresentationStatus adoptCommitted(const Store& store, const g::Base& base,
                                        const AppliedBatch* batch) override {
        outside(); return native_.adoptCommitted(store, base, batch);
    }
    std::optional<OpPresentationImageGuard> adoptedImage(const g::Base& base) const noexcept override {
        return native_.adoptedImage(base);
    }
    g::CaptureResult capture(const Store& store, const g::Base& base, const g::OwnerToken& owner,
                             g::Strategy strategy, std::span<const OpRequest> requests) override {
        insideCapture();
        return native_.capture(store, base, owner, strategy, requests);
    }
    g::CaptureResult captureVerified(const Store& store, const g::Base& base, const g::OwnerToken& owner,
                                     g::Strategy strategy, std::span<const OpRequest> requests,
                                     const OpPresentationImageGuard& verifiedImage) override {
        insideCapture();
        ++verifiedCaptures;
        return native_.captureVerified(store, base, owner, strategy, requests, verifiedImage);
    }
    g::CaptureResult captureWithClaims(const Store& store, const g::Base& base, const g::OwnerToken& owner,
                                       g::Strategy strategy, std::span<const OpRequest> requests,
                                       std::span<const g::TargetClaim> claims) override {
        insideCapture();
        return native_.captureWithClaims(store, base, owner, strategy, requests, claims);
    }
    g::CaptureResult captureVerifiedWithClaims(const Store& store, const g::Base& base, const g::OwnerToken& owner,
                                               g::Strategy strategy, std::span<const OpRequest> requests,
                                               const OpPresentationImageGuard& verifiedImage,
                                               std::span<const g::TargetClaim> claims) override {
        insideCapture();
        ++verifiedCaptures;
        return native_.captureVerifiedWithClaims(store, base, owner, strategy, requests, verifiedImage, claims);
    }
    void insideCapture() {
        ++captures;
        captureInTransaction = captureInTransaction && sqlite3_get_autocommit(store_.db().getHandle()) == 0;
    }
    g::PrepareResult prepare(std::unique_ptr<const g::CapturedPresentation> captured) override {
        ++preparations; outside();
        auto result = native_.prepare(std::move(captured));
        if (afterPrepare) afterPrepare();
        return result;
    }
    g::PresentationStatus publish(std::unique_ptr<g::PreparedPresentation> prepared) override {
        ++publications; outside(); return native_.publish(std::move(prepared));
    }
    g::PresentationStatus promote(const Store& store, const g::Base& base,
                                 const g::OwnerToken& owner, const AppliedBatch& batch) override {
        outside(); return native_.promote(store, base, owner, batch);
    }
    g::PresentationStatus clear(const g::OwnerToken& owner) override { return native_.clear(owner); }
private:
    void outside() { laterAutocommit = laterAutocommit && sqlite3_get_autocommit(store_.db().getHandle()) != 0; }
    Store& store_;
    g::EnginePresentation native_;
};
struct Fixture {
    test::TempDirectory directory{"gesture_playback", "native"};
    std::unique_ptr<Store> store;
    Source source, referenceSource;
    std::shared_ptr<Probe> probe = std::make_shared<Probe>();
    engine::Session session;
    ProjectView view;
    std::shared_ptr<AuditPresentation> presentation;
    std::shared_ptr<g::Coordinator> coordinator;
    Precision precision;
    int loads = 0;
    std::int64_t clock = 0;
    explicit Fixture(Precision width, bool midi = false, bool automated = false, std::int32_t maxFrames = 64,
                     bool pedal = false, bool delayProbe = false, const OpRequest* legacyRoute = nullptr,
                     bool groove = false, bool armedMidi = false)
        : precision(width) {
        StoreError error{};
        store = Store::createEmpty(directory.path() / "project.adi", error);
        require(static_cast<bool>(store), "create native gesture project");
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Source',0),(2,'return','Return',1),(9,'master','Main',2);"
                        "INSERT INTO mixer_strip(track_id,pan_law) VALUES(1,2),(2,2),(9,2);"
                        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES"
                        "(1,'track',1,'track',9,'main',0),(2,'track',2,'track',9,'main',0),(3,'track',1,'track',2,'send',-150);"
                        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.gesture.native','Probe','effect');"
                        "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
                        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(7,1,0,1,'Probe');"
                        "DELETE FROM tempo_map; INSERT INTO tempo_map(id,pos_ticks,bpm,curve,tension) VALUES(37,0,120,0,0.25)");
        if (midi) {
            store->db().exec(armedMidi ? "UPDATE tracks SET kind='midi', record_armed=1, monitor_mode=2 WHERE id=1"
                                       : "UPDATE tracks SET kind='midi' WHERE id=1");
            // Build an older history that could send to hardware even with a local instrument.
            if (legacyRoute)
                require(OpJournal(*store).commit(*legacyRoute).ok && History(*store).undo().ok,
                        "seed a hardware MIDI route for replay");
            store->db().exec("UPDATE plugin_refs SET subtype='instrument';"
                            "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(4,1,'midi',0,0,192192)");
            NoteRecord note{}; note.note_id = 42; note.key = 60; note.vel_on = 100;
            note.probability = 10000; note.start_ticks = 24024; note.dur_ticks = 12012;
            require(store->putEventStream(4, "notes", writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{note})), "seed native ANOT");
            if (groove) {
                auto& db = store->db();
                test::applyGrooves(db);
                note.start_ticks += 6006;
                const auto data = writeStream<NoteRecord>(FourCC::Notes,std::array{note});
                SQLite::Statement pattern(db,"INSERT INTO groove_pool(id,name,length_ticks,base_ticks,data) "
                                             "VALUES(1,'Late',48048,24024,?)");
                pattern.bind(1,data.data(),static_cast<int>(data.size()));
                pattern.exec();
                db.exec("INSERT INTO clip_grooves VALUES(4,1);"
                        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
                        "VALUES(8,'track',9,'grooveAmount','real','%',0,130);"
                        "INSERT INTO device_chains(id,track_id) VALUES(10,2);"
                        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(12,10,0,'Rack',1,'audio_effect');"
                        "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(13,12,0,'Parallel')");
                const std::array<AutomationPoint,1> points{{{0,100.,0,1,0,0,1}}};
                require(store->putAutomationData(8,std::nullopt,writeStream<AutomationPoint>(
                    FourCC::Automation,points,1,StreamFlags::SortedByTime)), "seed Main groove lane");
            }
            if (pedal) {
                store->db().exec("UPDATE clips SET length_ticks=23063040 WHERE id=4"); // past every block rendered here
                const std::array<controllers::Point, 1> held{{{0, 0, 1, 0, 0, 0}}};
                auto sustain = controllers::prepareWrite(*store, 4, 0, 64, held);
                require(sustain.ok && controllers::commitPrepared(*store, sustain).ok, "seed held pedal");
            }
        }
        if (automated) {
            store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain) VALUES(6,'track',1,'volume',0,'real')");
            const auto request = automation::writePoints(8, 6, nullptr,
                Payload::array({Payload{{"id", UINT64_MAX - 7}, {"time", 0}, {"value", 0.0}, {"curve", 0}, {"tension", 0.0}}}));
            require(OpJournal(*store).commit(request).ok, "seed native AAUT");
        }
        session.graph().setFadeFrames(0);
        if (delayProbe) {
            store->db().exec("UPDATE project SET sample_rate=48000; UPDATE routing SET gain_db=0 WHERE id=3");
            referenceSource.level = {0.5, 0.25};
        }
        if (!midi) {
            session.setSourcesFor([this, delayProbe](std::int64_t track) {
                if (track == 1) return std::vector<Node*>{&source};
                if (track == 2 && delayProbe) return std::vector<Node*>{&referenceSource};
                return std::vector<Node*>{};
            });
        }
        SessionSpec spec; spec.sampleRate = 48000; spec.maxFrames = maxFrames; spec.precision = width;
        require(session.load(*store, [this, midi](const DeviceRequest&, std::string&) {
            ++loads; return std::make_unique<Device>(probe, store->db().getHandle(), midi);
        }, spec), "load native gesture Session: " + session.error());
        view.refresh(*store);
        presentation = std::make_shared<AuditPresentation>(*store, view, session);
        auto attached = g::Coordinator::attach(*store, presentation);
        require(attached.status.ok() && attached.value, "attach native coordinator: " + attached.status.message);
        coordinator = std::move(attached.value);
        session.transport().play();
    }
    std::unique_ptr<g::Session> begin(std::unique_ptr<g::Producer> producer, g::Strategy strategy = g::Strategy::LiveValues) {
        g::Spec spec; spec.strategy = strategy; spec.label = "native gesture";
        auto result = coordinator->begin(spec, std::move(producer));
        require(result.status.ok() && result.session, "begin native gesture: " + result.status.message);
        return std::move(result.session);
    }
    void update(g::Session& gesture, std::unique_ptr<const g::Input> input, const std::string& label) {
        const auto result = gesture.update(std::move(input));
        check(result.status.ok() && result.preview && gesture.state() == g::State::Previewed,
              label + ": actual native preview accepted: " + result.status.message);
    }
    void block(double left, double right, bool verify, const std::string& label,
               const MidiHardwareSink* hardware = nullptr) {
        std::array<float, 64> a{}, b{}; std::array<double, 64> aw{}, bw{};
        float* outputs[]{a.data(), b.data()}; double* wide[]{aw.data(), bw.data()};
        AudioIo io; io.out = outputs; io.numOut = 2; io.frames = 64; io.streamTimeSamples = clock;
        io.midiHardware = hardware;
        if (precision == Precision::Float64) io.out64 = wide;
        probe->clock = clock; session.process(io); clock += 64;
        if (!verify) return;
        bool match = true;
        for (std::size_t at = 0; at < a.size(); ++at) {
            const auto l = precision == Precision::Float64 ? aw[at] : static_cast<double>(a[at]);
            const auto r = precision == Precision::Float64 ? bw[at] : static_cast<double>(b[at]);
            match = match && std::abs(l - left) < 1e-7 && std::abs(r - right) < 1e-7;
        }
        check(match, label + ": independent PCM oracle at native width");
    }
    void large(double left, double right, bool verify, const std::string& label) {
        const std::int32_t frames = 1024;
        std::vector<float> a(frames), b(frames); std::vector<double> aw(frames), bw(frames);
        float* outputs[]{a.data(), b.data()}; double* wide[]{aw.data(), bw.data()};
        AudioIo io; io.out = outputs; io.numOut = 2; io.frames = frames; io.streamTimeSamples = clock;
        if (precision == Precision::Float64) io.out64 = wide;
        const auto before = session.transport().position();
        probe->clock = clock; session.process(io); clock += frames;
        check(session.transport().position() == before + frames, label + ": the block renders and advances the transport");
        if (!verify) return;
        bool match = true;
        for (std::size_t at = 0; at < a.size(); ++at) {
            const auto l = precision == Precision::Float64 ? aw[at] : static_cast<double>(a[at]);
            const auto r = precision == Precision::Float64 ? bw[at] : static_cast<double>(b[at]);
            match = match && std::abs(l - left) < 1e-7 && std::abs(r - right) < 1e-7;
        }
        check(match, label + ": independent PCM oracle at native width");
    }
    void sound(double left, double right, const std::string& label) {
        // Let the existing five-millisecond mixer ramp settle, without copying
        // its algorithm or changing the production smoothing configuration.
        for (int n = 0; n < 8; ++n) block(0, 0, false, label);
        block(left, right, true, label);
    }
    void notes(const std::vector<std::int64_t>& expected, const std::string& label) {
        session.transport().locate(0); clock = 0; probe->notes = 0;
        if (auto* clips = session.clips()) require(clips->prime(), label + ": prime clip readers");
        for (int n = 0; n < 10; ++n) block(0, 0, false, label);
        bool same = probe->notes == expected.size();
        for (std::size_t n = 0; n < std::min(probe->notes, expected.size()); ++n) same = same && probe->noteOns[n] == expected[n];
        check(same && !probe->overflow, label + ": literal native MIDI onset samples");
    }
    void cancel(g::Session& gesture, const std::string& label) {
        const auto result = gesture.cancel();
        check(result.status.ok() && result.presentation.state == g::PresentationState::Current &&
              gesture.state() == g::State::Cancelled, label + ": restores and releases native owner");
    }
    void clean(const std::string& label) {
        check(presentation->captures > 0 && presentation->captureInTransaction && presentation->laterAutocommit &&
              !probe->duringSql && !probe->duringAudio,
              label + ": scratch capture rolls back before native preparation/publication");
        check(loads == 1 && probe->destroys == 0 && !probe->overflow, label + ": no respawn or destruction of live device");
        check(precision == Precision::Float64 ? probe->wideBlocks > 0 && probe->floatBlocks == 0
                                            : probe->floatBlocks > 0 && probe->wideBlocks == 0,
              label + ": actual device consumed requested width only");
    }
};

void scalars(Precision precision) {
    Fixture f(precision);
    const auto digest = digestProject(*f.store).text;
    const auto head = OpJournal(*f.store).headSeq();
    const auto sequence = appliedSource(*f.store).sequence();
    const auto prepared = f.probe->prepares, sourcePrepared = f.source.prepares;
    const auto rebuilds = f.session.stats().rebuilds;
    f.sound(0.25, 0.5, "committed source");
    auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*volume, std::make_unique<g::ScalarInput>(-20.0), "volume preview");
    f.sound(0.025, 0.05, "volume preview");
    check(f.view.current()->findTrack(1)->volumeDb == -20.0f && f.view.committed()->findTrack(1)->volumeDb == 0.0f,
          "view composes audible scalar without replacing committed snapshot");
    auto pan = f.begin(g::scalarProducer({g::ScalarKind::TrackPan, 1}));
    f.update(*pan, std::make_unique<g::ScalarInput>(1.0), "disjoint pan overlay");
    f.sound(0, 0.05, "simultaneous volume and balance pan");
    f.cancel(*volume, "cancel volume only"); f.sound(0, 0.5, "pan owner survives other cancel");
    f.cancel(*pan, "cancel pan"); f.sound(0.25, 0.5, "all scalar owners cleared");
    auto send = f.begin(g::scalarProducer({g::ScalarKind::RoutingGain, 3}));
    f.update(*send, std::make_unique<g::ScalarInput>(0.0), "send preview");
    f.sound(0.5, 1.0, "return receives preview send");
    check(f.view.current()->sends.size() == 1 && f.view.current()->sends.front()->gainDb == 0 &&
          f.view.committed()->sends.size() == 1 && f.view.committed()->sends.front()->gainDb == -150,
          "send preview visible separately from committed route");
    f.cancel(*send, "cancel send"); f.sound(0.25, 0.5, "send restoration");
    check(digestProject(*f.store).text == digest && OpJournal(*f.store).headSeq() == head &&
          appliedSource(*f.store).sequence() == sequence,
          "preview/cancel creates no material, journal head or applied publication");
    check(f.probe->prepares == prepared && f.source.prepares == sourcePrepared && f.session.stats().rebuilds == rebuilds,
          "scalar overlays neither rebuild nor prepare live nodes");
    require(f.session.refresh(*f.store), "ordinary refresh after scalar previews");
    f.view.refresh(*f.store, f.session.overriddenLanes());
    for (int n = 0; n < 4; ++n) {
        f.session.tick(1000 + n); f.sound(0.25, 0.5, "retired scalar images cannot poison ordinary refreshed playback");
    }
    f.clean("scalar native gate");
}

void trackDelay(Precision precision) {
    Fixture f(precision, false, false, 64, false, true);
    const auto count = OpJournal(*f.store).count();
    const auto head = OpJournal(*f.store).headSeq();
    auto pulse = [&](int sourceAt, int referenceAt, const char* context) {
        std::array<float, 64> left{}, right{};
        std::array<double, 64> wideLeft{}, wideRight{};
        float* outputs[]{left.data(), right.data()};
        double* wide[]{wideLeft.data(), wideRight.data()};
        AudioIo io;
        io.out = outputs;
        io.numOut = 2;
        io.frames = 64;
        if (precision == Precision::Float64) io.out64 = wide;
        f.source.impulse = -1;
        f.referenceSource.impulse = -1;
        for (int block = 0; block < 8; ++block) {
            io.streamTimeSamples = f.clock;
            f.session.process(io);
            f.clock += io.frames;
        }
        f.source.impulse = 0;
        f.referenceSource.impulse = 0;
        io.streamTimeSamples = f.clock;
        f.session.process(io);
        f.clock += io.frames;
        bool match = true;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto at = static_cast<int>(i);
            const double expectedL = (at == sourceAt ? 0.5 : 0.0) + (at == referenceAt ? 0.5 : 0.0);
            const double expectedR = (at == sourceAt ? 1.0 : 0.0) + (at == referenceAt ? 0.25 : 0.0);
            const auto l = precision == Precision::Float64 ? wideLeft[i] : static_cast<double>(left[i]);
            const auto r = precision == Precision::Float64 ? wideRight[i] : static_cast<double>(right[i]);
            match = match && std::abs(l - expectedL) < 1e-7 && std::abs(r - expectedR) < 1e-7;
        }
        check(match, std::string(context) + ": dry strip and Post send land together on the expected samples");
    };
    pulse(0, 0, "default delay");
    auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
    auto* const readers = f.session.clips();
    f.update(*drag, std::make_unique<g::ScalarInput>(21.2), "Track Delay late");
    check(OpJournal(*f.store).count() == count && OpJournal(*f.store).headSeq() == head &&
              f.view.current()->findTrack(1)->delaySamples == 21,
          "a signed sample delay is visible during drag without a journal write");
    check(f.session.clips() == readers, "the delay preview keeps the existing clip reader");
    pulse(21, 0, "late before release");
    require(f.session.graph().currentGraph()->retapLatency(), "retap prepared Track Delay graph");
    pulse(21, 0, "late after a native latency retap");
    f.update(*drag, std::make_unique<g::ScalarInput>(-19), "Track Delay early");
    pulse(0, 19, "early before release");
    f.cancel(*drag, "Track Delay Esc");
    check(f.session.clips() == readers, "Esc keeps the existing clip reader");
    pulse(0, 0, "restored after Esc");
    check(OpJournal(*f.store).count() == count && f.view.current()->findTrack(1)->delaySamples == 0,
          "cancel restores the original delay image");

    g::RelativeScalarSelection selection{g::ScalarKind::TrackDelay, 1, {2, 1}, {-48000, 48000, {}}};
    auto relative = f.begin(g::relativeScalarProducer(selection), g::Strategy::Structural);
    f.update(*relative, std::make_unique<g::RelativeScalarInput>(30), "relative delay");
    check(f.view.current()->findTrack(1)->delaySamples == 30 &&
              f.view.current()->findTrack(2)->delaySamples == 30 && OpJournal(*f.store).count() == count,
          "two tracks preview under one captured gesture");
    const auto committed = relative->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok &&
              OpJournal(*f.store).count() == count + 2,
          "two signed delays commit in one gesture transaction");
    check(History(*f.store).undo().ok && f.coordinator->drain(601).status.ok() &&
              f.view.current()->findTrack(1)->delaySamples == 0 &&
              f.view.current()->findTrack(2)->delaySamples == 0,
          "one Undo restores both captured delays");
    pulse(0, 0, "restored after Undo");

    auto unchanged = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
    auto* const currentReaders = f.session.clips();
    f.update(*unchanged, std::make_unique<g::ScalarInput>(23), "temporary delay");
    f.update(*unchanged, std::make_unique<g::ScalarInput>(0), "delay back to Begin");
    check(f.session.clips() == currentReaders, "returning to the origin keeps the existing clip reader");
    check(unchanged->commit().semanticNoOp && OpJournal(*f.store).headSeq() == head,
          "return to the original delay requires no step");
    pulse(0, 0, "unchanged End");

    require(f.session.setDelayCompensation(false), "disable Delay Compensation");
    auto disabled = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
    const auto refused = disabled->update(std::make_unique<g::ScalarInput>(9));
    check(refused.status.error == g::Error::UnsupportedPreview && OpJournal(*f.store).headSeq() == head,
          "Track Delay preview is unavailable while compensation is off");
    f.cancel(*disabled, "release the disabled delay drag");
    f.clean("Track Delay");
}

void armedMidiTrackDelayRace(Precision precision) {
    Fixture f(precision, true, false, 64, false, false, nullptr, false, true);
    std::atomic<bool> stop{false};
    std::atomic<int> blocks{0};
    std::thread audio([&] {
        std::array<float, 64> left{}, right{};
        std::array<double, 64> wideLeft{}, wideRight{};
        float* out[]{left.data(), right.data()};
        double* wide[]{wideLeft.data(), wideRight.data()};
        std::int64_t sample = 0;
        while (!stop.load(std::memory_order_acquire)) {
            AudioIo io;
            io.out = out;
            io.numOut = 2;
            io.frames = 64;
            io.streamTimeSamples = sample;
            if (precision == Precision::Float64) io.out64 = wide;
            f.session.process(io);
            sample += 64;
            blocks.fetch_add(1, std::memory_order_relaxed);
        }
    });
    for (int iteration = 0; iteration < 40; ++iteration) {
        auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
        f.update(*drag, std::make_unique<g::ScalarInput>(16.0), "armed MIDI Track Delay preview");
        f.cancel(*drag, "armed MIDI Track Delay cancel");
    }
    stop.store(true, std::memory_order_release);
    audio.join();
    check(blocks.load(std::memory_order_relaxed) > 0 && f.session.midiClips() != nullptr,
          "reused live MIDI readers remain race-free during armed Track Delay preview");
}

void rebuildAcrossGesture(Precision precision) {
    // A failed prepare can already have changed the shared nodes. A
    // cancellation still needs a valid graph in the original configuration.
    {
        Fixture f(precision, false, false, 64, false, true);
        auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
        f.update(*drag, std::make_unique<g::ScalarInput>(-21), "preview before failed precision switch");
        const auto changes = f.session.stats().formatChanges;
        const Precision other = precision == Precision::Float32 ? Precision::Float64 : Precision::Float32;
        f.source.rejectNext = true;
        check(!f.session.setPrecision(other) && !f.source.rejectNext &&
                  f.session.error().find("reject test format") != std::string::npos &&
                  f.session.stats().formatChanges == changes && f.session.spec().precision == precision &&
                  f.session.graph().currentGraph()->precision() == precision &&
                  f.session.graph().currentGraph()->preparationCurrent() &&
                  f.session.graph().currentGraph()->latencySamples() == 21,
              "a rejected precision restores shared preparation, counters and preview");
        f.cancel(*drag, "cancel after failed precision switch");
        check(f.session.graph().currentGraph()->latencySamples() == 0 &&
                  f.session.graph().currentGraph()->preparationCurrent(),
              "cancel after refusal restores the committed graph");
    }
    {
        Fixture f(precision, false, false, 64, false, true);
        auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
        f.update(*drag, std::make_unique<g::ScalarInput>(-21), "preview before device block change");
        f.session.prepare(48000, 128);
        check(f.session.error().empty() && f.session.live() &&
                  f.session.graph().currentGraph()->latencySamples() == 21,
              "device block change retains the drag and keeps the session live");
        f.cancel(*drag, "cancel after block change");
        const int preparesAfterCancel = f.probe->prepares;
        f.session.prepare(48000, 128);
        check(f.session.live() && f.probe->prepares == preparesAfterCancel &&
                  f.session.graph().currentGraph()->latencySamples() == 0 &&
                  f.session.graph().currentGraph()->preparationCurrent(),
              "cancel at the new device format keeps the session live and same-format prepare a no-op");
    }
    {
        Fixture f(precision, false, false, 64, false, true);
        auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
        f.update(*drag, std::make_unique<g::ScalarInput>(-21), "preview before refused PDC switch");
        f.session.setSourcesFor([&f, reject = true](std::int64_t track) mutable {
            if (std::exchange(reject, false)) throw std::runtime_error("reject PDC graph");
            if (track == 1) return std::vector<Node*>{&f.source};
            if (track == 2) return std::vector<Node*>{&f.referenceSource};
            return std::vector<Node*>{};
        });
        check(!f.session.setDelayCompensation(false) && f.session.spec().delayCompensation &&
                  f.session.graph().currentGraph()->delayCompensation() &&
                  f.session.graph().currentGraph()->latencySamples() == 21,
              "refused PDC switch keeps the preview compensated");
        f.cancel(*drag, "cancel after refused PDC switch");
        check(f.session.graph().currentGraph()->latencySamples() == 0,
              "refused PDC switch leaves the committed delay available");
    }
    {
        Fixture f(precision, false, false, 64, false, true);
        auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
        f.update(*drag, std::make_unique<g::ScalarInput>(-6.0), "preview before sample-rate switch");
        const auto formatBefore = f.session.mainLoudness().preparedFormatSequence();
        f.session.prepare(96000, 128);
        check(f.session.error().empty() && f.session.mainLoudness().preparedFormatSequence() != formatBefore,
              "sample-rate change during a gesture prepares the Main loudness meter for the new rate");
        f.cancel(*drag, "cancel after sample-rate switch");
    }
    // 1. Toggling Delay Compensation during an active Track Delay drag must keep
    // compensation off when the drag is cancelled instead of restoring a stale graph.
    {
        Fixture f(precision, false, false, 64, false, true);
        OpRequest seedDelay;
        seedDelay.opType = "mixer.setDelay";
        seedDelay.payload = {{"id", 1}, {"samples", -12}};
        require(OpJournal(*f.store).commit(seedDelay).ok && f.session.refresh(*f.store),
                "seed committed Track Delay");
        f.view.refresh(*f.store);
        auto drag = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
        f.update(*drag, std::make_unique<g::ScalarInput>(-21), "Track Delay drag before toggling PDC");
        check(f.session.graph().currentGraph()->delayCompensation() &&
                  f.session.graph().currentGraph()->latencySamples() == 21,
              "Track Delay preview active with compensation on");
        check(f.session.setDelayCompensation(false) && !f.session.spec().delayCompensation &&
                  !f.session.graph().currentGraph()->delayCompensation() &&
                  f.session.graph().currentGraph()->latencySamples() == 0,
              "disabling Delay Compensation during Track Delay drag suspends compensation");
        const Precision other = precision == Precision::Float32 ? Precision::Float64 : Precision::Float32;
        check(f.session.setPrecision(other) && f.session.spec().precision == other &&
                  f.session.graph().currentGraph()->precision() == other &&
                  !f.session.graph().currentGraph()->delayCompensation() &&
                  f.session.graph().currentGraph()->latencySamples() == 0,
              "switching precision during a Track Delay drag rebuilds staged and restore generations");
        f.cancel(*drag, "cancel Track Delay drag after disabling compensation and switching precision");
        check(!f.session.spec().delayCompensation && f.session.spec().precision == other &&
                  !f.session.graph().currentGraph()->delayCompensation() &&
                  f.session.graph().currentGraph()->precision() == other &&
                  f.session.graph().currentGraph()->latencySamples() == 0,
              "cancelling Track Delay drag keeps Delay Compensation off and switched precision active");
    }
    // 2. With a frozen track present, toggling Delay Compensation or Precision during a live
    // mixer drag must succeed and keep spec_ and the running graph in sync.
    {
        Fixture f(precision);
        const auto wavPath = f.directory.path() / "frozen.wav";
        std::vector<float> samples(512, 0.25f);
        {
            audio::WavWriter wav(wavPath, 48000, 2, audio::WavFormat::Float32);
            wav.write(samples.data(), 256);
            wav.close();
        }
        OpRequest importReq;
        require(media::prepareImport(*f.store, wavPath, 1, 0, importReq).ok &&
                    OpJournal(*f.store).commit(importReq).ok,
                "import audio for frozen track");
        f.store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(4,'audio','Frozen',3);"
                           "INSERT INTO mixer_strip(track_id) VALUES(4);"
                           "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) "
                           "VALUES(10,4,'audio',1,0,5333333);"
                           "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
                           "VALUES(10,1,0,256);");
        render::FreezeCaptureSpec freezeSpec;
        freezeSpec.tracks = {4};
        freezeSpec.endSample = 256;
        freezeSpec.session.sampleRate = 48000;
        freezeSpec.session.maxFrames = 64;
        freezeSpec.session.channels = 2;
        auto captured = render::captureFreezeAudio(*f.store, freezeSpec, [&](const DeviceRequest&, std::string&) {
            return std::make_unique<Device>(std::make_shared<Probe>(), f.store->db().getHandle(), false);
        });
        require(captured.ready(), "capture frozen track: " + captured.error());
        auto prepared = freeze::prepareFreeze(*f.store, std::move(captured), 0, 10);
        require(prepared.ready(), "prepare frozen track: " + prepared.error());
        require(freeze::commitFreeze(*f.store, prepared, 0).ok && f.session.refresh(*f.store),
                "commit and load frozen track");
        f.view.refresh(*f.store);
        auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
        f.update(*volume, std::make_unique<g::ScalarInput>(-12.0), "volume preview with frozen track");
        check(f.session.setDelayCompensation(false) && !f.session.spec().delayCompensation &&
                  !f.session.graph().currentGraph()->delayCompensation(),
              "setDelayCompensation(false) succeeds during a mixer drag with a frozen track");
        const Precision other = precision == Precision::Float32 ? Precision::Float64 : Precision::Float32;
        const auto renderAt = [&](Precision width) {
            std::array<float, 64> a{}, b{};
            std::array<double, 64> aw{}, bw{};
            float* outputs[]{a.data(), b.data()};
            double* wide[]{aw.data(), bw.data()};
            AudioIo io;
            io.out = outputs;
            io.numOut = 2;
            io.frames = 64;
            io.streamTimeSamples = f.clock;
            if (width == Precision::Float64) io.out64 = wide;
            f.probe->clock = f.clock;
            f.session.process(io);
            f.clock += 64;
        };
        const int beforeWide = f.probe->wideBlocks, beforeFloat = f.probe->floatBlocks;
        check(f.session.setPrecision(other) && f.session.spec().precision == other &&
                  f.session.graph().currentGraph()->precision() == other,
              "setPrecision succeeds during a mixer drag with a frozen track");
        renderAt(other);
        check(other == Precision::Float64 ? f.probe->wideBlocks == beforeWide + 1
                                          : f.probe->floatBlocks == beforeFloat + 1,
              "rebuilt frozen graph processes audio at the switched precision during the drag");
        const int afterSwitchWide = f.probe->wideBlocks, afterSwitchFloat = f.probe->floatBlocks;
        check(f.session.setPrecision(precision) && f.session.setDelayCompensation(true),
              "restoring precision and compensation during the same drag succeeds");
        renderAt(precision);
        check(precision == Precision::Float64 ? f.probe->wideBlocks == afterSwitchWide + 1
                                              : f.probe->floatBlocks == afterSwitchFloat + 1,
              "restored precision processes audio at the original width during the drag");
        f.session.prepare(48000, 128);
        check(f.session.error().empty() && f.session.live() && f.session.spec().maxFrames == 128,
              "device block-size change succeeds during a mixer drag with a frozen track");
        f.session.prepare(96000, 128);
        check(f.session.error().empty() && f.session.live() && f.session.spec().sampleRate == 96000,
              "device sample-rate change succeeds during a mixer drag with a frozen track");
        f.cancel(*volume, "cancel volume drag after frozen rebuilds");
        auto delay = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
        f.update(*delay, std::make_unique<g::ScalarInput>(-21), "Track Delay preview with frozen track");
        // The delay is counted at the song rate of 48 kHz; the device runs at 96 kHz here.
        check(f.session.graph().currentGraph()->latencySamples() == 42,
              "Track Delay preview applies latency with a frozen track present");
        f.session.prepare(48000, 64);
        check(f.session.error().empty() && f.session.live() && f.session.spec().sampleRate == 48000 &&
                  f.session.spec().maxFrames == 64 &&
                  f.session.graph().currentGraph()->latencySamples() == 0,
              "device format change during Track Delay drag with a frozen track falls back to committed graph");
        const auto committed = delay->commit();
        check(committed.status.ok() && committed.durable && committed.durable->ok &&
                  f.session.graph().currentGraph()->latencySamples() == 21 &&
                  f.view.current()->findTrack(1)->delaySamples == -21,
              "committing Track Delay after frozen-track format change publishes the committed latency");
    }
}

void relativeScalars(Precision precision) {
    Fixture f(precision);
    f.store->db().exec("UPDATE mixer_strip SET volume_db=-10 WHERE track_id=2;"
                       "UPDATE routing SET gain_db=0 WHERE id=3");
    require(f.session.refresh(*f.store), "refresh relative selection seed");
    f.view.refresh(*f.store);
    const auto head = OpJournal(*f.store).headSeq();
    const auto count = OpJournal(*f.store).count();
    const auto sequence = appliedSource(*f.store).sequence();
    const auto rebuilds = f.session.stats().rebuilds;
    const auto beginGain = std::pow(10.0, -10.0 / 20.0);
    f.sound(.25 * (1 + beginGain), .5 * (1 + beginGain), "relative origin");
    g::RelativeScalarSelection selection{g::ScalarKind::TrackVolume, 1, {2, 1}, {-70, 6, -150}};
    auto volume = f.begin(g::relativeScalarProducer(selection));
    selection.selected.assign(1, 9); // Caller-owned selection cannot change this gesture.
    f.update(*volume, std::make_unique<g::RelativeScalarInput>(-20), "relative volume -20");
    const auto quietReturn = std::pow(10.0, -30.0 / 20.0);
    f.sound(.025 * (1 + quietReturn), .05 * (1 + quietReturn), "two relative volume overlays");
    check(f.view.current()->findTrack(1)->volumeDb == -20 &&
              f.view.current()->findTrack(2)->volumeDb == -30 &&
              f.view.current()->findTrack(9)->volumeDb == 0,
          "captured selection changes both targets and excludes later selection");
    f.update(*volume, std::make_unique<g::RelativeScalarInput>(-10),
             "relative reverse toward origin");
    f.sound(.25 * beginGain * 1.1, .5 * beginGain * 1.1,
            "latest absolute coordinate, not prior preview");
    check(f.view.current()->findTrack(2)->volumeDb == -20,
          "relative reversal retains original offset");
    f.update(*volume, std::make_unique<g::RelativeScalarInput>(0),
             "return relative volume to Begin");
    const auto unchanged = volume->commit();
    check(unchanged.status.ok() && unchanged.semanticNoOp && unchanged.durable &&
              unchanged.durable->ok,
          "return-to-origin selection commits nothing");
    check(OpJournal(*f.store).headSeq() == head && OpJournal(*f.store).count() == count &&
              appliedSource(*f.store).sequence() == sequence,
          "relative previews and empty End publish no journal batch");
    f.sound(.25 * (1 + beginGain), .5 * (1 + beginGain),
            "empty relative End restores committed sound");

    check(f.session.stats().rebuilds == rebuilds, "relative gain previews never rebuild the graph");
    auto durable =
        f.begin(g::relativeScalarProducer({g::ScalarKind::TrackVolume, 1, {2, 1}, {-70, 6, -150}}));
    f.update(*durable, std::make_unique<g::RelativeScalarInput>(-20), "durable relative preview");
    const auto committed = durable->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok &&
              OpJournal(*f.store).count() == count + 2,
          "one relative End submits exactly two existing scalar operations");
    check(History(*f.store).undo().ok, "relative transaction releases navigation lease");
    check(f.coordinator->drain(601).status.ok(), "native owner adopts relative Undo");
    check(f.store->db()
                      .execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=1")
                      .getDouble() == 0 &&
              f.store->db()
                      .execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=2")
                      .getDouble() == -10,
          "one Undo restores both starting values");
    f.sound(.25 * (1 + beginGain), .5 * (1 + beginGain), "one relative Undo restores native PCM");
    check(History(*f.store).redo().ok, "one relative Redo succeeds");
    check(f.coordinator->drain(602).status.ok(), "native owner adopts relative Redo");
    f.sound(.025 * (1 + quietReturn), .05 * (1 + quietReturn),
            "one relative Redo restores both audible gains");
    check(History(*f.store).undo().ok, "restore origin before pan selection");
    require(f.coordinator->drain(603).status.ok(), "drain origin restore");
    f.store->db().exec("UPDATE mixer_strip SET pan=-1 WHERE track_id=2");
    require(f.session.refresh(*f.store), "refresh relative pan seed");
    f.view.refresh(*f.store);
    const auto panRebuilds = f.session.stats().rebuilds;
    auto pan =
        f.begin(g::relativeScalarProducer({g::ScalarKind::TrackPan, 1, {1, 2}, {-1, 1, {}}}));
    f.update(*pan, std::make_unique<g::RelativeScalarInput>(1), "relative pan");
    check(f.view.current()->findTrack(1)->pan == 1 && f.view.current()->findTrack(2)->pan == 0,
          "pan selection preserves the captured offset");
    f.sound(0, .5 * (1 + beginGain), "relative source and return balance heard");
    f.cancel(*pan, "cancel relative pan");
    f.sound(.25 * (1 + beginGain), .5, "relative pan cancel restores both actual balances");
    check(f.session.stats().rebuilds == panRebuilds,
          "relative pan previews never rebuild the graph");
    f.clean("relative native gate");
}

// Lower-level producer arithmetic tests supplement the sealed coordinator and
// actual PCM tests above. A Proposal here alone is not journal admission.
void relativeScalarOrigins() {
    Fixture f(Precision::Float64);
    const g::Base base{appliedSource(*f.store), OpJournal(*f.store).headSeq(),
                       appliedSource(*f.store).sequence()};
    const auto capture = [&](g::RelativeScalarSelection selection) {
        auto producer = g::relativeScalarProducer(std::move(selection));
        auto origin = producer->captureOrigin(*f.store, base);
        require(origin.status.ok() && origin.value,
                "capture relative arithmetic origin: " + origin.status.message);
        return std::pair{std::move(producer), std::move(origin.value)};
    };
    const auto values = [&](g::Producer &producer, const g::Origin &origin, double input,
                            const std::map<std::int64_t, double> &expected,
                            const std::string &label) {
        const auto result = producer.prepare(*f.store, base, origin, g::RelativeScalarInput(input));
        bool matches = result.status.ok() && result.value.requests.size() == expected.size();
        std::map<std::int64_t, double> actual;
        for (const auto &request : result.value.requests) {
            const auto &payload = request.payload;
            const auto field = payload.contains("db") ? "db" : "pan";
            matches =
                actual
                    .emplace(payload.at("id").get<std::int64_t>(), payload.at(field).get<double>())
                    .second &&
                matches;
        }
        for (const auto &[id, value] : expected)
            matches = actual.contains(id) && std::abs(actual.at(id) - value) < 1e-12 && matches;
        check(matches, label);
    };
    f.store->db().exec("UPDATE mixer_strip SET volume_db=CASE track_id WHEN 1 THEN -10 WHEN 2 THEN "
                       "-20 ELSE 0 END");
    auto [volume, origin] = capture({g::ScalarKind::TrackVolume, 2, {2, 1}, {-70, 6, -150}});
    const auto claims = volume->targetClaims(*origin);
    check(claims.size() == 2 && std::all_of(claims.begin(), claims.end(),
                                            [](const auto &item) {
                                                return item.kind == g::ClaimKind::ScalarEndpoint &&
                                                       item.endpoint == "mixer.setVolume";
                                            }),
          "relative selection claims every existing endpoint");
    values(*volume, *origin, -15, {{1, -5}, {2, -15}},
           "driver need not be first in canonical ID order");
    values(*volume, *origin, 6, {{1, 6}, {2, 6}}, "gain upper clipping is per target");
    values(*volume, *origin, -69, {{1, -59}, {2, -69}},
           "leaving clipping recomputes from original offsets");
    values(*volume, *origin, -70, {{1, -60}, {2, -150}}, "driver floor maps to stored silence");
    values(*volume, *origin, -20, {}, "unchanged raw origin emits no operations");
    auto [single, singleOrigin] = capture({g::ScalarKind::TrackVolume, 1, {2}, {-70, 6, -150}});
    values(*single, *singleOrigin, -5, {{1, -5}}, "unselected driver acts alone");
    f.store->db().exec("UPDATE mixer_strip SET volume_db=-150 WHERE track_id=1;"
                       "UPDATE mixer_strip SET volume_db=-70 WHERE track_id=2");
    auto [floor, floorOrigin] = capture({g::ScalarKind::TrackVolume, 1, {1, 2}, {-70, 6, -150}});
    values(*floor, *floorOrigin, -50, {{1, -50}},
           "driver can leave silence; other floored gain stays parked");
    values(*floor, *floorOrigin, -70, {},
           "return to floor restores exact distinct raw silence values");
    auto [rawFloor, rawFloorOrigin] =
        capture({g::ScalarKind::TrackVolume, 2, {1, 2}, {-70, 6, -150}});
    values(*rawFloor, *rawFloorOrigin, -70, {},
           "unchanged driver stored at display floor keeps its exact raw value");
    values(*rawFloor, *rawFloorOrigin, -50, {{2, -50}},
           "driver leaves its raw display floor without unparking a silent member");
    f.store->db().exec("UPDATE mixer_strip SET volume_db=CASE track_id WHEN 1 THEN -65 WHEN 2 THEN "
                       "-60 ELSE 0 END");
    auto [down, downOrigin] = capture({g::ScalarKind::TrackVolume, 2, {1, 2}, {-70, 6, -150}});
    values(*down, *downOrigin, -65, {{1, -150}, {2, -65}},
           "other gain entering floor maps to silence");
    values(*down, *downOrigin, -64, {{1, -69}, {2, -64}},
           "floored preview does not park an originally audible member");
    f.store->db().exec("UPDATE mixer_strip SET volume_db=0,pan=0 WHERE track_id IN (1,2)");
    auto [autoVol, autoVolOrigin] =
        capture({g::ScalarKind::TrackVolume, 1, {1, 2}, {-70, 6, -150}, {{1, -18.0}}});
    values(*autoVol, *autoVolOrigin, -17, {{1, -17}, {2, 1}},
           "automated driver offsets co-selected track by the drag delta, not the automation offset");
    values(*autoVol, *autoVolOrigin, -18, {{1, -18}},
           "returning to an automated driver start holds its sounding value without moving co-selected tracks");
    auto [autoPan, autoPanOrigin] =
        capture({g::ScalarKind::TrackPan, 1, {1, 2}, {-1, 1, {}}, {{1, -0.5}}});
    values(*autoPan, *autoPanOrigin, -0.4, {{1, -0.4}, {2, 0.1}},
           "automated pan driver shifts co-selected pan by the drag delta");

    f.store->db().exec(
        "UPDATE mixer_strip SET pan=CASE track_id WHEN 1 THEN 0.2 WHEN 2 THEN -0.3 ELSE 0 END;"
        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db,pan) "
        "VALUES(4,'track',2,'track',9,'send',-20,-0.3);"
        "UPDATE routing SET gain_db=-10,pan=0.2 WHERE id=3;"
        "UPDATE tracks SET kind='group' WHERE id=2");
    {
        auto masterDrive = g::scalarProducer({g::ScalarKind::GroupSummingDrive, 9});
        const auto masterOrigin = masterDrive->captureOrigin(*f.store, base);
        check(masterOrigin.status.ok() && masterOrigin.value,
              "single summing drive gesture captures when group_summing row is absent");
        if (masterOrigin.status.ok() && masterOrigin.value) {
            const auto moved = masterDrive->prepare(*f.store, base, *masterOrigin.value, g::ScalarInput(6));
            const auto zero = masterDrive->prepare(*f.store, base, *masterOrigin.value, g::ScalarInput(0));
            check(moved.status.ok() && moved.value.requests.size() == 1 &&
                      moved.value.requests.front().opType == "group.setSummingDrive" &&
                      moved.value.requests.front().payload.at("id").get<std::int64_t>() == 9 &&
                      moved.value.requests.front().payload.at("db").get<double>() == 6.0 &&
                      zero.status.ok() && zero.value.requests.empty(),
                  "absent group_summing row defaults to 0 dB for live scalar gestures");
        }
        auto [absentDrive, absentOrigin] =
            capture({g::ScalarKind::GroupSummingDrive, 2, {9, 2}, {-12, 24, {}}});
        values(*absentDrive, *absentOrigin, 6, {{2, 6}, {9, 6}},
               "absent group_summing rows default to 0 dB in relative summing drive gestures");
        values(*absentDrive, *absentOrigin, 0, {},
               "returning absent group_summing rows to 0 dB emits no operations");
        check(!g::scalarProducer({g::ScalarKind::GroupSummingDrive, 1})->captureOrigin(*f.store, base).status.ok(),
              "summing drive gesture refuses non-group audio tracks");
    }
    f.store->db().exec(
        "INSERT INTO group_summing(track_id,drive_db) VALUES(9,20);"
        "INSERT INTO group_summing(track_id,drive_db) VALUES(2,0)");
    for (const auto kind : {g::ScalarKind::TrackPan, g::ScalarKind::RoutingPan}) {
        const auto a = kind == g::ScalarKind::TrackPan ? 1 : 3;
        const auto b = kind == g::ScalarKind::TrackPan ? 2 : 4;
        auto [producer, before] = capture({kind, a, {b, a}, {-1, 1, {}}});
        values(*producer, *before, 1, {{a, 1}, {b, .5}},
               "relative pan native upper bound and offset");
        values(*producer, *before, -1, {{a, -1}, {b, -1}}, "relative pan lower saturation");
        values(*producer, *before, 0, {{a, 0}, {b, -.5}},
               "relative pan reverses without accumulated clipping");
    }
    for (const auto kind : {g::ScalarKind::TrackPanLeft, g::ScalarKind::TrackPanRight}) {
        auto [producer, before] = capture({kind, 1, {1, 2}, {-1, 1, {}}});
        values(*producer, *before, 0, {{1, 0}, {2, 0}},
               "absent split-pan rows use existing native defaults");
    }
    auto [send, sendOrigin] = capture({g::ScalarKind::RoutingGain, 3, {4, 3}, {-70, 6, -150}});
    values(*send, *sendOrigin, -5, {{3, -5}, {4, -15}},
           "relative send IDs address their captured routes");
    auto [input, inputOrigin] =
        capture({g::ScalarKind::TrackInputGain, 1, {2, 1}, {-70, 24, -150}});
    values(*input, *inputOrigin, 6, {{1, 6}, {2, 6}},
           "relative input-gain endpoints use existing operations");
    auto [drive, driveOrigin] =
        capture({g::ScalarKind::GroupSummingDrive, 2, {9, 2}, {-12, 24, {}}});
    values(*drive, *driveOrigin, 10, {{2, 10}, {9, 24}},
           "relative summing drive clamps at native ceiling");
    values(*drive, *driveOrigin, -12, {{2, -12}, {9, 8}},
           "summing drive reverses from original values");
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    for (const double invalid : {nan, std::numeric_limits<double>::infinity(), -71.0, 7.0})
        check(
            single->prepare(*f.store, base, *singleOrigin, g::RelativeScalarInput(invalid)).status.error == g::Error::InvalidInput,
            "invalid relative coordinate refuses before operations");
    check(!volume->prepare(*f.store, base, *origin, g::ScalarInput(0)).status.ok(),
          "wrong absolute input type refuses");
    for (const auto &selection : std::vector<g::RelativeScalarSelection>{
             {g::ScalarKind::TrackVolume, 1, {1, 1}, {-70, 6, -150}},
             {g::ScalarKind::TrackVolume, 1, {999}, {-70, 6, -150}},
             {g::ScalarKind::TrackVolume, 999, {}, {-70, 6, -150}},
             {g::ScalarKind::TrackVolume, 1, {}, {0, 0, {}}},
             {g::ScalarKind::TrackVolume, 1, {}, {nan, 6, {}}},
             {g::ScalarKind::TrackVolume, 1, {}, {-70, 6, -60}},
             {g::ScalarKind::TrackPan, 1, {}, {-2, 1, {}}},
             {g::ScalarKind::TrackPan, 1, {}, {-1, 1, -150}},
             {g::ScalarKind::GroupSummingDrive, 9, {}, {-12, 25, {}}},
             {g::ScalarKind::RoutingGain, 1, {}, {-70, 6, -150}}}) {
        auto invalid = g::relativeScalarProducer(selection);
        const auto rejected = invalid->captureOrigin(*f.store, base);
        check(!rejected.status.ok() && !rejected.value,
              "invalid relative selection/domain refuses capture");
    }
    f.store->db().exec("UPDATE routing SET dst_id=1 WHERE id=4");
    const auto stale = send->prepare(*f.store, base, *sendOrigin, g::RelativeScalarInput(-5));
    check(!stale.status.ok() && stale.value.requests.empty(),
          "one retargeted send refuses the entire proposal");
}

void relativeScalarAtomicFailure(Precision precision) {
    Fixture f(precision);
    auto gesture =
        f.begin(g::relativeScalarProducer({g::ScalarKind::TrackVolume, 1, {2, 1}, {-70, 6, -150}}));
    f.update(*gesture, std::make_unique<g::RelativeScalarInput>(-5),
             "seed grouped preview before testing the stable fader path");
    const auto verified = f.presentation->verifiedCaptures;
    f.update(*gesture, std::make_unique<g::RelativeScalarInput>(-10),
             "healthy grouped fader update before trigger");
    check(f.presentation->verifiedCaptures == verified + 1, "grouped fader used its verified committed image before the TEMP trigger");
    const auto head = OpJournal(*f.store).headSeq();
    const auto digest = digestProject(*f.store).text;
    const auto sequence = appliedSource(*f.store).sequence();
    f.store->db().exec(
        "CREATE TEMP TRIGGER fail_relative_second BEFORE UPDATE OF volume_db ON mixer_strip "
        "WHEN NEW.track_id=2 BEGIN SELECT RAISE(ABORT,'late relative member'); END");
    const auto refused = gesture->commit();
    check(!refused.status.ok() && (!refused.durable || !refused.durable->ok),
          "late second-member SQL failure refuses End");
    check(OpJournal(*f.store).headSeq() == head && digestProject(*f.store).text == digest &&
              appliedSource(*f.store).sequence() == sequence,
          "late member rolls back all values, journal and applied publication");
    f.store->db().exec("DROP TRIGGER fail_relative_second");
    const auto cancelled = gesture->cancel();
    check(cancelled.status.ok(), "failed grouped End can restore and release owner");
    f.sound(.25, .5, "failed relative batch restores current committed PCM");
}

void relativeScalarForeign(Precision precision) {
    Fixture f(precision);
    f.store->db().exec("ALTER TABLE mixer_strip ADD COLUMN future_control BLOB;"
                       "UPDATE mixer_strip SET future_control=X'00FF80' WHERE track_id=2");
    auto gesture =
        f.begin(g::relativeScalarProducer({g::ScalarKind::TrackVolume, 1, {2, 1}, {-70, 6, -150}}));
    g::Spec spec;
    spec.strategy = g::Strategy::LiveValues;
    const auto overlap =
        f.coordinator->begin(spec, g::scalarProducer({g::ScalarKind::TrackVolume, 2}));
    check(!overlap.status.ok() && !overlap.session,
          "selection owns the second member's endpoint too");
    f.update(*gesture, std::make_unique<g::RelativeScalarInput>(-10),
             "relative preview before unrelated commit");
    OpRequest foreign;
    foreign.opType = "mixer.setPan";
    foreign.payload = {{"id", 1}, {"pan", 1.0}};
    require(OpJournal(*f.store).commit(foreign).ok, "foreign pan during relative volume");
    check(f.coordinator->drain(701).status.ok(),
          "relative batch rebases over unrelated same-row control");
    f.sound(0, .5 * std::pow(10.0, -10.0 / 20.0),
            "relative gain composes with committed foreign pan");
    const auto committed = gesture->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok,
          "rebased relative batch commits once");
    check(History(*f.store).undo().ok, "one Undo of rebased relative selection");
    require(f.coordinator->drain(702).status.ok(), "drain rebased relative Undo");
    f.sound(0, .5, "relative Undo preserves foreign pan and restores both gains");
    check(f.store->db()
                      .execAndGet("SELECT hex(future_control) FROM mixer_strip WHERE track_id=2")
                      .getString() == "00FF80" &&
              f.store->db()
                      .execAndGet("SELECT typeof(future_control) FROM mixer_strip WHERE track_id=2")
                      .getString() == "blob",
          "group commit and Undo preserve opaque future row columns and SQL kinds");
}
void switches(Precision precision) {
    Fixture f(precision);
    auto activation = f.begin(g::trackSwitchProducer({g::TrackSwitchKind::Activation, 1, {1, 2}, false, false}));
    f.update(*activation, std::make_unique<g::TrackSwitchInput>(g::TrackSwitchValue::ToggleFromOrigin), "activation latch");
    f.sound(0, 0, "hold activation off");
    f.update(*activation, std::make_unique<g::TrackSwitchInput>(g::TrackSwitchValue::ToggleFromOrigin), "repeat absolute latch");
    f.sound(0, 0, "repeated latch stays off");
    check(f.view.current()->findTrack(1)->muted && f.view.current()->findTrack(2)->muted &&
          !f.view.committed()->findTrack(1)->muted && !f.view.current()->findTrack(9)->muted,
          "selected activation latch excludes Main and keeps committed truth");
    f.cancel(*activation, "cancel held activation"); f.sound(0.25, 0.5, "activation restores");
    auto solo = f.begin(g::trackSwitchProducer({g::TrackSwitchKind::Solo, 2, {2}, true, false}));
    f.update(*solo, std::make_unique<g::TrackSwitchInput>(g::TrackSwitchValue::On), "solo empty return");
    f.sound(0, 0, "exclusive solo preview changes native audibility");
    f.cancel(*solo, "cancel solo"); f.sound(0.25, 0.5, "solo restores source");
    f.clean("named bool endpoints");
}

void grooveAfterPreview(Precision precision, bool promote) {
    Fixture f(precision,true,false,64,false,false,nullptr,true);
    f.notes({125},"Main groove delays the original attack");
    auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume,1}));
    f.update(*volume,std::make_unique<g::ScalarInput>(-6),"volume over Main groove");
    OpRequest amount;
    amount.opType = "groove.setAmount";
    amount.payload = {{"amount",0.0}};
    const auto change = OpJournal(*f.store).commit(amount);
    require(change.ok,"manual amount during volume preview: "+change.error);
    require(f.coordinator->drain(100).status.ok(),"adopt groove change during gesture");
    if (promote) require(volume->commit().status.ok(),"promote mixer gesture");
    else f.cancel(*volume,"cancel mixer preview after the groove override");
    check(f.session.overriddenLanes().contains(8),"Main groove remains overridden");
    f.notes({100},"promoted gesture uses manual groove");
    OpRequest mute;
    mute.opType = "chain.setMute";
    mute.payload = {{"id",13},{"muted",true}};
    require(OpJournal(*f.store).commit(mute).ok && f.session.refresh(*f.store),"refresh only the rack switch");
    f.view.refresh(*f.store);
    OpRequest insert;
    insert.opType = "note.insert";
    insert.payload = {{"clip",4},{"note",43},{"start",120120},{"dur",12012},{"key",65},{"vel",90}};
    const auto edit = f.view.prepareLocalEdit(*f.store,insert);
    require(edit && OpJournal(*f.store).commit(insert).ok && f.view.applyLocalEdit(*f.store,*edit),
            "insert a note after releasing the fader");
    require(f.session.refreshLocalEdit(*f.store,f.view).value_or(false),"use local MIDI refresh");
    f.notes({100,500},"local MIDI edit preserves the promoted groove override");

    auto delay = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 1}), g::Strategy::Structural);
    f.update(*delay, std::make_unique<g::ScalarInput>(-21), "Track Delay preview over manual groove");
    require(f.session.setDelayCompensation(false), "rebuild the grooved clip while suspending Track Delay");
    f.cancel(*delay, "cancel the delay after rebuilding the grooved clip");
    check(!f.session.graph().currentGraph()->delayCompensation() && f.session.overriddenLanes().contains(8),
          "cancelling a delay keeps both the new compensation setting and the manual groove");
    f.notes({100,500},"cancel graph keeps both attacks at the manually overridden timing");
}

void foreignAndCommit(Precision precision) {
    Fixture f(precision);
    auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*volume, std::make_unique<g::ScalarInput>(-20), "foreign-base volume");
    OpRequest foreign; foreign.opType = "mixer.setPan"; foreign.payload = {{"id", 1}, {"pan", 1.0}};
    const auto committed = OpJournal(*f.store).commit(foreign);
    require(committed.ok, "unrelated committed pan: " + committed.error);
    const auto drain = f.coordinator->drain(100);
    check(drain.status.ok(), "foreign committed base can reapply absolute intent");
    f.sound(0, 0.05, "foreign pan and reapplied volume compose");
    check(f.view.committed()->findTrack(1)->pan == 1.0f && f.view.current()->findTrack(1)->volumeDb == -20.0f,
          "foreign current base and old absolute intent remain separate");
    f.cancel(*volume, "cancel after foreign commit");
    f.sound(0, 0.5, "cancel restores current committed pan, not origin snapshot");
    auto committedVolume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*committedVolume, std::make_unique<g::ScalarInput>(-20), "durable preview");
    const auto before = OpJournal(*f.store).count();
    const auto result = committedVolume->commit();
    check(result.status.ok() && result.durable && result.durable->ok && committedVolume->state() == g::State::Committed,
          "real preview promotes one durable commit");
    check(OpJournal(*f.store).count() == before + 1 && f.view.committed()->findTrack(1)->volumeDb == -20.0f,
          "promoted view and one final operation agree");
    const auto repeat = committedVolume->commit();
    check(!repeat.status.ok() && OpJournal(*f.store).count() == before + 1, "durable gesture cannot append twice");
    f.sound(0, 0.05, "promoted native playback");
    check(History(*f.store).undo().ok, "committed gesture releases navigation lease");
    f.coordinator->drain(101); f.sound(0, 0.5, "Undo restores actual pre-commit base");
    f.clean("foreign and durable base");
}

void structure(Precision precision) {
    Fixture f(precision, true);
    const auto digest = digestProject(*f.store).text;
    const auto prepared = f.probe->prepares;
    f.notes({100}, "committed unlooped clip at 120 BPM");
    auto loop = f.begin(g::clipLoopProducer(4), g::Strategy::Structural);
    f.update(*loop, std::make_unique<g::ClipLoopInput>(true, 0, 48048), "native clip-loop preview");
    f.notes({100, 300, 500}, "preview loop wraps on owned native timeline");
    check(f.store->db().execAndGet("SELECT loop_enabled FROM clips WHERE id=4").getInt() == 0,
          "native loop playback cannot leak scratch SQL");
    f.cancel(*loop, "cancel structural clip"); f.notes({100}, "fresh restored timeline");
    auto tempo = f.begin(g::tempoProducer(0), g::Strategy::Structural);
    f.update(*tempo, std::make_unique<g::TempoInput>(60), "tempo preview");
    f.notes({200}, "native MIDI follows preview tempo");
    check(f.view.current()->tempo->bpmAt(0) == 60 && f.view.committed()->tempo->bpmAt(0) == 120,
          "tempo preview is visible without replacing committed map");
    f.cancel(*tempo, "cancel tempo"); f.notes({100}, "tempo current-base restoration");
    check(digestProject(*f.store).text == digest && f.store->db().execAndGet("SELECT id FROM tempo_map").getInt64() == 37 &&
          f.store->db().execAndGet("SELECT tension FROM tempo_map").getDouble() == 0.25,
          "structural previews preserve full sparse tempo row and material bytes");
    check(f.probe->prepares == prepared, "structural compatible reused device is never prepared under active playback");
    auto durableTempo = f.begin(g::tempoProducer(0), g::Strategy::Structural);
    f.update(*durableTempo, std::make_unique<g::TempoInput>(60), "durable structural tempo");
    const auto durable = durableTempo->commit();
    check(durable.status.ok() && durable.durable && durable.durable->ok,
          "structural generation promotes its matching committed material");
    f.notes({200}, "promoted tempo still plays its accepted timeline");
    check(History(*f.store).undo().ok, "promoted structural owner releases History lease");
    check(f.coordinator->drain(500).status.ok(), "owner drain adopts structural Undo after preview owner completed");
    f.notes({100}, "owner drain replaces promoted tempo with actual committed Undo timeline");
    // A subsequent gesture must adopt current committed material before it can
    // establish its own preview, even though the previous owner has completed.
    auto later = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*later, std::make_unique<g::ScalarInput>(-20), "new scalar after structural Undo");
    f.notes({100}, "new owner adopts actual undone tempo instead of stale promoted generation");
    f.cancel(*later, "cancel new scalar after structural Undo");
    require(f.session.refresh(*f.store), "ordinary refresh after structural ownership completes");
    f.view.refresh(*f.store, f.session.overriddenLanes());
    for (int n = 0; n < 4; ++n) {
        f.session.tick(2000 + n); f.notes({100}, "ordinary generation owns valid native timing after preview retirement");
    }
    f.clean("structural native gate");
}

void hardwareThroughStructure(Precision precision) {
    OpRequest route;
    route.opType = "routing.connect";
    route.payload = {{"id", 4}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "hw_out"},
                     {"dst", 0}, {"kind", "main"}, {"midiPort", "out:fixture"}, {"midiChannel", 7}};
    Fixture f(precision, true, false, 64, false, false, &route);
    require(History(*f.store).redo().ok && f.coordinator->drain(0).status.ok(),
            "adopt the replayed hardware MIDI route from a legacy song");

    struct Hardware {
        std::int64_t onset = -1;
        int notes = 0;
        int resets = 0;
    } seen;
    const MidiHardwareSink sink{&seen,
        [](void* context, std::uint64_t port, std::int64_t track, std::int64_t sample, std::uint32_t word) noexcept {
            auto& result = *static_cast<Hardware*>(context);
            if (port == midiPortKey("out:fixture") && track == 1 && word == 0x20963c64u) {
                result.onset = sample;
                ++result.notes;
            }
        },
        [](void* context) noexcept { ++static_cast<Hardware*>(context)->resets; }};
    const auto play = [&](std::int64_t expected, const char* label) {
        seen.notes = 0;
        const auto start = f.clock;
        f.session.transport().locate(0);
        for (int block = 0; block < 8; ++block)
            f.block(0, 0, false, {}, &sink);
        check(seen.notes == 1 && seen.onset == start + expected && f.probe->notes == 0, label);
    };
    play(100, "committed hardware MIDI plays before the local instrument");
    const auto resets = seen.resets;
    auto tempo = f.begin(g::tempoProducer(0), g::Strategy::Structural);
    f.update(*tempo, std::make_unique<g::TempoInput>(60), "hardware MIDI tempo preview");
    play(200, "hardware MIDI follows the structural preview");
    const auto kept = tempo->commit();
    check(kept.status.ok() && kept.durable && kept.durable->ok, "hardware MIDI tempo preview promotes");
    play(200, "hardware MIDI survives promotion to committed playback");
    const auto* readers = f.session.midiClips();
    auto delay = f.begin(g::scalarProducer({g::ScalarKind::TrackDelay, 2}), g::Strategy::Structural);
    f.update(*delay, std::make_unique<g::ScalarInput>(7), "compatible hardware MIDI delay preview");
    check(f.session.midiClips() == readers, "a compatible preview retains the hardware MIDI reader");
    f.cancel(*delay, "restore hardware MIDI reader after preview");
    play(200, "hardware MIDI survives restoring the retained reader");
    check(seen.resets == resets, "unchanged hardware routing does not reset held hardware voices");
}

void automationPreview(Precision precision) {
    Fixture f(precision, false, true);
    const auto digest = digestProject(*f.store).text;
    const auto prepared = f.probe->prepares, sourcePrepared = f.source.prepares;
    f.sound(0.25, 0.5, "committed native automation");
    auto edit = f.begin(g::automationMoveProducer(8, 6, std::nullopt, {UINT64_MAX - 7}), g::Strategy::Structural);
    f.update(*edit, std::make_unique<g::AutomationMoveInput>(std::vector<g::AutomationPointPosition>{{UINT64_MAX - 7, 0, -150}}),
             "native automation edit preview");
    f.sound(0, 0, "preview automation changes native strip");
    const auto* lane = f.view.current()->findAutomationLane(6);
    check(lane && lane->envelopes.size() == 1 && lane->envelopes.front()->points.size() == 1 &&
          lane->envelopes.front()->points.front().id == UINT64_MAX - 7 && lane->envelopes.front()->points.front().value == -150,
          "view carries complete full-width point identity and preview value");
    f.cancel(*edit, "cancel automation edit"); f.sound(0.25, 0.5, "restored automation is played");
    check(digestProject(*f.store).text == digest, "automation preview restores literal AAUT storage");
    check(f.probe->prepares == prepared && f.source.prepares == sourcePrepared,
          "automation program replacement does not reprepare live devices or sources");
    auto manual = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*manual, std::make_unique<g::ScalarInput>(-20), "manual preview over automated volume");
    f.sound(0.025, 0.05, "manual preview temporarily suspends automated volume");
    f.cancel(*manual, "cancel manual volume over automation");
    check(!f.session.automationOverridden() && !f.view.current()->findAutomationLane(6)->overridden,
          "cancelled manual preview leaves no permanent automation override");
    f.sound(0.25, 0.5, "cancel resumes actual automated value");
    manual = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*manual, std::make_unique<g::ScalarInput>(-20), "committed manual override preview");
    const auto committed = manual->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok,
          "manual value over automation commits once");
    require(f.session.refresh(*f.store), "ordinary refresh after committed automation override");
    f.view.refresh(*f.store, f.session.overriddenLanes());
    check(f.session.automationOverridden() && f.session.overriddenLanes().contains(6) &&
          f.view.current()->findAutomationLane(6)->overridden,
          "committed manual override and displayed lane flag survive ordinary refresh");
    for (int n = 0; n < 4; ++n) {
        f.session.tick(3000 + n); f.sound(0.025, 0.05, "ordinary generation retains manual override controls and owners");
    }
    check(f.session.reenableAutomation(), "explicitly resume committed automation");
    f.view.refresh(*f.store, f.session.overriddenLanes());
    f.sound(0.25, 0.5, "explicit re-enable resumes volume automation");
    OpRequest foreign; foreign.opType = "mixer.setVolume"; foreign.payload = {{"id", 1}, {"db", -40.0}};
    require(OpJournal(*f.store).commit(foreign).ok, "foreign committed manual volume");
    check(f.coordinator->drain(4000).status.ok(), "foreign manual receipt adopts automation override");
    require(f.session.refresh(*f.store), "ordinary refresh after foreign manual value");
    f.view.refresh(*f.store, f.session.overriddenLanes());
    check(f.session.overriddenLanes().contains(6) && f.view.current()->findAutomationLane(6)->overridden,
          "foreign committed manual edit preserves existing automation override semantics");
    f.sound(0.0025, 0.005, "foreign manual override remains audible after ordinary refresh");
    // Crossing the saved baseline mid-drag must keep the automated lane suspended.
    OpRequest resetSaved; resetSaved.opType = "mixer.setVolume"; resetSaved.payload = {{"id", 1}, {"db", 0.0}};
    require(OpJournal(*f.store).commit(resetSaved).ok, "restore track 1 saved volume to 0 dB");
    const auto quietLane = automation::writePoints(8, 6, nullptr,
        Payload::array({Payload{{"id", UINT64_MAX - 7}, {"time", 0}, {"value", -20.0}, {"curve", 0}, {"tension", 0.0}}}));
    require(OpJournal(*f.store).commit(quietLane).ok && f.coordinator->drain(4100).status.ok(),
            "automate track 1 volume to -20 dB while saved baseline is 0 dB");
    check(f.session.reenableAutomation(), "re-enable -20 dB volume automation before crossing saved baseline");
    require(f.session.refresh(*f.store), "refresh -20 dB volume automation");
    f.view.refresh(*f.store, f.session.overriddenLanes());
    f.sound(0.025, 0.05, "automated -20 dB is heard before crossing saved baseline");
    auto crossing = f.begin(g::relativeScalarProducer({g::ScalarKind::TrackVolume, 1, {}, {-70, 6, -150}, {{1, -20.0}}}));
    f.update(*crossing, std::make_unique<g::RelativeScalarInput>(-10.0), "drag away from -20 dB");
    f.update(*crossing, std::make_unique<g::RelativeScalarInput>(0.0), "cross saved 0 dB baseline mid-drag");
    check(f.view.current()->findAutomationLane(6)->overridden,
          "crossing the saved baseline mid-drag keeps the automated lane suspended in the preview snapshot");
    f.sound(0.25, 0.5, "holding the saved 0 dB baseline mid-drag keeps live audio at 0 dB instead of dropping to -20 dB");
    f.cancel(*crossing, "cancel saved-baseline crossing drag");
    f.sound(0.025, 0.05, "cancelling resumes -20 dB automation");
    f.clean("automation native gate");
}
void retainedRefusal(Precision precision) {
    Fixture f(precision);
    auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*volume, std::make_unique<g::ScalarInput>(-20), "refusal fixture preview");
    const auto head = OpJournal(*f.store).headSeq();
    const auto count = OpJournal(*f.store).count();
    f.store->db().exec("CREATE TRIGGER reject_preview_commit BEFORE UPDATE OF volume_db ON mixer_strip BEGIN SELECT RAISE(ABORT,'native gesture refusal'); END");
    const auto refused = volume->commit();
    check(!refused.status.ok() && (!refused.durable || !refused.durable->ok) &&
          OpJournal(*f.store).headSeq() == head && OpJournal(*f.store).count() == count,
          "native gesture retains ownership after a real transactional refusal");
    check(!History(*f.store).undo().ok && !f.store->close() &&
          !f.store->saveAs(f.directory.path() / "blocked.adi").ok,
          "refused native gesture fences History, explicit close and Save As");
    f.sound(0.025, 0.05, "same-base failed commit preserves accepted native preview");
    f.store->db().exec("DROP TRIGGER reject_preview_commit");
    check(volume->reapply().status.ok(), "retained native input can explicitly reprepare");
    const auto committed = volume->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok && OpJournal(*f.store).count() == count + 1,
          "explicit native retry commits once");
    f.sound(0.025, 0.05, "native retry retains accepted sound");
    f.clean("native retained refusal");
}

void nativeMaterialGuard(Precision precision) {
    Fixture f(precision);
    f.sound(0.25, 0.5, "native material guard baseline");
    auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*volume, std::make_unique<g::ScalarInput>(-10), "seed a stable fader revision");
    const auto head = OpJournal(*f.store).headSeq();
    const auto sequence = appliedSource(*f.store).sequence();
    const auto publications = f.presentation->publications;
    const auto verified = f.presentation->verifiedCaptures;
    bool changed = false;
    f.presentation->afterPrepare = [&] {
        f.store->db().exec("UPDATE tempo_map SET bpm=90 WHERE id=37");
        changed = true;
    };
    const auto result = volume->update(std::make_unique<g::ScalarInput>(-20));
    f.presentation->afterPrepare = {};
    check(f.presentation->verifiedCaptures == verified + 1, "same-head write interrupts a fader update using a verified image");
    check(changed && result.status.error == g::Error::StaleBase && !result.preview,
          "real native captured image refuses unrelated same-head tempo change after preparation");
    check(f.presentation->publications == publications,
          "native full-material guard prevents stale scalar publication");
    check(OpJournal(*f.store).headSeq() == head && appliedSource(*f.store).sequence() == sequence &&
          f.store->db().execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=1").getDouble() == 0 &&
          f.store->db().execAndGet("SELECT bpm FROM tempo_map WHERE id=37").getDouble() == 90,
          "native guard preserves direct foreign tempo with unchanged scalar material and source head");
    check(f.view.current()->findTrack(1)->volumeDb == 0,
          "refused native image leaves committed volume visible");
    f.sound(0.25, 0.5, "refused unrelated-material preview never becomes audible");
    f.cancel(*volume, "cancel native same-head material refusal");
    f.clean("native automatic material guard");
}

// walk-A A20: a Mixer View fader drag held while playing. Each idle drain re-read the whole presentation
// image (every material table, the samples' and plug-ins' state) to re-check a preview nothing had
// touched, twice in every 20 ms tick of the message thread; a full project's image outlasted the tick and
// the window stopped taking input. An unwritten Store is re-checked by its change counters; a write still
// re-checks the image.
void idleDrainReadsNoImage(Precision precision) {
    Fixture f(precision);
    auto volume = f.begin(g::relativeScalarProducer({g::ScalarKind::TrackVolume, 1, {}, {-70, 6, -150}}));
    f.update(*volume, std::make_unique<g::RelativeScalarInput>(-20), "A20 held drag");
    auto* database = f.store->db().getHandle();
    unsigned images = 0;
    sqlite3_trace_v2(database, SQLITE_TRACE_STMT, [](unsigned, void* context, void*, void* text) -> int {
        // The image's table walk (gesture_preview.cpp, readTables).
        if (text && std::strstr(static_cast<const char*>(text), "UNION SELECT name FROM sqlite_temp_master"))
            ++*static_cast<unsigned*>(context);
        return 0;
    }, &images);
    bool drained = true;
    for (int n = 0; n < 200; ++n) {
        drained = drained && f.coordinator->drain(2000 + n).status.ok();
        f.session.tick(2000 + n); // drains the same coordinator again, as the application's tick does
        f.block(0, 0, false, "A20 playing");
    }
    check(drained && volume->state() == g::State::Previewed, "A20: idle drains keep the held preview");
    check(images == 0, "A20: an idle drain reads no presentation image (read " + std::to_string(images) + " in 200 ticks)");
    f.sound(0.025, 0.05, "A20: the held drag is still heard");
    OpRequest stop; stop.opType = "transport.stop"; stop.payload = Payload::object();
    check(OpJournal(*f.store).commit(stop).ok, "A20: Stop commits while the drag is held");
    check(f.coordinator->drain(2300).status.ok() && volume->state() == g::State::Previewed,
          "A20: the drain after Stop keeps the preview");
    // A write outside the journal still re-checks the whole image, and the preview is taken again.
    images = 0;
    f.store->db().exec("UPDATE tempo_map SET bpm=90 WHERE id=37");
    (void)f.coordinator->drain(2301);
    check(images > 0, "A20: a write re-checks the presentation image");
    for (int n = 0; n < 3 && volume->state() != g::State::Previewed; ++n) (void)f.coordinator->drain(2302 + n);
    sqlite3_trace_v2(database, 0, nullptr, nullptr);
    check(volume->state() == g::State::Previewed, "A20: the preview is taken again over the written Store");
    const auto committed = volume->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok && !committed.semanticNoOp,
          "A20: the drag commits when the mouse lets go: " + committed.status.message);
    check(f.coordinator->drain(2310).status.ok() &&
              f.store->db().execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=1").getDouble() == -20,
          "A20: the committed volume is written");
}

void endpointLifetimes() {
    test::TempDirectory directory{"gesture_playback", "endpoints"};
    StoreError error{}; auto store = Store::createEmpty(directory.path() / "project.adi", error);
    require(static_cast<bool>(store), "create endpoint fixture");
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main');"
                    "INSERT INTO mixer_strip(track_id) VALUES(1),(9)");
    Source source;
    auto session = std::make_unique<engine::Session>();
    session->setSourcesFor([&](std::int64_t id) { return id == 1 ? std::vector<Node*>{&source} : std::vector<Node*>{}; });
    require(session->load(*store, {}, {2, 48000, 64}), "load endpoint fixture");
    auto view = std::make_unique<ProjectView>(); view->refresh(*store);
    const auto sessionEndpoint = session->endpoint();
    const auto viewEndpoint = view->endpoint();
    auto presentation = std::make_shared<g::EnginePresentation>(*view, *session);
    auto coordinator = g::Coordinator::attach(*store, presentation);
    require(coordinator.status.ok() && coordinator.value, "attach endpoint fixture");
    g::Spec spec; spec.strategy = g::Strategy::LiveValues;
    auto begun = coordinator.value->begin(spec, g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    require(begun.status.ok() && begun.session, "begin endpoint fixture");
    check(begun.session->update(std::make_unique<g::ScalarInput>(-20)).status.ok(), "preview with two live endpoints");
    view.reset();
    check(viewEndpoint && viewEndpoint->get() == nullptr && sessionEndpoint->get() == session.get(),
          "ProjectView destructor revokes retained endpoint without destroying Session");
    const auto stale = begun.session->update(std::make_unique<g::ScalarInput>(-10));
    check(!stale.status.ok(), "dead view endpoint refuses new native presentation");
    session.reset();
    check(sessionEndpoint->get() == nullptr, "Session destructor revokes endpoint before retained presentation is retried");
    const auto cancelled = begun.session->cancel();
    check(cancelled.presentation.state == g::PresentationState::Detached || cancelled.presentation.state == g::PresentationState::Current,
          "retained gesture can finish cleanup after both concrete endpoints expire");
    begun.session.reset();
    coordinator.value->retryRestorations(100);
    check(OpJournal(*store).count() == 0 && store->db().execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=1").getDouble() == 0,
          "endpoint loss never commits a stale preview or dereferences dead runtime");
}

void referenceAndCue(Precision precision) {
    Fixture f(precision);
    f.store->db().exec("ALTER TABLE tracks ADD COLUMN role TEXT; UPDATE tracks SET role='reference' WHERE id=1");
    auto setting = [&](const char* type, Payload payload) {
        OpRequest request; request.opType = type; request.payload = std::move(payload);
        require(OpJournal(*f.store).commit(request).ok, "commit native monitor fixture setting");
    };
    setting("cue.setReference", {{"on", true}, {"id", 1}});
    require(f.session.refresh(*f.store), "refresh reference scene"); f.view.refresh(*f.store);
    f.sound(0.25, 0.5, "exclusive reference baseline");
    auto gain = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*gain, std::make_unique<g::ScalarInput>(-20), "reference gain preview");
    f.sound(0.025, 0.05, "exclusive reference uses preview gain");
    f.cancel(*gain, "cancel reference gain"); f.sound(0.25, 0.5, "reference current-base restoration");
    require(f.session.refresh(*f.store), "ordinary refresh after cancelled reference preview");
    for (int n = 0; n < 4; ++n) {
        f.session.tick(5000 + n); f.sound(0.25, 0.5, "reference controls outlive retired preview image");
    }
    auto pan = f.begin(g::scalarProducer({g::ScalarKind::TrackPan, 1}));
    f.update(*pan, std::make_unique<g::ScalarInput>(1), "reference pan preview");
    f.sound(0, 0.5, "exclusive reference uses preview pan");
    f.cancel(*pan, "cancel reference pan");
    gain = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*gain, std::make_unique<g::ScalarInput>(-20), "committed reference gain preview");
    const auto referenceCommit = gain->commit();
    check(referenceCommit.status.ok() && referenceCommit.durable && referenceCommit.durable->ok,
          "reference preview promotes its actual committed gain");
    require(f.session.refresh(*f.store), "ordinary refresh after committed reference preview");
    for (int n = 0; n < 4; ++n) {
        f.session.tick(6000 + n); f.sound(0.025, 0.05, "reference committed controls survive retirement and collection");
    }
    setting("cue.setReference", {{"on", false}});
    require(f.session.refresh(*f.store), "refresh inactive reference"); f.view.refresh(*f.store);
    f.sound(0, 0, "designated reference is excluded from ordinary Main");
    f.store->db().exec("UPDATE tracks SET role=NULL");
    setting("cue.setReference", {{"on", false}, {"id", 0}});
    setting("cue.setMode", {{"on", true}}); setting("cue.setOutput", {{"first", 2}});
    setting("cue.setTrack", {{"id", 1}, {"on", true}});
    require(f.session.refresh(*f.store), "refresh cue PFL scene"); f.view.refresh(*f.store);
    auto muted = f.begin(g::trackSwitchProducer({g::TrackSwitchKind::Activation, 1, {1}, false, false}));
    f.update(*muted, std::make_unique<g::TrackSwitchInput>(g::TrackSwitchValue::Off), "cue source activation off");
    auto quiet = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*quiet, std::make_unique<g::ScalarInput>(-150), "cue source fader down");
    bool independent = false;
    for (int block = 0; block < 10; ++block) {
        std::array<std::array<float,64>,4> narrow{}; std::array<std::array<double,64>,4> wide{};
        std::array<float*,4> outputs{}; std::array<double*,4> outputs64{};
        for (std::size_t c = 0; c < 4; ++c) { outputs[c] = narrow[c].data(); outputs64[c] = wide[c].data(); }
        AudioIo io; io.out = outputs.data(); io.numOut = 4; io.frames = 64;
        if (precision == Precision::Float64) io.out64 = outputs64.data();
        f.session.process(io);
        if (block == 9) {
            independent = true;
            for (std::size_t n = 0; n < 64; ++n) {
                const auto at = [&](std::size_t c) { return precision == Precision::Float64 ? wide[c][n] : static_cast<double>(narrow[c][n]); };
                independent = independent && at(0) == 0 && at(1) == 0 && at(2) == 0.25 && at(3) == 0.5;
            }
        }
    }
    check(independent, "Cue PFL remains independent of preview source mute and fader in both native widths");
    f.cancel(*quiet, "cancel cue fader"); f.cancel(*muted, "cancel cue mute");
    f.clean("reference and cue native gate");
}

void readOnlyInspection() {
    test::TempDirectory directory{"gesture_playback", "readonly"};
    StoreError error{};
    auto store = Store::createEmpty(directory.path() / "project.adi", error);
    require(static_cast<bool>(store), "create read-only inspection fixture");
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main');"
                    "INSERT INTO mixer_strip(track_id,pan_law) VALUES(1,2),(9,2);"
                    "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES(1,'track',1,'track',9,'main',0)");
    store.reset();
    store = Store::open(directory.path() / "project.adi", error, true);
    require(store && store->readOnly(), "open inspection fixture read-only");
    const auto changes = sqlite3_total_changes64(store->db().getHandle());
    ProjectView view;
    bool inspected = false;
    std::string inspectionError;
    try { view.refresh(*store); inspected = true; }
    catch (const std::exception& exception) { inspectionError = exception.what(); }
    check(inspected && view.current() && view.current() == view.committed() && view.current()->findTrack(1),
          "read-only ProjectView refresh exposes committed tracks without editable endpoint registration: " + inspectionError);
    Source source;
    engine::Session session;
    session.graph().setFadeFrames(0);
    session.setSourcesFor([&](std::int64_t id) { return id == 1 ? std::vector<Node*>{&source} : std::vector<Node*>{}; });
    const bool loaded = session.load(*store, {}, {2, 48000, 64});
    check(loaded, "read-only native Session loads without an editable gesture endpoint: " + session.error());
    if (loaded) {
        check(session.refresh(*store), "read-only Session refresh remains available for render and freeze inspection");
        std::array<float, 64> left{}, right{};
        float* outputs[]{left.data(), right.data()};
        AudioIo io; io.out = outputs; io.numOut = 2; io.frames = 64;
        for (int block = 0; block < 9; ++block) session.process(io);
        check(std::all_of(left.begin(), left.end(), [](float value) { return value == 0.25f; }) &&
              std::all_of(right.begin(), right.end(), [](float value) { return value == 0.5f; }),
              "read-only inspection still renders the actual native source PCM");
    }
    const auto attached = g::Coordinator::attach(*store, std::make_shared<g::EnginePresentation>(view, session));
    check(!attached.status.ok() && !attached.value && attached.status.error == g::Error::Closed &&
              attached.status.message.find("read-only") != std::string::npos,
          "read-only inspection cannot acquire a coordinator or begin an editable gesture");
    check(sqlite3_total_changes64(store->db().getHandle()) == changes && OpJournal(*store).count() == 0,
          "read-only view, playback and refused gesture admission write no SQL or journal records");
}

void largeBlockPreview(Precision precision) {
    Fixture f(precision, false, true, 1024);
    for (int n = 0; n < 2; ++n) f.large(0, 0, false, "committed at the device block size");
    f.large(0.25, 0.5, true, "committed at the device block size");
    auto edit = f.begin(g::automationMoveProducer(8, 6, std::nullopt, {UINT64_MAX - 7}), g::Strategy::Structural);
    f.update(*edit, std::make_unique<g::AutomationMoveInput>(std::vector<g::AutomationPointPosition>{{UINT64_MAX - 7, 0, -150}}),
             "structural preview at the device block size");
    { auto block = f.session.beginRender(); check(block.maxFrames() == 1024, "preview generation carries the Session's block limit"); }
    for (int n = 0; n < 2; ++n) f.large(0, 0, false, "preview at the device block size");
    f.large(0, 0, true, "preview renders above the default 512-frame limit");
    f.cancel(*edit, "cancel at the device block size");
    { auto block = f.session.beginRender(); check(block.maxFrames() == 1024, "restored generation carries the Session's block limit"); }
    for (int n = 0; n < 2; ++n) f.large(0, 0, false, "restored at the device block size");
    f.large(0.25, 0.5, true, "cancel keeps rendering above the default 512-frame limit");
}

void firstScalarOverAutomation(Precision precision) {
    Fixture f(precision, false, true);
    f.sound(0.25, 0.5, "automated volume on its ordinary generation");
    auto manual = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*manual, std::make_unique<g::ScalarInput>(-20), "first scalar preview over automation");
    f.sound(0.025, 0.05, "a scalar overlay suspends the lane on an ordinary generation");
    f.cancel(*manual, "cancel the first scalar preview");
    f.sound(0.25, 0.5, "the lane resumes after the first scalar preview");
}

void pedalAcrossPreview(Precision precision) {
    Fixture f(precision, true, true, 64, true);
    for (int n = 0; n < 8; ++n) f.block(0, 0, false, "pedal held before preview");
    const auto ups = f.probe->pedalUps, downs = f.probe->pedalDowns;
    check(downs == 1 && ups == 0, "the held pedal reached the instrument once");
    auto edit = f.begin(g::automationMoveProducer(8, 6, std::nullopt, {UINT64_MAX - 7}), g::Strategy::Structural);
    f.update(*edit, std::make_unique<g::AutomationMoveInput>(std::vector<g::AutomationPointPosition>{{UINT64_MAX - 7, 0, -150}}),
             "structural preview under a held pedal");
    for (int n = 0; n < 8; ++n) f.block(0, 0, false, "pedal held through preview");
    f.cancel(*edit, "cancel under a held pedal");
    for (int n = 0; n < 8; ++n) f.block(0, 0, false, "pedal held after cancel");
    require(f.session.refresh(*f.store), "ordinary refresh under a held pedal");
    for (int n = 0; n < 8; ++n) f.block(0, 0, false, "pedal held after refresh");
    check(f.probe->pedalUps == ups && f.probe->pedalDowns == downs,
          "preview, cancel and refresh keep the controller route: no pedal release or re-chase");
}

void linkAcrossGesture(Precision precision) {
    Fixture f(precision, false, true);
    const auto external = [&] { auto block = f.session.beginRender(); return block.externalTempoBpm(); };
    require(f.session.setExternalTempo(*f.store, 240.0), "prepare external tempo: " + f.session.error());
    check(external() == 240.0, "ordinary generation follows external tempo");
    auto manual = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*manual, std::make_unique<g::ScalarInput>(-20), "scalar preview under external tempo");
    check(!f.session.setExternalTempo(*f.store, 140.0) && external() == 240.0,
          "external tempo reset refuses during a gesture and changes nothing");
    check(!f.session.setExternalTempoAt(*f.store, 140.0, textproj::kPPQ) && external() == 240.0,
          "performed tempo refuses during a gesture and changes nothing");
    f.sound(0.025, 0.05, "refused tempo leaves the scalar preview audible");
    f.cancel(*manual, "cancel scalar under external tempo");
    check(f.session.setExternalTempo(*f.store, 140.0) && external() == 140.0, "a refused tempo succeeds once the gesture ends");
    auto edit = f.begin(g::automationMoveProducer(8, 6, std::nullopt, {UINT64_MAX - 7}), g::Strategy::Structural);
    f.update(*edit, std::make_unique<g::AutomationMoveInput>(std::vector<g::AutomationPointPosition>{{UINT64_MAX - 7, 0, -150}}),
             "structural preview under external tempo");
    {
        auto block = f.session.beginRender();
        check(block.externalTempoBpm() == 140.0 && block.constantExternalTempo() && block.maxFrames() == 64,
              "a preview generation stays a Link generation");
        check(block.sourcesReady(f.session.transport(), 64), "a preview generation can admit a pending Link launch");
    }
    f.cancel(*edit, "cancel structural under external tempo");
    check(external() == 140.0, "a restored generation stays a Link generation");
}

void performedTempoAcrossGesture(Precision precision) {
    constexpr auto ppq = textproj::kPPQ;
    Fixture f(precision, false, true);
    const auto bpm = [&](std::int64_t tick) { auto block = f.session.beginRender(); return block.bpmAtTick(tick); };
    const auto preview = [&](const std::string& label) {
        auto edit = f.begin(g::automationMoveProducer(8, 6, std::nullopt, {UINT64_MAX - 7}), g::Strategy::Structural);
        f.update(*edit, std::make_unique<g::AutomationMoveInput>(std::vector<g::AutomationPointPosition>{{UINT64_MAX - 7, 0, -150}}), label);
        return edit;
    };
    require(f.session.setExternalTempoAt(*f.store, 240.0, ppq / 2), "perform a tempo boundary: " + f.session.error());
    check(bpm(0) == 120 && bpm(ppq) == 240, "the performed boundary is playing");
    auto edit = preview("structural preview over performed history");
    check(bpm(0) == 120 && bpm(ppq) == 240, "a preview keeps performed history");
    f.cancel(*edit, "cancel over performed history");
    check(bpm(0) == 120 && bpm(ppq) == 240, "a restored generation keeps performed history");
    auto manual = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
    f.update(*manual, std::make_unique<g::ScalarInput>(-20), "scalar preview over performed history");
    const auto committed = manual->commit();
    check(committed.status.ok() && committed.durable && committed.durable->ok, "a scalar commits over performed history");
    require(f.session.setExternalTempoAt(*f.store, 200.0, 2 * ppq), "extend the performed history: " + f.session.error());
    check(bpm(0) == 120 && bpm(ppq) == 240 && bpm(3 * ppq) == 200, "promotion does not flatten the next performed boundary");
    require(f.session.setExternalTempoAt(*f.store, std::nullopt, 4 * ppq), "resume authored: " + f.session.error());
    check(bpm(0) == 120 && bpm(ppq) == 240 && bpm(3 * ppq) == 200 && bpm(5 * ppq) == 120, "authored resume keeps the performed prefix");
    edit = preview("structural preview after authored resume");
    check(bpm(0) == 120 && bpm(ppq) == 240 && bpm(3 * ppq) == 200 && bpm(5 * ppq) == 120, "a preview keeps the authored resume");
    f.cancel(*edit, "cancel after authored resume");
}

void frozenForeignAdoption(Precision precision) {
    // 1. With another track frozen, a non-control edit on an unfrozen track committed while a
    // mixer gesture is active must refresh the running graph instead of staying silent.
    {
        Fixture f(precision, true);
        const auto wavPath = f.directory.path() / "frozen-foreign.wav";
        std::vector<float> samples(512, 0.25f);
        {
            audio::WavWriter wav(wavPath, 48000, 2, audio::WavFormat::Float32);
            wav.write(samples.data(), 256);
            wav.close();
        }
        OpRequest importReq;
        require(media::prepareImport(*f.store, wavPath, 1, 0, importReq).ok &&
                    OpJournal(*f.store).commit(importReq).ok,
                "import audio for frozen-foreign track");
        f.store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(4,'audio','Frozen',3);"
                           "INSERT INTO mixer_strip(track_id) VALUES(4);"
                           "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) "
                           "VALUES(10,4,'audio',1,0,5333333);"
                           "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
                           "VALUES(10,1,0,256);");
        render::FreezeCaptureSpec freezeSpec;
        freezeSpec.tracks = {4};
        freezeSpec.endSample = 256;
        freezeSpec.session.sampleRate = 48000;
        freezeSpec.session.maxFrames = 64;
        freezeSpec.session.channels = 2;
        auto captured = render::captureFreezeAudio(*f.store, freezeSpec, [&](const DeviceRequest&, std::string&) {
            return std::make_unique<Device>(std::make_shared<Probe>(), f.store->db().getHandle(), true);
        });
        require(captured.ready(), "capture frozen track for foreign adopt: " + captured.error());
        auto prepared = freeze::prepareFreeze(*f.store, std::move(captured), 0, 10);
        require(prepared.ready(), "prepare frozen track for foreign adopt: " + prepared.error());
        require(freeze::commitFreeze(*f.store, prepared, 0).ok && f.session.refresh(*f.store),
                "commit frozen track for foreign adopt");
        f.view.refresh(*f.store);
        f.notes({100}, "unlooped unfrozen MIDI clip before gesture");
        auto volume = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
        f.update(*volume, std::make_unique<g::ScalarInput>(-6.0), "open volume drag with frozen peer");
        OpRequest loopEdit;
        loopEdit.opType = "clip.setLoop";
        loopEdit.payload = {{"id", 4}, {"on", true}, {"start", 0}, {"length", 48048}};
        require(OpJournal(*f.store).commit(loopEdit).ok, "commit clip loop on unfrozen track during drag");
        check(f.coordinator->drain(800).status.ok(), "adopt unfrozen clip loop while another track is frozen");
        // The running readers keep playing until the new pages are there; this driver outruns the disk worker.
        const auto loaded = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (f.session.graph().adoptedTransportState() != f.session.graph().currentTransportState() &&
               std::chrono::steady_clock::now() < loaded) {
            f.block(0, 0, false, "take over the looped clip");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(f.session.graph().adoptedTransportState() == f.session.graph().currentTransportState(),
              "the looped clip takes over once its pages are loaded");
        f.notes({100, 300, 500}, "looped MIDI is audible while the gesture is still held");
        const auto committed = volume->commit();
        check(committed.status.ok() && committed.durable && committed.durable->ok,
              "commit volume drag after adopting unfrozen clip loop");
        f.notes({100, 300, 500}, "looped unfrozen MIDI clip is audible after gesture ends");

        // Switch immediately on Locate even if the frozen reader was
        // primed for the old position. Check the first block without waiting.
        OpRequest unloopEdit;
        unloopEdit.opType = "clip.setLoop";
        unloopEdit.payload = {{"id", 4}, {"on", false}};
        require(OpJournal(*f.store).commit(unloopEdit).ok && f.session.refresh(*f.store),
                "reset clip 4 to unlooped for deterministic adoption checks");
        f.view.refresh(*f.store);
        f.notes({100}, "prime driver clock at sample 640 before stalled locate adoption");
        auto stalledDrag = f.begin(g::scalarProducer({g::ScalarKind::TrackVolume, 1}));
        f.update(*stalledDrag, std::make_unique<g::ScalarInput>(-3.0), "open drag before stalled locate");
        require(OpJournal(*f.store).commit(loopEdit).ok, "commit clip loop before stalled locate");
        ClipPlayback::stallNewReadersForTest = true;
        const auto drained = f.coordinator->drain(802);
        ClipPlayback::stallNewReadersForTest = false;
        check(drained.status.ok(), "drain stalled frozen-peer loop edit");
        f.session.transport().locate(0);
        f.clock = 0;
        f.probe->notes = 0;
        f.block(0, 0, false, "block 0 adopts looped graph immediately after locate(0)");
        check(f.session.graph().adoptedTransportState() == f.session.graph().currentTransportState(),
              "live locate does not hold back the new graph on cold pre-locate frozen pages");
        if (auto* clips = f.session.clips()) {
            clips->stallForTest(false);
            require(clips->prime(), "unstall frozen readers after locate adoption check");
        }
        for (int n = 1; n < 10; ++n) f.block(0, 0, false, "remaining blocks after locate adoption");
        check(f.probe->notes == 3 && f.probe->noteOns[0] == 100 && f.probe->noteOns[1] == 300 &&
                  f.probe->noteOns[2] == 500 && !f.probe->overflow,
              "stalled locate adoption emits exact looped onsets without double-strike");
        f.cancel(*stalledDrag, "cancel drag after stalled locate adoption");

        require(OpJournal(*f.store).commit(unloopEdit).ok && f.session.refresh(*f.store),
                "reset clip 4 to unlooped for direct mid-note loop toggle check");
        f.session.transport().locate(0);
        f.clock = 0;
        f.probe->notes = 0;
        if (auto* clips = f.session.clips()) require(clips->prime(), "prime before mid-note loop toggle");
        f.block(0, 0, false, "mid-note loop toggle block 0");
        f.block(0, 0, false, "mid-note loop toggle block 1 (note 0 sounding at 100)");
        require(OpJournal(*f.store).commit(loopEdit).ok && f.session.refresh(*f.store),
                "enable clip loop while note [100, 150) is sounding at sample 128");
        f.block(0, 0, false, "adopt a loop while its first note is sounding");
        check(f.session.graph().adoptedTransportState() == f.session.graph().currentTransportState(),
              "the loop is adopted at sample 128, before the note ends");
        for (int n = 3; n < 10; ++n) f.block(0, 0, false, "mid-note loop toggle remaining blocks");
        check(f.probe->notes == 3 && f.probe->noteOns[0] == 100 && f.probe->noteOns[1] == 300 &&
                  f.probe->noteOns[2] == 500 && !f.probe->overflow,
              "enabling clip loop while a MIDI note is sounding adopts the voice without re-striking at sample 128");
    }
    // 2. A first-time non-zero mixer.setInputGain committed during a live gesture must refresh
    // to create the InputGainNode instead of throwing during controls() staging.
    {
        Fixture f(precision);
        auto pan = f.begin(g::scalarProducer({g::ScalarKind::TrackPan, 1}));
        f.update(*pan, std::make_unique<g::ScalarInput>(0.5), "open pan drag before first input gain");
        OpRequest inputGain;
        inputGain.opType = "mixer.setInputGain";
        inputGain.payload = {{"id", 1}, {"db", -20.0}};
        require(OpJournal(*f.store).commit(inputGain).ok, "commit first non-zero input gain during drag");
        check(f.coordinator->drain(801).status.ok(), "adopt first non-zero input gain during drag");
        f.cancel(*pan, "cancel pan drag after first input gain");
        f.sound(0.025, 0.05, "first non-zero input gain is heard after cancel");
    }
    // 3. With a frozen track present, adopting a non-topology edit while a strip automation lane
    // is actively recording must keep that lane excluded from baseControls instead of re-enabling it.
    {
        Fixture f(precision, false, false);
        const auto wavPath = f.directory.path() / "frozen-writing.wav";
        std::vector<float> samples(512, 0.0f);
        {
            audio::WavWriter wav(wavPath, 48000, 2, audio::WavFormat::Float32);
            wav.write(samples.data(), 256);
            wav.close();
        }
        OpRequest importReq;
        require(media::prepareImport(*f.store, wavPath, 1, 0, importReq).ok &&
                    OpJournal(*f.store).commit(importReq).ok,
                "import audio for frozen-writing track");
        f.store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(4,'audio','Frozen',3);"
                           "INSERT INTO mixer_strip(track_id) VALUES(4);"
                           "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) "
                           "VALUES(10,4,'audio',1,0,5333333);"
                           "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
                           "VALUES(10,1,0,256);"
                           "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain) "
                           "VALUES(6,'track',1,'volume',0,'real');");
        const auto silentLane = automation::writePoints(8, 6, nullptr,
            Payload::array({Payload{{"id", UINT64_MAX - 6}, {"time", 0}, {"value", -150.0}, {"curve", 0}, {"tension", 0.0}}}));
        require(OpJournal(*f.store).commit(silentLane).ok && f.session.refresh(*f.store),
                "seed silent volume automation on track 1");
        render::FreezeCaptureSpec freezeSpec;
        freezeSpec.tracks = {4};
        freezeSpec.endSample = 256;
        freezeSpec.session.sampleRate = 48000;
        freezeSpec.session.maxFrames = 64;
        freezeSpec.session.channels = 2;
        auto captured = render::captureFreezeAudio(*f.store, freezeSpec, [&](const DeviceRequest&, std::string&) {
            return std::make_unique<Device>(std::make_shared<Probe>(), f.store->db().getHandle(), false);
        });
        require(captured.ready(), "capture frozen track for writing adopt: " + captured.error());
        auto prepared = freeze::prepareFreeze(*f.store, std::move(captured), 0, 10);
        require(prepared.ready(), "prepare frozen track for writing adopt: " + prepared.error());
        require(freeze::commitFreeze(*f.store, prepared, 0).ok && f.session.refresh(*f.store),
                "commit frozen track for writing adopt");
        f.view.refresh(*f.store);
        require(f.coordinator->drain(801).status.ok(), "drain coordinator before recording write");
        f.sound(0.0, 0.0, "volume automation silences track 1 before recording");
        f.session.setAutomationWriteState(true, true);
        require(f.session.beginAutomationWrite(6), "suspend lane 6 for active automation recording");
        f.sound(0.25, 0.5, "track 1 plays its live manual volume while recording lane 6");
        OpRequest panEdit;
        panEdit.opType = "mixer.setPan";
        panEdit.payload = {{"id", 2}, {"pan", 0.5}};
        require(OpJournal(*f.store).commit(panEdit).ok, "commit non-topology mixer edit on peer track");
        check(f.coordinator->drain(802).status.ok(), "adopt peer mixer edit while recording lane 6 with frozen track");
        f.sound(0.25, 0.5, "adopting into frozen baseControls keeps recording lane 6 suspended");
    }
}

void countInAcrossGesture(Precision precision) {
    Fixture f(precision, true, false, 128);
    f.session.transport().play(false);
    OpRequest setting;
    setting.opType = "transport.setCountIn";
    setting.payload = {{"bars", 1}};
    require(OpJournal(*f.store).commit(setting).ok && f.session.refresh(*f.store),
            "saved count-in before structural preview");
    f.view.refresh(*f.store);
    auto tempo = f.begin(g::tempoProducer(0), g::Strategy::Structural);
    f.update(*tempo, std::make_unique<g::TempoInput>(60), "count-in structural tempo preview");
    {
        auto block = f.session.beginRender();
        check(block.startPlayback(0, true) && f.session.transport().countInRemaining() == 192000,
              "count-in start uses the preview's pinned tempo");
    }
    std::array<float, 128> left{}, right{};
    std::array<double, 128> wideLeft{}, wideRight{};
    float *out[]{left.data(), right.data()};
    double *wide[]{wideLeft.data(), wideRight.data()};
    AudioIo io;
    io.out = out;
    io.numOut = 2;
    io.frames = 64;
    if (precision == Precision::Float64)
        io.out64 = wide;
    {
        auto block = f.session.beginRender();
        check(block.process(io) && f.session.transport().countInRemaining() == 191936,
              "structural generation owns count-in slice scratch");
    }
    // Isolate the near-boundary driver state; the full duration and exact PCM
    // are independently checked by transport_settings at both widths.
    f.session.transport().countIn(7);
    io.frames = 19;
    io.streamTimeSamples = 64;
    {
        auto block = f.session.beginRender();
        check(block.process(io) && f.session.transport().playing() &&
                  f.session.transport().position() == 12,
              "structural preview splits the crossing callback at the same frame");
    }
    f.session.transport().play(false);
    f.cancel(*tempo, "cancel count-in tempo preview");
    {
        auto block = f.session.beginRender();
        check(block.startPlayback(0, true) && f.session.transport().countInRemaining() == 96000,
              "restored generation starts with the committed tempo");
    }
    io.frames = 64;
    io.streamTimeSamples = 83;
    {
        auto block = f.session.beginRender();
        check(block.process(io) && f.session.transport().countInRemaining() == 95936,
              "restored generation retains its own bounded slice scratch");
    }
    f.session.transport().play(false);
}

void monitorAutoAfterStructuralGesture() {
    test::TempDirectory folder{"gesture_playback", "monitor_auto_session"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path() / "song.adi", error);
    require(static_cast<bool>(store), "create Monitor Auto gesture-preview store");
    store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent,monitor_mode,record_armed) VALUES"
        "(1,'audio','Arranged',0,2,1),(2,'audio','Session Only',1,2,1),(9,'master','Main',2,0,0);"
        "DELETE FROM tempo_map; INSERT INTO tempo_map(id,pos_ticks,bpm,curve,tension) VALUES(37,0,120,0,0.25);"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'arr','arr.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(10,1,'audio',1,0,2000000000);"
        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(10,1,0,96000);");
    const auto writeTone = [&](const char* name, float sample) {
        const std::vector<float> signal(96000, sample);
        audio::WavWriter wav(folder.path() / name, 48000, 1, audio::WavFormat::Float32);
        wav.write(signal.data(), 96000);
        wav.close();
    };
    writeTone("arr.wav", 0.125f);
    writeTone("slot1.wav", 0.25f);
    writeTone("slot2.wav", 0.125f);
    constexpr std::uint64_t stamp = 7;
    std::vector<LaunchAudioClip> pcm;
    pcm.push_back(LaunchAudioClip::read(101, 0, folder.path() / "slot1.wav", 48000, 96000 * 4 * sizeof(float)));
    pcm.push_back(LaunchAudioClip::read(102, 0, folder.path() / "slot2.wav", 48000, 96000 * 4 * sizeof(float)));
    LaunchSlot slot1, slot2;
    slot1.track = 1; slot1.scene = 10; slot1.clip = 101; slot1.endTick = 2 * textproj::kWhole; slot1.fade = false;
    slot2.track = 2; slot2.scene = 10; slot2.clip = 102; slot2.endTick = 2 * textproj::kWhole; slot2.fade = false;
    auto launchProject = std::make_shared<const LaunchAudioProject>(
        stamp, 120, std::vector<std::int64_t>{1, 2}, std::vector<LaunchSlot>{slot1, slot2},
        std::vector<std::int64_t>{10}, std::move(pcm), LaunchQuantization::None);
    auto engineSession = std::make_unique<Session>();
    auto& session = *engineSession;
    session.graph().setFadeFrames(0);
    SessionSpec spec;
    spec.sampleRate = 48000;
    spec.maxFrames = 64;
    spec.channels = 2;
    spec.synchronousClipReads = true;
    spec.launchAudio = launchProject;
    require(session.load(*store, {}, spec), "load Monitor Auto gesture-preview Session: " + session.error());
    const std::array monitorInputs{RecordingTarget{1, {0}}, RecordingTarget{2, {1}}};
    require(session.setAudioMonitorInputs(monitorInputs), "bind live inputs for Monitor Auto gesture test");
    ProjectView view;
    view.refresh(*store);
    auto presentation = std::make_shared<g::EnginePresentation>(view, session);
    auto attached = g::Coordinator::attach(*store, presentation);
    require(attached.status.ok() && attached.value, "attach coordinator for Monitor Auto gesture test");
    auto coordinator = std::move(attached.value);
    g::Spec gestureSpec;
    gestureSpec.strategy = g::Strategy::Structural;
    gestureSpec.label = "structural tempo preview";
    auto begun = coordinator->begin(gestureSpec, g::tempoProducer(0));
    require(begun.status.ok() && begun.session, "begin structural gesture before Session launch");
    check(begun.session->update(std::make_unique<g::TempoInput>(110)).status.ok(),
          "structural preview rebuilds graph through GestureRuntime::generation");
    check(begun.session->cancel().status.ok(),
          "cancelling structural preview publishes restored graph through GestureRuntime::generation");

    session.transport().play();
    std::int64_t stream = 0;
    std::array<float, 64> inOne{}, inTwo{};
    inOne.fill(0.5f);
    inTwo.fill(0.0625f);
    const float* inputs[]{inOne.data(), inTwo.data()};
    const auto renderAndExpect = [&](float expected, const char* label) {
        require(session.clips()->prime(), std::string(label) + ": prime");
        std::array<float, 128> pcmOut{};
        float* out[]{pcmOut.data(), pcmOut.data() + 64};
        AudioIo io;
        io.out = out;
        io.in = inputs;
        io.numOut = 2;
        io.numIn = 2;
        io.frames = 64;
        io.streamTimeSamples = stream;
        { const audio::CallbackScope callback; session.process(io); }
        stream += 64;
        bool ok = true;
        for (std::size_t i = 0; i < 64; ++i)
            ok = ok && std::abs(pcmOut[i] - expected) < 1e-6f && std::abs(pcmOut[64 + i] - expected) < 1e-6f;
        check(ok, label);
    };

    LaunchRequest launchScene;
    launchScene.kind = LaunchRequestKind::ScenePress;
    launchScene.scene = 10;
    launchScene.incarnation = stamp;
    require(session.postLaunchGesture(std::array{launchScene}), "launch Scene 10 after structural gesture");
    renderAndExpect(0.25f + 0.125f, "Monitor Auto mutes live input on Session-only Track 2 after structural gesture");

    LaunchRequest stopOne;
    stopOne.kind = LaunchRequestKind::StopTrack;
    stopOne.track = 1;
    stopOne.incarnation = stamp;
    require(session.postLaunchGesture(std::array{stopOne}), "stop Track 1 after structural gesture");
    renderAndExpect(0.5f + 0.125f, "Monitor Auto passes Track 1 live input after Session stop post-gesture");

    AudioRecordingSpec recSpec;
    recSpec.workFolder = folder.path();
    recSpec.sampleRate = 48000;
    recSpec.maxFrames = 64;
    recSpec.ringFrames = 4096;
    recSpec.targets = {{1, {0}}, {2, {1}}};
    std::string recError;
    require(session.startRecording(recSpec, recError), "start recording on Session-only Track 2 post-gesture");
    renderAndExpect(0.5f + 0.0625f, "recording suppresses Session audio on Track 2 after structural gesture");
    session.recording().stop();
    renderAndExpect(0.5f + 0.125f, "stopping recording restores Track 2 Session playback after structural gesture");
    check(test::waitForEvent("structural gesture recording discard", [&] {
              if (auto taken = session.recording().poll()) {
                  (void)taken->discard();
                  return true;
              }
              return false;
          }),
          "structural gesture recording stops and discards cleanly");
}

} // namespace
int main() {
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        try { grooveAfterPreview(precision,true); grooveAfterPreview(precision,false); }
        catch (const std::exception& e) { check(false,std::string("groove gesture: ")+e.what()); }
        try { trackDelay(precision); armedMidiTrackDelayRace(precision); rebuildAcrossGesture(precision); }
        catch (const std::exception& exception) { check(false, std::string("unexpected Track Delay fixture exception: ") + exception.what()); }
        try { hardwareThroughStructure(precision); scalars(precision); relativeScalars(precision); relativeScalarAtomicFailure(precision); relativeScalarForeign(precision); switches(precision); foreignAndCommit(precision); structure(precision); automationPreview(precision); largeBlockPreview(precision); firstScalarOverAutomation(precision); pedalAcrossPreview(precision); linkAcrossGesture(precision); performedTempoAcrossGesture(precision); countInAcrossGesture(precision); retainedRefusal(precision); nativeMaterialGuard(precision); idleDrainReadsNoImage(precision); referenceAndCue(precision); }
        catch (const std::exception& exception) { check(false, std::string("unexpected native fixture exception: ") + exception.what()); }
    }
    try { endpointLifetimes(); } catch (const std::exception& exception) { check(false, std::string("unexpected endpoint fixture exception: ") + exception.what()); }
    try { readOnlyInspection(); } catch (const std::exception& exception) { check(false, std::string("unexpected read-only fixture exception: ") + exception.what()); }
    try { relativeScalarOrigins(); } catch (const std::exception& exception) { check(false, std::string("unexpected relative-origin fixture exception: ") + exception.what()); }
    try { monitorAutoAfterStructuralGesture(); } catch (const std::exception& exception) { check(false, std::string("unexpected Monitor Auto gesture fixture exception: ") + exception.what()); }
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        try { frozenForeignAdoption(precision); }
        catch (const std::exception& exception) { check(false, std::string("unexpected frozen-foreign fixture exception: ") + exception.what()); }
    }
    std::printf("gesture playback: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

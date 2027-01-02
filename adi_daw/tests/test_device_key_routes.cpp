// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/realize.hpp"
#include "adi/history.hpp"
#include "adi/gesture_presentation.hpp"
#include "adi/device_key_routes.hpp"
#include "adi/device_copy.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/routing_commit.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "juce/builtin_host.hpp"
#include "juce/device_core.hpp"
#include "chain_mix_fixture.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numbers>
#include <stdexcept>
namespace {
thread_local bool realtime = false;
thread_local unsigned allocations = 0, deallocations = 0;
} // namespace
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if (realtime)
        ++allocations;
}
void adi::test::countReplacedDelete(void* p) noexcept {
    if (p && realtime)
        ++deallocations;
}
namespace {
using namespace adi;
using namespace adi::engine;
int checks = 0, failures = 0;
void check(bool ok, const char *why) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", why);
    }
}
OpRequest op(const char *type, Payload payload) {
    OpRequest r;
    r.opType = type;
    r.payload = std::move(payload);
    r.label = "Key route";
    return r;
}
struct Fixture {
    test::TempDirectory temp{"device_keys", "state"};
    std::unique_ptr<Store> store;
    Fixture() {
        StoreError e{};
        store = Store::create(temp.path() / "keys.adi", e);
        if (!store)
            throw std::runtime_error(toString(e));
        store->db().exec("INSERT INTO tracks(id,kind,name) "
                         "VALUES(1,'master','Main'),(2,'audio','Key'),(3,'audio','Programme')");
        store->db().exec("INSERT INTO device_chains(id,track_id,name) VALUES(3,3,'Devices')");
        store->db().exec("INSERT INTO devices(id,chain_id,ord,name) VALUES(30,3,0,'Target')");
    }
    OpRequest connect(const char *tap = "post_mixer") {
        return op("routing.connect", {{"id", 9},
                                      {"srcKind", "track"},
                                      {"src", 2},
                                      {"dstKind", "device"},
                                      {"dst", 30},
                                      {"kind", "sidechain"},
                                      {"keyTap", tap}});
    }
};
struct KeyInstance final:device::DeviceInstance {
    device::DeviceIdentity identity_;
    unsigned prepares=0;
    bool warming=true;
    bool keysAvailable=true;
    KeyInstance(){identity_.format="internal";identity_.uid="owned-key-fixture";identity_.name="Key fixture";}
    const device::DeviceIdentity& identity()const noexcept override{return identity_;}
    bool loaded()const noexcept override{return true;}
    std::int32_t sidechainInputChannels()const noexcept override{return keysAvailable?2:0;}
    void prepare(double,std::int32_t)override{++prepares;warming=true;}
    void process(const NodeIo& io)noexcept override{
        for(int c=0;c<io.channels;++c)
            for(int i=io.blockOffset;i<io.blockOffset+io.frames;++i)
                io.out[c][i]=warming ? 0.f : io.in[c][i];
        warming=false;
    }
};
struct ContinuousTone final : Node {
    void process(const NodeIo& io) noexcept override {
        for(int c=0;c<io.channels;++c)
            std::fill_n(io.out[c]+io.blockOffset,io.frames,.25f);
    }
};

struct RefusingKeyInstance final : device::DeviceInstance {
    const device::DeviceIdentity id{"internal", "owned-refusing-key", "Refusing key", "ADI", "1"};
    bool requested = false, preparedKey = false, refuseNext;
    explicit RefusingKeyInstance(bool refuse = true) : refuseNext(refuse) {}
    unsigned keyPrepares = 0, processes = 0;
    float lastKey = 0;

    const device::DeviceIdentity& identity() const noexcept override { return id; }
    bool loaded() const noexcept override { return true; }
    std::int32_t sidechainInputChannels() const noexcept override { return 2; }
    bool configureSidechain(bool active) override { requested = active; return true; }
    std::uint64_t preparationShapeEpoch() const noexcept override {
        return (requested ? 1U : 0U) | (preparedKey ? 2U : 0U);
    }
    void prepare(double, std::int32_t) override {
        if (requested) {
            ++keyPrepares;
            if (refuseNext) {
                refuseNext = false;
                throw std::runtime_error("Owned fixture refused key preparation");
            }
        }
        preparedKey = requested;
    }
    void process(const NodeIo& io) noexcept override {
        ++processes;
        lastKey = preparedKey && io.sidechain && io.sidechain[0] ? io.sidechain[0][io.blockOffset] : 0.f;
        for (int channel = 0; channel < io.channels; ++channel) {
            const auto* input = io.in ? io.in[channel] : nullptr;
            for (int sample = io.blockOffset; sample < io.blockOffset + io.frames; ++sample)
                io.out[channel][sample] = input ? .5f * input[sample] : 0.f;
        }
    }
};

void resumeRefusedKeyPreparation() {
    Fixture fixture;
    fixture.store->db().exec("INSERT INTO plugin_refs(id,format,uid,name) "
                             "VALUES(77,'internal','owned-refusing-key','Refusing key');"
                             "UPDATE devices SET plugin_ref_id=77 WHERE id=30");
    fixture.store.reset();

    ContinuousTone key, programme;
    std::string error;
    auto document = ui::ProjectDocument::open(fixture.temp.path() / "keys.adi", false,
        [](const DeviceRequest&, std::string&) { return std::make_unique<RefusingKeyInstance>(); }, error);
    check(document != nullptr, "open the owned key prepare refusal fixture");
    if (!document) return;
    auto& session = document->session();
    session.setSourcesFor([&](std::int64_t track) {
        if (track == 2) return std::vector<Node*>{&key};
        if (track == 3) return std::vector<Node*>{&programme};
        return std::vector<Node*>{};
    });
    constexpr int frames = 256;
    document->prepare(48000, frames);
    session.graph().setFadeFrames(0);
    session.transport().play();
    document->tick(0);
    const auto publication = document->parameterFeed().current();
    auto* instance = dynamic_cast<RefusingKeyInstance*>(session.instanceFor(30));
    check(instance && publication && publication->size() == 1, "prepare the real document route and recipient");
    if (!instance || !publication || publication->size() != 1) return;

    using Audio = std::array<std::array<float, frames>, 2>;
    const auto render = [](ui::ProjectDocument& project) {
        Audio audio{};
        std::array<float*, 2> output{audio[0].data(), audio[1].data()};
        AudioIo io;
        io.out = output.data();
        io.numOut = 2;
        io.frames = frames;
        project.process(io);
        return audio;
    };
    const auto baseline = render(*document);
    const auto before = OpJournal(document->store()).headSeq();
    const auto oldSequence = session.realisedAppliedSequence();
    const auto* oldGraph = session.graph().currentGraph();
    check(instance->processes > 0 && baseline[0].front() > 0.f && !instance->preparedKey && instance->lastKey == 0.f,
          "the running unkeyed baseline invokes the recipient DSP");

    const bool accepted = document->setDeviceKey(publication->front(), 2, "post_fx");
    const auto authored = OpJournal(document->store()).headSeq();
    const auto authoredSequence = appliedSource(document->store()).sequence();
    const auto step = History(document->store()).nextUndo();
    const auto storedRoutes = rows::readModel(document->store()).routing;
    check(session.instanceFor(30) == instance, "the refused key keeps the same recipient instance");
    if (session.instanceFor(30) != instance) return;
    check(!accepted && !document->error().empty() && instance->keyPrepares == 1,
          "one real key preparation refusal is reported by the document");
    check(authored != before && authoredSequence > oldSequence && step && step->opCount == 1 &&
              storedRoutes.size() == 1 && storedRoutes.front().srcId == 2 && storedRoutes.front().dstId == 30 &&
              storedRoutes.front().keyTap == "post_fx",
          "the refused presentation has one already committed route and Undo step");
    check(session.graph().currentGraph() == oldGraph && session.realisedAppliedSequence() == oldSequence &&
              session.model().routing.empty(), "the refused candidate leaves the prior route and receipt running");
    auto processed = instance->processes;
    const auto afterRefusal = render(*document);
    check(afterRefusal == baseline && instance->processes > processed && !instance->requested &&
              !instance->preparedKey && instance->lastKey == 0.f,
          "the failed candidate restores inactive intent and the old unkeyed DSP");

    const bool resumed = document->synchronise();
    check(session.instanceFor(30) == instance, "the retried key keeps the same recipient instance");
    if (session.instanceFor(30) != instance) return;
    processed = instance->processes;
    const auto afterRetry = render(*document);
    check(resumed && instance->keyPrepares == 2 && instance->preparedKey && instance->processes > processed &&
              afterRetry == baseline && instance->lastKey == .25f && session.realisedAppliedSequence() == authoredSequence,
          "retrying the same receipt admits the intended key on the next callback");
    const auto afterStep = History(document->store()).nextUndo();
    check(OpJournal(document->store()).headSeq() == authored && afterStep && step && afterStep->txnId == step->txnId,
          "successful retry does not add another history entry");

    document->release();
    document.reset();
    auto reopened = ui::ProjectDocument::open(fixture.temp.path() / "keys.adi", false,
        [](const DeviceRequest&, std::string&) { return std::make_unique<RefusingKeyInstance>(false); }, error);
    check(reopened != nullptr, "reopen the project with its stored key");
    if (!reopened) return;
    auto& reopenedSession = reopened->session();
    auto* reopenedInstance = dynamic_cast<RefusingKeyInstance*>(reopenedSession.instanceFor(30));
    check(reopenedInstance && reopenedInstance->requested && reopenedInstance->preparedKey &&
              !reopenedSession.model().routing.empty(),
          "stored intent configures the recipient before the initial graph prepares");
    reopenedSession.setSourcesFor([&](std::int64_t track) {
        if (track == 2) return std::vector<Node*>{&key};
        if (track == 3) return std::vector<Node*>{&programme};
        return std::vector<Node*>{};
    });
    reopened->prepare(48000, frames);
    reopenedSession.graph().setFadeFrames(0);
    reopenedSession.transport().play();
    const auto afterReopen = render(*reopened);
    check(reopenedInstance && afterReopen == baseline && reopenedInstance->lastKey == .25f,
          "the first reopened block uses the stored key and unchanged programme");
}

void preparedAndDocument(){
    Fixture f;auto& store=*f.store;
    auto prepared=prepareDeviceKey(store,30,2,"post_fx");
    check(prepared.ok && prepared.requests.size()==1 && commitDeviceKey(store,prepared).ok,"prepared source and tap commit once");
    const auto copy=readDeviceCopy(store,30);
    auto clone=prepareDevicePaste(store,copy,31,3,{});
    check(copy.ok && clone.ok && commitDevicePaste(store,clone).ok && rows::readModel(store).routing.size()==1 && rows::readModel(store).routing.front().dstId==30,"independent device clone neither restores an old identity nor duplicates its key routes");
    check(History(store).undo().ok && adi::detail::captureRow(store.db(),"devices","id",30) && !adi::detail::captureRow(store.db(),"devices","id",31) && rows::readModel(store).routing.size()==1,"clone Undo removes only the new identity and leaves the original key intact");
    auto replace=prepareDeviceKey(store,30,3,"pre_fx");
    check(replace.ok && replace.requests.size()==2 && commitDeviceKey(store,replace).ok,"prepared replacement is one sealed transaction");
    check(rows::readModel(store).routing.front().srcId==3 && History(store).undo().ok && rows::readModel(store).routing.front().srcId==2,"one Undo restores the previous key source and tap");
    auto stale=prepareDeviceKey(store,30,3,"pre_fx");
    store.db().exec("UPDATE tracks SET name='Changed outside journal' WHERE id=2");
    const auto head=OpJournal(store).headSeq();
    check(!commitDeviceKey(store,stale).ok && OpJournal(store).headSeq()==head,"same-head material change refuses a stale prepared key batch");
    auto none=prepareDeviceKey(store,30,{},"post_mixer");check(none.ok && commitDeviceKey(store,none).ok && rows::readModel(store).routing.empty(),"None removes only this device key");
    store.db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','owned-key-fixture','Key fixture')");
    store.db().exec("UPDATE devices SET plugin_ref_id=77 WHERE id=30");
    const auto file=f.temp.path()/"keys.adi";f.store.reset();std::string error;
    auto doc=ui::ProjectDocument::open(file,false,[](const DeviceRequest&,std::string&){return std::make_unique<KeyInstance>();},error);
    check(doc!=nullptr,"document resolves owned fixture without an editor or audio device");if(!doc)return;
    doc->tick(0);const auto publication=doc->parameterFeed().current();
    if(!publication || publication->empty()){check(false,"device feed exists");return;}
    auto target=publication->front();auto* instance=static_cast<KeyInstance*>(doc->session().instanceFor(30));
    check(target.sidechainChannels==2,"declared auxiliary capability is published to both surfaces");
    ContinuousTone tone;
    auto& session=doc->session();
    session.setSourcesFor([&](std::int64_t track) {
        return track==3 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    doc->prepare(48000,480);
    session.graph().setFadeFrames(0);
    session.transport().play();
    gesture::EnginePresentation presentation(doc->view(),session);
    auto adopt=[&]{
        const auto source=appliedSource(doc->store());
        return presentation.adoptCommitted(doc->store(),{source,History(doc->store()).head(),source.sequence()},nullptr).state;
    };
    check(adopt()!=gesture::PresentationState::Refused,"GUI coordinator adopts the continuous source");
    std::array<float,480> left{},right{};
    std::array<float*,2> output{left.data(),right.data()};
    AudioIo io;io.out=output.data();io.numOut=2;io.frames=480;
    auto continuous=[&]{
        session.process(io);
        return std::all_of(left.begin(),left.end(),[](float sample){return sample>.1f;}) &&
               std::all_of(right.begin(),right.end(),[](float sample){return sample>.1f;});
    };
    (void)continuous();
    check(continuous(),"programme is continuous before a key edit");
    const auto* reader=session.clips();
    doc->tick(1);target=doc->parameterFeed().current()->front();
    const auto before=instance->prepares;
    const bool initialKey=doc->setDeviceKey(target,2,"post_fx");
    check(initialKey,"document source and tap use actual prepared graph authority");
    if (!initialKey) {
        std::printf("key refused: %s\n",doc->error().c_str());
        return;
    }
    check(continuous() && reader==session.clips(),"first routed block retains every programme sample and the timeline reader");
    const auto* graph=session.graph().currentGraph();
    check(adopt()!=gesture::PresentationState::Refused && graph==session.graph().currentGraph() &&
          reader==session.clips() && continuous(),"draining the routed receipt keeps the identical graph and continuous audio");
    check(doc->setDeviceKey(target,{},"post_mixer") && continuous(),"first block after disconnect retains every programme sample");
    graph=session.graph().currentGraph();
    check(adopt()!=gesture::PresentationState::Refused && graph==session.graph().currentGraph() &&
          reader==session.clips() && continuous(),"draining disconnect preserves audio and graph");
    check(doc->ops().undo().ok && doc->synchronise() && continuous(),"Undo reconnects without restarting programme");
    const auto sameHead=OpJournal(doc->store()).headSeq();
    check(doc->setDeviceKey(target,2,"post_fx") && OpJournal(doc->store()).headSeq()==sameHead,"choosing current key is a no-op without an Undo entry");
    const auto after=instance->prepares;
    check(after==before,"key edits and coordinator drains never re-prepare a running device");
    check(doc->deviceKeyChoices(target).size()==10,"menu choices come from real channels and three taps");
    const auto oldChoice=doc->deviceKeyChoices(target).back();
    check(doc->ops().submit(op("track.rename",{{"id",2},{"name","A changed source"}})).ok,"another surface can change source identity while a menu is retained");
    const auto menuHead=OpJournal(doc->store()).headSeq();
    check(!doc->setDeviceKeyChoice(target,oldChoice) && OpJournal(doc->store()).headSeq()==menuHead,"retained source choices refuse a changed model without retargeting or Undo prefix");
    const auto start=OpJournal(doc->store()).headSeq();const auto count=instance->prepares;
    check(!doc->setDeviceKey(target,3,"post_mixer") && OpJournal(doc->store()).headSeq()==start && instance->prepares==count,"feedback refuses before any journal or SDK preparation");
    check(doc->setDeviceKey(target,3,"pre_fx"),"same-channel earlier Pre FX key remains legal");
    check(doc->ops().undo().ok && doc->synchronise() && doc->session().model().routing.front().srcId==2,"document one Undo restores prior source");
    check(doc->deviceAction("device.setEnabled",{{"id",30},{"enabled",false}}) &&
        History(doc->store()).nextUndo() && History(doc->store()).nextUndo()->label=="Disable Target",
        "activator history contains a readable device title");
    check(doc->ops().undo().ok && doc->synchronise(),"activator Undo restores the exact prior device");
    auto staleTarget=target;staleTarget.instance++;
    check(!doc->setDeviceKey(staleTarget,2,"post_fx"),"stale runtime presentation cannot redirect routing");
    check(doc->setDeviceKey(target,{},"post_mixer") && doc->session().model().routing.empty(),"None disconnects through common document authority");
    check(doc->setDeviceKey(target,2,"post_fx") && doc->deviceAction("device.insert",{{"id",31},{"chain",3},{"ord",1},{"ref",77},{"name","Other target"}}),"two separate target devices can be authored");
    auto* other=static_cast<KeyInstance*>(doc->session().instanceFor(31));other->keysAvailable=false;
    check(doc->deviceAction("routing.connect",{{"id",99},{"srcKind","track"},{"src",2},{"dstKind","device"},{"dst",31},{"kind","sidechain"}}),"unavailable imported key remains a named stored route");
    check(doc->setDeviceKey(target,2,"pre_fx"),"a valid new key is not blocked by an unrelated unavailable stored key");
    check(doc->setDeviceKey(target,{},"post_mixer") && doc->session().model().routing.size()==1 && doc->session().model().routing.front().dstId==31,"None can recover one route despite an unrelated unavailable key");
    doc->tick(10);const auto shown=doc->parameterFeed().current();
    const auto missing=std::find_if(shown->begin(),shown->end(),[](const auto& d){return d.id==31;});
    const auto recovery=missing==shown->end()?std::vector<ui::DeviceKeyChoice>{}:doc->deviceKeyChoices(*missing);
    check(missing!=shown->end() && recovery.size()==1 && !recovery[0].source && doc->setDeviceKeyChoice(*missing,recovery[0]) && doc->session().model().routing.empty(),"the unavailable target can remove its own stored key through its retained-menu command");
}
void persistence() {
    Fixture f;
    auto &s = *f.store;
    check(OpJournal(s).commit(f.connect("post_fx")).ok,
          "connect and explicit tap are one journal batch");
    const auto route = adi::detail::captureRow(s.db(), "routing", "id", 9);
    check(rows::readModel(s).routing.front().keyTap == "post_fx",
          "model reads the persisted key tap");
    check(OpJournal(s).commit(op("routing.setKeyTap", {{"id", 9}, {"tap", "pre_fx"}})).ok &&
              rows::readModel(s).routing.front().keyTap == "pre_fx",
          "tap edit reaches model");
    check(History(s).undo().ok && rows::readModel(s).routing.front().keyTap == "post_fx",
          "tap Undo restores exact previous choice");
    check(OpJournal(s).commit(op("routing.disconnect", {{"id", 9}})).ok &&
              s.db().execAndGet("SELECT count(*) FROM routing_key_taps").getInt() == 0,
          "disconnect cascades its owned tap");
    check(History(s).undo().ok && adi::detail::captureRow(s.db(), "routing", "id", 9) == route &&
              rows::readModel(s).routing.front().keyTap == "post_fx",
          "one Undo restores the full route and tap");
    check(OpJournal(s).commit(op("device.remove", {{"id", 30}})).ok &&
              s.db().execAndGet("SELECT count(*) FROM routing").getInt() == 0,
          "device removal removes its polymorphic key connection");
    check(History(s).undo().ok && adi::detail::captureRow(s.db(), "routing", "id", 9) == route &&
              rows::readModel(s).routing.front().keyTap == "post_fx",
          "one device Undo restores key and owned tap");
    check(OpJournal(s).commit(op("track.delete", {{"id", 2}})).ok &&
              s.db().execAndGet("SELECT count(*) FROM routing").getInt() == 0,
          "source deletion removes key route");
    check(History(s).undo().ok && rows::readModel(s).routing.front().keyTap == "post_fx",
          "source Undo restores route and tap");
    const auto head = OpJournal(s).headSeq();
    check(!OpJournal(s).commit(op("routing.setKeyTap", {{"id", 9}, {"tap", "wrong"}})).ok &&
              OpJournal(s).headSeq() == head,
          "invalid tap refuses without history mutation");
    auto wrong = f.connect();
    wrong.payload["id"] = 10;
    wrong.payload["src"] = 999;
    check(!OpJournal(s).commit(wrong).ok && !adi::detail::captureRow(s.db(), "routing", "id", 10),
          "missing endpoint refuses atomic connection");
    check(OpJournal(s).commit(op("routing.setKeyTap", {{"id", 9}, {"tap", nullptr}})).ok &&
              rows::readModel(s).routing.front().keyTap == "post_mixer",
          "absent tap defaults to Post Mixer");
    const auto path = s.path();
    f.store.reset();
    StoreError e{};
    f.store = Store::open(path, e);
    check(f.store && rows::readModel(*f.store).routing.front().keyTap == "post_mixer",
          "key default survives file reopen");
}
// The source is audible on Main. Common-mode key audio cancels when reading
// only the programme's opposite-polarity stereo lane.
struct RoutingTone final : Node {
    RoutingTone(double peak, bool opposite) : amplitude(peak), antiphase(opposite) {}
    double amplitude;
    bool antiphase;
    double rate = 48000.;
    std::int64_t position = 0;
    void prepare(double sampleRate, std::int32_t) override { rate = sampleRate; position = 0; }
    void process(const NodeIo &io) noexcept override {
        for (std::int32_t sample = 0; sample < io.frames; ++sample) {
            const auto phase = 2. * std::numbers::pi * 1000. * static_cast<double>(position++) / rate;
            const auto value = static_cast<float>(amplitude * std::sin(phase));
            for (std::int32_t channel = 0; channel < io.channels; ++channel)
                io.out[channel][io.blockOffset + sample] = channel == 1 && antiphase ? -value : value;
        }
    }
};
enum class NativeKeyTarget { Eq, Compressor, Multiband };
void nativeKeyThroughDeviceCallback(NativeKeyTarget which) {
    Fixture fixture;
    fixture.store->db().exec(
        which == NativeKeyTarget::Compressor
            ? "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','org.adidaw.builtin.compressor','Compressor')"
            : which == NativeKeyTarget::Multiband
                  ? "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','org.adidaw.builtin.multiband-dynamics','Multiband Dynamics')"
                  : "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','org.adidaw.mix.eq','EQ')");
    fixture.store->db().exec("UPDATE devices SET plugin_ref_id=77 WHERE id=30");
    const auto file = fixture.store->path();
    fixture.store.reset();
    std::string error;
    RoutingTone key(which != NativeKeyTarget::Eq ? .9 : .5, false), programme(std::pow(10., -.9), true);
    auto document = ui::ProjectDocument::open(file, false, device::withBuiltinDevices(), error);
    check(document != nullptr, "device callback fixture opens the keyed device");
    if (!document) return;
    auto &session = document->session();
    document->tick(0);
    auto *recipient = session.instanceFor(30);
    const auto set = [&](const char *id, double value) {
        return recipient && recipient->setParam(id, device::ParamValue::fromNormalized(value));
    };
    const bool ready = which == NativeKeyTarget::Compressor
                           ? set("12", 1.)
                           : which == NativeKeyTarget::Multiband
                                 ? set("17", 0.5) && set("18", 0.5) && set("19", 0.5) &&
                                       set("23", 0.) && set("24", 0.) && set("25", 0.) &&
                                       set("35", 1.) && set("37", 1.)
                                 : set("9", 1.) && set("17", 1.) && set("15", .3) && set("1", 1.);
    check(ready, which == NativeKeyTarget::Compressor
                     ? "SC-293: enable the stock Compressor external input"
                     : which == NativeKeyTarget::Multiband
                           ? "SC-293: enable Multiband Dynamics external input"
                           : "native EQ callback fixture selects external dynamic reduction");
    if (!ready) return;
    session.setSourcesFor([&](std::int64_t track) {
        if (track == 2) return std::vector<Node *>{&key};
        if (track == 3) return std::vector<Node *>{&programme};
        return std::vector<Node *>{};
    });
    constexpr int frames = 256;
    device::DeviceCore stream;
    const auto opened = stream.open(*document, 48000., frames, frames);
    check(opened.opened, "device callback fixture prepares the project");
    if (!opened.opened) return;
    session.graph().setFadeFrames(0);
    session.transport().play();
    gesture::EnginePresentation presentation(document->view(), session);
    const auto source = appliedSource(document->store());
    const auto installed = presentation.adoptCommitted(
        document->store(), {source, History(document->store()).head(), source.sequence()}, nullptr);
    document->tick(1);
    const auto publication = document->parameterFeed().current();
    if (installed.state == gesture::PresentationState::Refused || !publication || publication->empty()) {
        check(false, "device callback fixture publishes the real prepared programme");
        stream.close();
        return;
    }
    const auto target = publication->front();
    std::array<float, frames> left{}, right{};
    const std::array<float *, 2> output{left.data(), right.data()};
    const auto energy = [&] {
        double sum = 0.;
        for (int block = 0; block < 650; ++block) {
            stream.process(output.data(), 2, nullptr, 0, frames);
            if (block < 550) continue;
            for (std::size_t sample = 0; sample < left.size(); ++sample) {
                const double programmeOnly = static_cast<double>(left[sample]) - right[sample];
                sum += programmeOnly * programmeOnly;
            }
        }
        return sum;
    };
    const double absent = energy();
    check(absent > 0. && target.sidechainChannels == 2, "absent external key leaves the real programme audible");
    if (absent > 0.) {
        const auto beforeRoute = OpJournal(document->store()).headSeq();
        const auto choices = document->deviceKeyChoices(target);
        const auto selected = std::find_if(choices.begin(), choices.end(), [](const auto &choice) {
            return choice.source == 2 && choice.tap == "post_fx";
        });
        const bool routed = selected != choices.end() && document->setDeviceKeyChoice(target, *selected);
        check(routed && energy() / absent < .1,
              which == NativeKeyTarget::Compressor
                  ? "SC-293: the Post FX key ducks the stock Compressor by over 10 dB in the audio callback"
                  : which == NativeKeyTarget::Multiband
                        ? "SC-293: the Post FX key ducks Multiband Dynamics by over 10 dB in the audio callback"
                        : "real device key reaches the serial EQ and reduces programme by over 10 dB");
        const auto afterRoute = OpJournal(document->store()).headSeq();
        const bool undone = routed && document->ops().undo().ok && document->synchronise();
        check(undone && OpJournal(document->store()).headSeq() == beforeRoute &&
                  document->session().instanceFor(30) == recipient && std::abs(energy() / absent - 1.) < .003,
              "one key-route Undo restores the missing-key signal through the same device");
        const bool redone = undone && document->ops().redo().ok && document->synchronise();
        check(redone && OpJournal(document->store()).headSeq() == afterRoute && energy() / absent < .1,
              "one key-route Redo restores keyed reduction");
        key.amplitude = 0.;
        check(redone && std::abs(energy() / absent - 1.) < .003,
              "routed silence and an absent route settle to the same programme");
    }
    stream.close();
}
struct Pulse final : Node {
    explicit Pulse(double v) : value(v) {}
    double value;
    std::int64_t position = 0;
    void prepare(double, std::int32_t) override { position = 0; }
    void process(const NodeIo &io) noexcept override {
        for (int i = 0; i < io.frames; ++i) {
            const auto v = position++ == 64 ? value : 0.;
            for (int c = 0; c < io.channels; ++c)
                if (io.wide())
                    io.out64[c][io.blockOffset + i] = v;
                else
                    io.out[c][io.blockOffset + i] = static_cast<float>(v);
        }
    }
};
struct Delay final : Node {
    explicit Delay(int n) : delay(n) {}
    int delay = 0, at = 0;
    std::array<std::array<double, 64>, 2> ring{};
    std::int32_t latencySamples() const noexcept override { return delay; }
    std::int64_t tailSamples() const noexcept override { return 64; }
    bool processesDouble() const noexcept override { return true; }
    void prepare(double, std::int32_t) override {
        ring = {};
        at = 0;
    }
    void process(const NodeIo &io) noexcept override {
        for (int i = 0; i < io.frames; ++i) {
            for (int c = 0; c < io.channels; ++c) {
                auto &cell = ring[static_cast<std::size_t>(c)][static_cast<std::size_t>(at)];
                const auto value = io.wide() ? (io.in64 ? io.in64[c][io.blockOffset + i] : 0.)
                                             : (io.in ? io.in[c][io.blockOffset + i] : 0.);
                const auto old = cell;
                cell = value;
                if (io.wide())
                    io.out64[c][io.blockOffset + i] = old;
                else
                    io.out[c][io.blockOffset + i] = static_cast<float>(old);
            }
            at = (at + 1) % delay;
        }
    }
};
struct Probe final : Node {
    bool gotKey = false;
    double peakMain = 0, peakKey = 0, error = 0;
    int calls = 0;
    std::int64_t tailSamples() const noexcept override { return 0; }
    bool processesDouble() const noexcept override { return true; }
    void process(const NodeIo &io) noexcept override {
        ++calls;
        gotKey |= !io.sidechainSilent;
        for (int c = 0; c < io.channels; ++c)
            for (int i = 0; i < io.frames; ++i) {
                const auto at = io.blockOffset + i;
                const auto a =
                    io.wide() ? (io.in64 ? io.in64[c][at] : 0.) : (io.in ? io.in[c][at] : 0.);
                const auto k = io.wide() ? (io.sidechain64 ? io.sidechain64[c][at] : 0.)
                                         : (io.sidechain ? io.sidechain[c][at] : 0.);
                peakMain = std::max(peakMain, std::abs(a));
                peakKey = std::max(peakKey, std::abs(k));
                error = std::max(error, std::abs(k - 2 * a));
                if (io.wide())
                    io.out64[c][at] = a;
                else
                    io.out[c][at] = static_cast<float>(a);
            }
    }
};
void graph(Precision precision, int channels, const char *tap) {
    Fixture f;
    check(OpJournal(*f.store).commit(f.connect(tap)).ok, "graph fixture routes device key");
    const auto model = rows::readModel(*f.store);
    const auto plan = planGraph(model);
    check(!plan.cycle && plan.problems.empty(), "planner resolves key target's owning track");
    Pulse key(.25), main(.125);
    Delay keyFx(17), mainFx(5), after(29);
    Probe target;
    RealizeOptions options;
    options.channels = channels;
    options.sourcesFor = [&](std::int64_t track) {
        return track == 2   ? std::vector<Node *>{&key}
               : track == 3 ? std::vector<Node *>{&main}
                            : std::vector<Node *>{};
    };
    options.devicesFor = [&](std::int64_t track) {
        return track == 2   ? std::vector<Node *>{&keyFx}
               : track == 3 ? std::vector<Node *>{&mainFx, &target, &after}
                            : std::vector<Node *>{};
    };
    options.keyDeviceFor = [&](std::int64_t id) -> Node * { return id == 30 ? &target : nullptr; };
    options.keyTapFor = [&](std::int64_t track, Tap point) -> Node * {
        return track == 2 && point != Tap::PreFx ? &keyFx : nullptr;
    };
    auto built = realize(plan, options);
    check(built->ok() && built->problems().empty(), "key realizer names the exact in-chain target");
    built->graph().setPrecision(precision);
    built->graph().prepare(48000, 256);
    check(built->graph().ok(), "concrete key DAG prepares");
    std::array<std::array<float, 256>, 2> output{};
    std::array<std::array<double, 256>, 2> wide{};
    std::array<float *, 2> out{output[0].data(), output[1].data()};
    std::array<double *, 2> out64{wide[0].data(), wide[1].data()};
    AudioIo io;
    io.numOut = channels;
    io.out = out.data();
    io.out64 = precision == Precision::Float64 ? out64.data() : nullptr;
    io.frames = 256;
    allocations = deallocations = 0;
    realtime = true;
    for (int n = 0; n < 4; ++n) {
        io.streamTimeSamples = n * 256;
        built->graph().process(io);
    }
    realtime = false;
    check(allocations == 0 && deallocations == 0, "key callback allocates and frees nothing");
    check(target.gotKey && target.peakKey == .25 && target.peakMain == .125,
          "device receives key without summing it into main");
    check(target.error == 0, "programme and key impulses align at the device before downstream FX");
    options.keyDeviceFor = {};
    auto refused = realize(plan, options);
    check(!refused->problems().empty(),
          "unavailable key input is named rather than silently substituted");
    // A same-track Pre FX key is not a track-junction cycle. A downstream
    // Post Mixer self-key closes a concrete cycle, so omit that key during realization.
    auto self = model;
    self.routing.front().srcId = 3;
    self.routing.front().keyTap = "pre_fx";
    check(!planGraph(self).cycle, "Pre FX self-key is left to concrete DAG validation");
    options.keyDeviceFor = [&](std::int64_t id) -> Node * { return id == 30 ? &target : nullptr; };
    options.keyTapFor = [&](std::int64_t track, Tap point) -> std::optional<Node *> {
        if (track == 3)
            return point == Tap::PreFx ? static_cast<Node *>(nullptr) : &after;
        return &keyFx;
    };
    auto valid = realize(planGraph(self), options);
    valid->graph().prepare(48000, 256);
    check(valid->ok() && valid->graph().ok(), "concrete Pre FX self-key is acyclic");
    self.routing.front().keyTap = "post_mixer";
    auto loop = realize(planGraph(self), options);
    loop->graph().prepare(48000, 256);
    check(loop->ok() && loop->graph().ok() && !loop->problems().empty() &&
              loop->problems().front().find("cycle") != std::string::npos,
          "downstream self-key is dropped as a cycle problem while the graph stays playable");
    options.keyTapFor = [](std::int64_t, Tap) -> std::optional<Node *> { return std::nullopt; };
    auto missing = realize(plan, options);
    check(!missing->problems().empty(), "unavailable tap differs from an available junction tap");
}
enum class KeyEdit { Move, MovePre, Send, Group, Tap, Reopen };
void cyclicEdit(KeyEdit which) {
    Fixture f;
    f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(4,'return','Return A'),(5,'group','Group G');"
                       "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','owned-key-fixture','Key fixture');"
                       "UPDATE devices SET plugin_ref_id=77 WHERE id=30");
    const auto file = f.temp.path() / "keys.adi";
    f.store.reset();
    const auto loader = [](const DeviceRequest &, std::string &) { return std::make_unique<KeyInstance>(); };
    std::string error;
    auto doc = ui::ProjectDocument::open(file, false, loader, error);
    check(doc != nullptr, "open sidechain edit fixture");
    if (!doc) return;
    doc->tick(0);
    const auto feed = doc->parameterFeed().current();
    check(feed && feed->size() == 1, "the target has a live device");
    if (!feed || feed->size() != 1) return;
    const auto source = which == KeyEdit::Send ? 4 : which == KeyEdit::Tap ? 3 :
                        which == KeyEdit::Move || which == KeyEdit::MovePre ? 2 : 5;
    const auto tap = which == KeyEdit::Tap || which == KeyEdit::MovePre ? "pre_fx" :
                     which == KeyEdit::Move ? "post_fx" : "post_mixer";
    const bool bound = doc->setDeviceKey(feed->front(), source, tap);
    check(bound, "bind a legal source before changing routing");
    if (!bound) {
        std::printf("key setup failed: %s\n",doc->error().c_str());
        return;
    }
    const auto before = OpJournal(doc->store()).headSeq();
    const auto unchanged = [&] { return OpJournal(doc->store()).headSeq() == before && doc->synchronise(); };
    if (which == KeyEdit::Move || which == KeyEdit::MovePre) {
        const bool moved = doc->moveDevice(doc->parameterFeed().current()->front(), 2, std::nullopt);
        if (which == KeyEdit::MovePre)
            check(moved && doc->ops().undo().ok && doc->synchronise(),
                  "moving onto an upstream Pre FX key remains legal and undoable");
        else
            check(!moved && unchanged(), "moving onto a Post FX key refuses without advancing history");
    } else if (which == KeyEdit::Send) {
        const auto sent = doc->ops().submit(op("routing.connect",
            {{"id", 50}, {"srcKind", "track"}, {"src", 3}, {"dstKind", "track"}, {"dst", 4}, {"kind", "send"}}));
        check(!sent.ok && unchanged(), "a send into the key return refuses without advancing history");
    } else if (which == KeyEdit::Group) {
        const auto group = doc->ops().submit(op("track.setParent", {{"id", 3}, {"parent", 5}}));
        check(!group.ok && unchanged(), "grouping under the key source refuses without advancing history");
        // The mixer checks the track plan first. Device-key cycles can only
        // be determined by the document's second hook on this transaction.
        bool checkedPlan = false;
        const auto grouped = ui::submitRoutingBatch(doc->ops(),
            {op("track.rename", {{"id", 3}, {"name", "Changed"}}),
             op("track.setParent", {{"id", 3}, {"parent", 5}})},
            [&](const rows::Model&, std::string&) { checkedPlan = true; return true; });
        check(checkedPlan && !grouped.ok && unchanged() &&
                  doc->store().db().execAndGet("SELECT name FROM tracks WHERE id=3").getString() == "Programme",
              "SC-800: both mixer and key checks run and the key cycle rolls back the full group edit");
    } else if (which == KeyEdit::Tap) {
        const auto id = doc->store().db().execAndGet("SELECT id FROM routing WHERE kind='sidechain'").getInt64();
        const auto batch = doc->ops().submit(std::vector<OpRequest>{
            op("track.rename", {{"id", 3}, {"name", "Changed"}}),
            op("routing.setKeyTap", {{"id", id}, {"tap", "post_mixer"}})});
        check(!batch.ok && unchanged() &&
                  doc->store().db().execAndGet("SELECT name FROM tracks WHERE id=3").getString() == "Programme",
              "a cyclic key tap rolls back the entire batch");
    } else {
        doc->store().db().exec("UPDATE tracks SET parent_id=5 WHERE id=3");
        doc.reset();
        auto reopened = ui::ProjectDocument::open(file, false, loader, error);
        check(reopened && !reopened->session().model().routing.empty(),
              "a stored cycle reopens with the route still available for repair");
    }
}
void cyclicDisconnectAndRackEnable() {
    const auto loader = [](const DeviceRequest &, std::string &) { return std::make_unique<KeyInstance>(); };
    {
        Fixture f;
        f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(5,'group','Group G');"
                           "UPDATE tracks SET parent_id=5 WHERE id=3;"
                           "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,enabled) "
                           "VALUES(50,'track',3,'track',1,'main',1);"
                           "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','owned-key-fixture','Key fixture');"
                           "UPDATE devices SET plugin_ref_id=77 WHERE id=30");
        const auto file = f.temp.path() / "keys.adi";
        f.store.reset();
        std::string error;
        auto doc = ui::ProjectDocument::open(file, false, loader, error);
        check(doc != nullptr, "open grouped disconnect fixture");
        if (!doc) return;
        doc->tick(0);
        const auto feed = doc->parameterFeed().current();
        check(feed && feed->size() == 1 && doc->setDeviceKey(feed->front(), 5, "post_mixer"),
              "bind parent group key while child track routes explicitly to Main");
        const auto before = OpJournal(doc->store()).headSeq();
        const auto disconnected = doc->ops().submit(op("routing.disconnect", {{"id", 50}}));
        check(!disconnected.ok && OpJournal(doc->store()).headSeq() == before && doc->synchronise() &&
                  doc->store().db().execAndGet("SELECT count(*) FROM routing WHERE id=50").getInt() == 1,
              "disconnecting an explicit main route that restores a cyclic parent-group path is refused");
    }
    {
        Fixture f;
        const bool staged = test::installDrumChains(*f.store);
        check(staged, "install staged Drum Rack tables");
        if (!staged) return;
        f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(4,'return','Return A');"
                           "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','owned-key-fixture','Key fixture');"
                           "UPDATE devices SET plugin_ref_id=77 WHERE id=30;"
                           "INSERT INTO devices(id,chain_id,ord,name,enabled,is_rack,rack_kind) "
                           "VALUES(20,3,1,'Drums',0,1,'drum');"
                           "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(23,20,0,'Pad'),(21,20,1,'Drum Return');"
                           "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,choke_group,is_return) "
                           "VALUES(23,36,36,NULL,0),(21,NULL,NULL,NULL,1);"
                           "INSERT INTO rack_chain_sends(id,chain_id,return_chain_id,return_track_id,gain_db) "
                           "VALUES(24,23,21,NULL,0.0),(22,21,NULL,4,0.0)");
        const auto file = f.temp.path() / "keys.adi";
        f.store.reset();
        std::string error;
        auto doc = ui::ProjectDocument::open(file, false, loader, error);
        check(doc != nullptr, "open disabled drum rack fixture");
        if (!doc) return;
        doc->tick(0);
        const auto feed = doc->parameterFeed().current();
        const ui::DevicePanelData *target = nullptr;
        if (feed)
            for (const auto &d : *feed)
                if (d.id == 30)
                    target = &d;
        check(target != nullptr && doc->setDeviceKey(*target, 4, "post_mixer"),
              "bind Return A key while downstream Drum Rack feeding Return A is bypassed");
        const auto before = OpJournal(doc->store()).headSeq();
        const auto enabled = doc->ops().submit(op("device.setEnabled", {{"id", 20}, {"enabled", true}}));
        check(!enabled.ok && OpJournal(doc->store()).headSeq() == before && doc->synchronise() &&
                  doc->store().db().execAndGet("SELECT enabled FROM devices WHERE id=20").getInt() == 0,
              "enabling a bypassed Drum Rack that feeds a sidechain source back into its track is refused");
    }
}
void sidechainListenClearedAcrossReleasePrepare() {
    struct ConstantNode final : Node {
        float amp;
        explicit ConstantNode(float value) : amp(value) {}
        void process(const NodeIo &io) noexcept override {
            for (int c = 0; c < io.channels; ++c)
                std::fill_n(io.out[c] + io.blockOffset, io.frames, amp);
        }
    };
    Fixture f;
    auto &db = f.store->db();
    db.exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','owned-key-fixture','Key fixture');"
            "UPDATE devices SET plugin_ref_id=77 WHERE id=30;");
    const auto file = f.temp.path() / "keys.adi";
    f.store.reset();
    std::string error;
    auto doc = ui::ProjectDocument::open(
        file, false, [](const DeviceRequest &, std::string &) { return std::make_unique<KeyInstance>(); }, error);
    check(doc != nullptr, "open sidechain-listen restart fixture");
    if (!doc)
        return;
    ConstantNode keySignal(0.40f), programmeSignal(0.15f);
    auto &session = doc->session();
    session.setSourcesFor([&](std::int64_t track) {
        if (track == 2) return std::vector<Node *>{&keySignal};
        if (track == 3) return std::vector<Node *>{&programmeSignal};
        return std::vector<Node *>{};
    });
    doc->prepare(48000, 64);
    session.graph().setFadeFrames(0);
    session.transport().play();
    doc->tick(1);
    const auto feed = doc->parameterFeed().current();
    check(feed && !feed->empty(), "sidechain-listen fixture publishes target device");
    if (!feed || feed->empty())
        return;
    const auto target = feed->front();
    check(doc->setDeviceKey(target, 2, "post_mixer"), "connect key track to target device");
    doc->tick(2);
    const auto routed = doc->parameterFeed().current();
    check(routed && !routed->empty() && doc->setDeviceSidechainListen(routed->front(), true),
          "enable S/C Listen on external plug-in");
    std::array<float, 64> left{}, right{};
    std::array<float *, 2> output{left.data(), right.data()};
    AudioIo io;
    io.out = output.data();
    io.numOut = 2;
    io.frames = 64;
    auto renderSample = [&] {
        session.process(io);
        session.process(io);
        return left.back();
    };
    const float whileListening = renderSample();
    check(session.deviceSidechainListen(30) && std::abs(whileListening - 0.80f) < 1e-4f,
          "S/C Listen sums key (0.40) + sidechain-listen output (0.40) = 0.80 before restart");

    doc->release();
    doc->prepare(96000, 64);
    session.graph().setFadeFrames(0);
    session.transport().play();
    doc->tick(3);
    const auto afterRestart = doc->parameterFeed().current();
    const float outputAfterRestart = renderSample();
    check(!session.deviceSidechainListen(30) && afterRestart && !afterRestart->empty() &&
              !afterRestart->front().sidechainListen,
          "S/C Listen reports OFF after audio device release and sample-rate change");
    check(std::abs(outputAfterRestart - 0.55f) < 1e-4f,
          "audio output returns to key (0.40) + programme (0.15) = 0.55 instead of staying stuck on sidechain key");
}
} // namespace
int main() {
    try {
        persistence();
        preparedAndDocument();
        sidechainListenClearedAcrossReleasePrepare();
        for (auto which : {KeyEdit::Move, KeyEdit::MovePre, KeyEdit::Send, KeyEdit::Group, KeyEdit::Tap, KeyEdit::Reopen})
            cyclicEdit(which);
        cyclicDisconnectAndRackEnable();
        resumeRefusedKeyPreparation();
        nativeKeyThroughDeviceCallback(NativeKeyTarget::Eq);
#if ADI_WITH_PD
        nativeKeyThroughDeviceCallback(NativeKeyTarget::Compressor);
        nativeKeyThroughDeviceCallback(NativeKeyTarget::Multiband);
#endif
        for (const auto p : {Precision::Float32, Precision::Float64})
            for (int c : {1, 2})
                for (const auto *tap : {"pre_fx", "post_fx", "post_mixer"})
                    graph(p, c, tap);
    } catch (const std::exception &e) {
        ++failures;
        std::printf("EXCEPTION %s\n", e.what());
    }
    std::printf("device keys: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

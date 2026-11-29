// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/sample_slots.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "juce/builtin_host.hpp"
#include "juce/builtin_samples.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <cstdlib>
#include <new>
namespace {thread_local bool countAllocations=false;int callbackAllocations=0;}
#if defined(__GNUC__) && !defined(__clang__)
#define ADI_TEST_NOINLINE __attribute__((noinline))
#else
#define ADI_TEST_NOINLINE
#endif
ADI_TEST_NOINLINE void* operator new(std::size_t bytes){if(countAllocations)++callbackAllocations;if(void* p=std::malloc(bytes?bytes:1))return p;throw std::bad_alloc();}
ADI_TEST_NOINLINE void* operator new[](std::size_t bytes){return operator new(bytes);}
ADI_TEST_NOINLINE void operator delete(void* p)noexcept{std::free(p);}
ADI_TEST_NOINLINE void operator delete[](void* p)noexcept{std::free(p);}
ADI_TEST_NOINLINE void operator delete(void* p,std::size_t)noexcept{std::free(p);}
ADI_TEST_NOINLINE void operator delete[](void* p,std::size_t)noexcept{std::free(p);}
#undef ADI_TEST_NOINLINE
namespace {
using namespace adi;using namespace adi::device;using namespace adi::engine;
int checks=0,failures=0;
void check(bool ok,const char* text){++checks;if(!ok){++failures;std::printf("FAIL %s\n",text);}}
#if ADI_WITH_PD
void writeSample(const std::filesystem::path& path) {
    std::vector<float> silence(256);audio::WavWriter writer(path,48000,1,audio::WavFormat::Float32);writer.write(silence.data(),256);writer.close();
}
std::unique_ptr<DeviceInstance> load(const char* uid="org.adidaw.builtin.color-cab") {
    rows::PluginRef ref;ref.format="internal";ref.uid=uid;
    DeviceRequest request;request.ref=&ref;std::string error;auto result=makeBuiltinDevice(request,error);
    if(!result)throw std::runtime_error(error);
    return result;
}
float render(DeviceInstance& instance) {
    std::array<std::array<float,64>,2> input{},output{};for(auto& plane:input)plane.fill(0.25f);
    float* in[]={input[0].data(),input[1].data()};float* out[]={output[0].data(),output[1].data()};
    NodeIo io;io.in=in;io.out=out;io.channels=2;io.frames=64;
    audio::CallbackScope callback;
    countAllocations=true;
    for(int block=0;block<40;++block)instance.process(io);
    countAllocations=false;
    return output[0][63];
}
void assignmentAndPlayback() {
    test::TempDirectory directory{"sample_slots","project"};StoreError error{};auto store=Store::create(directory.path()/"song.adi",error);
    if(!store)throw std::runtime_error(toString(error));
    auto& db=store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio'),(9,'master','Main')");
    const auto insert=prepareBuiltinInsert(*store,"org.adidaw.builtin.color-cab",1);check(commitBuiltinInsert(*store,insert).ok,"sample fixture inserts Color Cab through public browser API");
    const auto file=directory.path()/"sample.wav";writeSample(file);
    auto instance=load();instance->prepare(48000,64);ParamOps glue;check(glue.attach(insert.deviceId,*instance),"existing parameter/state glue attaches sample roles");
    check(std::abs(render(*instance)-0.25f)<1e-6f,"empty slot is identity before assignment");
    const auto oldHead=OpJournal(*store).headSeq();const auto prepared=prepareSampleAssignment(*store,insert.deviceId,1,file,48000,7);
    if(!prepared.ok)std::printf("prepare: %s\n",prepared.error.c_str());
    check(prepared.ok && prepared.blobs.size()==2 && prepared.requests.size()==3 && OpJournal(*store).headSeq()==oldHead &&
        db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 && db.execAndGet("SELECT count(*) FROM state_blobs").getInt()==0,
        "preparation imports/decodes/designs and captures empty baseline with no project writes");
    const auto committed=commitSampleAssignment(*store,prepared);if(!committed.ok)std::printf("commit: %s\n",committed.error.c_str());
    check(committed.ok && History(*store).nextUndo()->opCount==3 && History(*store).nextUndo()->label=="Assign device sample","import and slot state are one undo step");
    for(const auto& request:prepared.requests)if(request.opType=="device.loadState")glue.appliedState(*store,request.payload,0);
    check(std::abs(render(*instance))<1e-6f,"assigned derived silent profile changes real native processing");
    const auto saved=instance->saveState("sample:1");const auto state=Payload::from_cbor(saved);
    check(state.at("mediaHash").get<std::string>().size()==64 && state.at("derived").contains("target") && state.at("source_f32le").is_binary(),
        "state keeps media identity, derived profile and rate-portable source backup");
    auto first=SnapshotBuilder::fromStore(*store);auto shared=SnapshotBuilder::fromStore(*store,*first);
    check(first->sampleSlots.size()==1 && !first->sampleSlots[0]->empty && !first->sampleSlots[0]->missing && first->sampleSlots[0]->hasDerivedState &&
        first->sampleSlots[0]->mediaId==prepared.mediaId && first->sampleSlots[0]->name=="Impulse" && first->sampleSlots[0]==shared->sampleSlots[0],
        "snapshot exposes complete assigned slot and structurally shares unchanged metadata");
    std::filesystem::remove(file);auto missing=SnapshotBuilder::fromStore(*store,*first);
    check(missing->sampleSlots[0]->missing && !first->sampleSlots[0]->missing && missing->sampleSlots[0]!=first->sampleSlots[0],"missing original marks new snapshot without mutating old frames");
    auto restored=load();restored->prepare(44100,64);
    check(restored->loadState("sample:1",saved) && std::abs(render(*restored))<1e-6f,"derived state and rate-portable backup restore sound without the missing original at another engine rate");
    auto malformed=state;malformed["source_f32le"]=Payload::binary({0,0,128,127});
    check(!instance->loadState("sample:1",Payload::to_cbor(malformed)) && instance->saveState("sample:1")==saved,"nonfinite sample backup refuses atomically");
    malformed=state;malformed["slot"]=2;
    check(!instance->loadState("sample:1",Payload::to_cbor(malformed)) && !instance->loadState("sample:2",saved),"slot identity and role must match declarations");
    malformed=state;malformed["future"]={{"kept",true}};
    check(instance->loadState("sample:1",Payload::to_cbor(malformed)) && Payload::from_cbor(instance->saveState("sample:1")).at("future")==malformed.at("future"),"sample state retains future opaque fields");
    const auto logged=OpJournal(*store).recent(3);
    check(History(*store).undo().ok && db.execAndGet("SELECT count(*) FROM plugin_state").getInt()==0 && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0,
        "undo restores original absent media and state rows");
    for(const auto& op:logged)if(op.opType=="device.loadState" && op.inverse)glue.appliedState(*store,*op.inverse,1);
    check(std::abs(render(*instance)-0.25f)<1e-6f,"undo's captured empty baseline clears the live sample as well as SQL");
    check(History(*store).redo().ok,"sample assignment redo restores content-addressed references");
    for(const auto& request:prepared.requests)if(request.opType=="device.loadState")glue.appliedState(*store,request.payload,2);
    check(std::abs(render(*instance))<1e-6f,"redo restores the sample without file access");
    writeSample(file);const auto again=prepareSampleAssignment(*store,insert.deviceId,1,file,48000,8);
    check(again.ok && again.mediaId==prepared.mediaId && again.requests.size()==1,"same media content deduplicates and existing baseline is not repeated");
    auto poolChanged=SnapshotBuilder::fromStore(*store,*first);
    db.exec("UPDATE media_files SET missing=1");auto flagged=SnapshotBuilder::fromStore(*store,*poolChanged);
    check(flagged->sampleSlots[0]->missing && !poolChanged->sampleSlots[0]->missing,"pool missing flag changes sharing even while the locator exists");
    db.exec("UPDATE media_files SET missing=0");
    db.exec("UPDATE plugin_refs SET uid='org.adidaw.builtin.utility'");auto wrongUid=SnapshotBuilder::fromStore(*store,*poolChanged);
    check(!wrongUid->sampleSlots[0]->problem.empty() && wrongUid->sampleSlots[0]!=poolChanged->sampleSlots[0],"cached state metadata still validates changed device UID");
    db.exec("UPDATE plugin_refs SET uid='org.adidaw.builtin.color-cab'");
    const auto clear=prepareSampleClear(*store,insert.deviceId,1);check(clear.ok && commitSampleAssignment(*store,clear).ok,"clear slot is an ordinary undoable state op");
    for(const auto& request:clear.requests)glue.appliedState(*store,request.payload,3);
    check(std::abs(render(*instance)-0.25f)<1e-6f && SnapshotBuilder::fromStore(*store)->sampleSlots[0]->empty,"clear restores identity and snapshot empty state");
    const auto stale=commitSampleAssignment(*store,again);check(!stale.ok && stale.stale,"stale prepared assignment refuses after another edit");
    check(!prepareSampleAssignment(*store,insert.deviceId,2,file,48000,9).ok && !prepareSampleAssignment(*store,999,1,file,48000,9).ok,
        "undeclared slot and missing device refuse before import");
    check(callbackAllocations==0,"assigned, missing-file, cleared and restored sample processing allocate nothing");
    {
        audio::CallbackScope callback;
        const auto denied=prepareSampleClear(*store,insert.deviceId,1);const auto deniedCommit=commitSampleAssignment(*store,clear);
        check(!denied.ok && !deniedCommit.ok,"sample command preparation and commit refuse on callback before SQLite");
    }
    check(audio::callbackFileIo.load(std::memory_order_relaxed)==0,"all live processing and undo/redo perform no callback file IO");
}
// SC-482: the floats OneShot's slot holds now, interleaved.
std::vector<float> slotAudio(Store& store, std::int64_t device) {
    SQLite::Statement row(store.db(), "SELECT state_hash FROM plugin_state WHERE device_id=? AND stream_role='sample:1'");
    row.bind(1, device);
    if (!row.executeStep()) return {};
    const auto blob = store.getStateBlob(row.getColumn(0).getString());
    if (!blob) return {};
    std::vector<std::uint8_t> bytes;
    for (const auto b : *blob) bytes.push_back(static_cast<std::uint8_t>(b));
    const auto state = Payload::from_cbor(bytes);
    const auto& raw = state.at("source_f32le").get_binary();
    std::vector<float> values(raw.size() / 4);
    for (std::size_t i = 0; i < values.size(); ++i) {
        std::uint32_t bits = 0;
        for (unsigned k = 0; k < 4; ++k) bits |= static_cast<std::uint32_t>(raw[i * 4 + k]) << (8 * k);
        values[i] = std::bit_cast<float>(bits);
    }
    return values;
}
double storedParam(Store& store, std::int64_t device, const char* id) {
    SQLite::Statement row(store.db(), "SELECT normalized_value FROM plugin_params WHERE device_id=? AND param_id=?");
    row.bind(1, device);
    row.bind(2, id);
    return row.executeStep() ? row.getColumn(0).getDouble() : -1;
}
void rePitchClipAssignment() {
    test::TempDirectory directory{"sample_slots", "re-pitch"};
    StoreError error{};
    auto store = Store::create(directory.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'midi','Keys'),(2,'audio','Source'),(9,'master','Main')");
    const auto file = directory.path() / "Affine.wav";
    constexpr std::int64_t fileFrames = 48000;
    constexpr auto quarter = textproj::kPPQ;
    {
        std::vector<float> ramp(static_cast<std::size_t>(fileFrames));
        for (std::size_t frame = 0; frame < ramp.size(); ++frame)
            ramp[frame] = static_cast<float>(frame) / 64000.f;
        audio::WavWriter writer(file, 48000, 1, audio::WavFormat::Float32);
        writer.write(ramp.data(), static_cast<std::uint32_t>(ramp.size()));
        writer.close();
    }
    const auto initial = prepareSampleInstrument(*store, 1, file, 48000, 7);
    if (!commitSampleAssignment(*store, initial).ok) throw std::runtime_error("OneShot fixture could not load the ramp");
    const auto device = initial.deviceId;

    ClipNode clip;
    clip.id = 7;
    clip.posTicks = 2 * quarter;
    clip.lengthTicks = 2 * quarter;
    clip.contentOffsetTicks = quarter / 2;
    clip.audio.emplace();
    clip.audio->mediaId = initial.mediaId;
    clip.audio->sourceStartFrames = 6000;
    clip.audio->sourceLengthFrames = 24000;
    clip.audio->warpEnabled = true;
    clip.audio->warpMode = "re-pitch";
    const std::array markers{WarpMarker{0, 0}, WarpMarker{24000, 2 * quarter}};
    clip.audio->warpMarkers = audio::writeWarpMap(markers, 24000).bytes;
    {
        SQLite::Statement clipRow(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,content_offset_ticks) "
                                      "VALUES(7,2,'audio',?,?,?)");
        clipRow.bind(1, clip.posTicks);
        clipRow.bind(2, clip.lengthTicks);
        clipRow.bind(3, clip.contentOffsetTicks);
        clipRow.exec();
        SQLite::Statement audioRow(db, "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,"
                                       "warp_enabled,warp_mode,warp_markers) VALUES(7,?,6000,24000,1,'re-pitch',?)");
        audioRow.bind(1, initial.mediaId);
        audioRow.bind(2, clip.audio->warpMarkers->data(), static_cast<int>(clip.audio->warpMarkers->size()));
        audioRow.exec();
        SQLite::Statement endMarker(db, "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
        endMarker.bind(1, 3 * quarter / 2);
        endMarker.exec();
    }

    auto instrument = load("org.adidaw.builtin.oneshot");
    const auto prepared = prepareOneShotClip(*store, device, *instrument, clip, nullptr, 48000, 8);
    if (!prepared.ok) std::printf("Re-Pitch assignment: %s\n", prepared.error.c_str());
    check(commitSampleAssignment(*store, prepared).ok && History(*store).nextUndo()->label == "Load Audio Clip into OneShot",
          "two Re-Pitch endpoints and the source bounds transfer as one Undo step");
    check(storedParam(*store, device, "81") == 1. && storedParam(*store, device, "82") == 4. / 256. &&
              storedParam(*store, device, "83") == .5 &&
              storedParam(*store, device, "2") == .25 && storedParam(*store, device, "3") == .5,
          "a two-beat source window maps to the whole-file four-beat fit and explicit End");

    const auto renderAt = [&](double bpm, int key, double laterTempo = 0., bool beatSlice = false, bool disableWarp = false) {
        auto player = load("org.adidaw.builtin.oneshot");
        player->prepare(48000, 64);
        SQLite::Statement state(store->db(), "SELECT stream_role,state_hash FROM plugin_state WHERE device_id=? ORDER BY stream_role");
        state.bind(1, device);
        while (state.executeStep()) {
            const auto blob = store->getStateBlob(state.getColumn(1).getString());
            if (!blob) throw std::runtime_error("missing OneShot source state");
            std::vector<std::uint8_t> bytes;
            for (const auto byte : *blob) bytes.push_back(static_cast<std::uint8_t>(byte));
            check(player->loadState(state.getColumn(0).getString(), bytes), "restore the imported OneShot source state");
        }
        SQLite::Statement parameters(store->db(), "SELECT param_id,normalized_value FROM plugin_params WHERE device_id=?");
        parameters.bind(1, device);
        while (parameters.executeStep())
            check(player->setParam(parameters.getColumn(0).getString(),
                      ParamValue::fromNormalized(parameters.getColumn(1).getDouble())),
                  "restore each imported OneShot control");
        player->setParam("18", ParamValue::fromNormalized(.5));
        player->setParam("27", ParamValue::fromNormalized(0.));
        if (beatSlice) {
            player->setParam("1", ParamValue::fromNormalized(1.));
            player->setParam("12", ParamValue::fromNormalized(1. / 3.));
            player->setParam("14", ParamValue::withReal(0., .5));
        }
        std::array<float, 64> left{}, right{};
        float* out[]{left.data(), right.data()};
        const Event note{0, EventType::NoteOn, 0, static_cast<std::uint16_t>(key), 1, 0, 1};
        TransportInfo transport;
        transport.bpm = bpm;
        NodeIo io{};
        io.out = out; io.channels = 2; io.frames = 64; io.transport = &transport; io.events = {&note, 1};
        std::vector<float> rendered(24064);
        for (std::size_t at = 0; at < rendered.size(); at += left.size()) {
            if (at == 6400 && laterTempo > 0.) transport.bpm = laterTempo;
            if (at == 6400 && disableWarp) player->setParam("81", ParamValue::fromNormalized(0.));
            countAllocations = true;
            player->process(io);
            countAllocations = false;
            std::copy(left.begin(), left.end(), rendered.begin() + static_cast<std::ptrdiff_t>(at));
            io.events = {};
        }
        return rendered;
    };
    const auto normal = renderAt(120., 60);
    const auto twiceTempo = renderAt(240., 72);
    check(std::abs(normal[400] - 12200.f / 64000.f) < 1e-6f &&
              std::abs(twiceTempo[400] - 12400.f / 64000.f) < 1e-6f &&
              normal[23999] > 0.f && normal[24000] == 0.f &&
              twiceTempo[11999] > 0.f && twiceTempo[12000] == 0.f,
          "the trimmed one-quarter passage plays at the note clock's tempo and pitch follows Re-Pitch rate");

    auto unsupported = clip;
    unsupported.audio->warpMode = "beats";
    auto nonAffine = clip;
    const std::array interior{WarpMarker{0, 0}, WarpMarker{9000, quarter}, WarpMarker{24000, 2 * quarter}};
    nonAffine.audio->warpMarkers = audio::writeWarpMap(interior, 24000).bytes;
    auto mismatched = clip;
    const std::array shortMap{WarpMarker{0, 0}, WarpMarker{22000, 2 * quarter}};
    mismatched.audio->warpMarkers = audio::writeWarpMap(shortMap, 22000).bytes;
    const auto head = OpJournal(*store).headSeq();
    check(!prepareOneShotClip(*store, device, *instrument, unsupported, nullptr, 48000, 9).ok &&
              !prepareOneShotClip(*store, device, *instrument, mismatched, nullptr, 48000, 9).ok &&
              OpJournal(*store).headSeq() == head,
          "other Warp modes and mismatched source coverage refuse without changing the device");
    auto looped = clip;
    looped.loopEnabled = true;
    looped.loopStartTicks = 3 * quarter / 4;
    looped.loopLengthTicks = 3 * quarter / 4;
    const auto loopPlan = prepareOneShotClip(*store, device, *instrument, looped, nullptr, 48000, 9);
    check(loopPlan.ok && std::any_of(loopPlan.requests.begin(), loopPlan.requests.end(), [](const auto& request) {
              return request.opType == "device.setParam" && request.payload.at("param") == "6" &&
                     std::abs(request.payload.at("real").template get<double>() - 75.) < 1e-9;
          }), "Re-Pitch preserves the loop's separate start inside the clip window");

    const auto roleHash = [&](const char* role) {
        SQLite::Statement saved(store->db(), "SELECT state_hash FROM plugin_state WHERE device_id=? AND stream_role=?");
        saved.bind(1, device);
        saved.bind(2, role);
        return saved.executeStep() ? saved.getColumn(0).getString() : std::string{};
    };
    const auto originalSampleHash = roleHash("sample:1");
    const auto mapped = prepareOneShotClip(*store, device, *instrument, nonAffine, nullptr, 48000, 9);
    if (!mapped.ok) std::printf("piecewise Re-Pitch assignment: %s\n", mapped.error.c_str());
    check(commitSampleAssignment(*store, mapped).ok && !roleHash(kOneShotWarpRole).empty() &&
              roleHash("sample:1") == originalSampleHash,
          "interior Warp markers persist separately without rewriting the sample");
    const auto storedMap = store->getStateBlob(roleHash(kOneShotWarpRole));
    std::vector<std::uint8_t> mapBytes;
    if (storedMap)
        for (const auto byte : *storedMap) mapBytes.push_back(static_cast<std::uint8_t>(byte));
    if (mapBytes.empty()) throw std::runtime_error("the OneShot Warp fixture did not keep its map");
    const auto decoded = readOneShotWarp(Payload::from_cbor(mapBytes));
    check(decoded.sourceStart == 6000 && decoded.sourceLength == 24000 &&
              audio::readWarpMap(std::as_bytes(std::span(decoded.encoded)), 24000).markers ==
                  std::vector<WarpMarker>(interior.begin(), interior.end()),
          "the saved source-relative map keeps its editable interior marker exactly");
    const auto shaped = renderAt(120., 60);
    const auto fastShape = renderAt(240., 72);
    const auto atFrame = [](float value, double frame) {return std::abs(value - frame / 64000.) < 1.e-6;};
    check(atFrame(shaped[400], 10650.) && atFrame(shaped[12000], 15000.) &&
              atFrame(shaped[12400], 15250.) && shaped[24000] == 0.f &&
              atFrame(fastShape[200], 10650.) && atFrame(fastShape[6200], 15250.) && fastShape[12000] == 0.f,
          "Re-Pitch plays both sides of the interior anchor at their own tempo and rate");
    const auto switched = renderAt(120., 60, 240.);
    check(switched[6399] == shaped[6399] && switched[6400] == shaped[6400] &&
              atFrame(switched[6500], 12975.) && switched[15199] > 0.f && switched[15200] == 0.f,
          "changing song tempo during the note keeps the current source position and changes its ensuing rate");
    const auto switchedOff = renderAt(120., 60, 0., false, true);
    check(switchedOff[6399] == shaped[6399] && atFrame(switchedOff[6400], 12900.) &&
              atFrame(switchedOff[6500], 13000.),
          "turning Warp off keeps an already sounding note at its current physical source frame");
    const auto beatSlice = renderAt(120., 37, 0., true);
    check(atFrame(beatSlice[400], 15250.) && beatSlice[12000] == 0.f,
          "Beat Slice starts at the interior marker's mapped half-quarter rather than a source-frame division");
    StoreError reopenedError{};
    store.reset();
    store = Store::open(directory.path() / "song.adi", reopenedError);
    if (!store) throw std::runtime_error(toString(reopenedError));
    check(renderAt(120., 60) == shaped && callbackAllocations == 0,
          "reopening restores the non-affine voice exactly and playback allocates nothing");
    looped.audio->warpMarkers = nonAffine.audio->warpMarkers;
    const auto mappedLoop = prepareOneShotClip(*store, device, *instrument, looped, nullptr, 48000, 10);
    check(commitSampleAssignment(*store, mappedLoop).ok, "the interior-marker loop assignment succeeds");
    const auto repeated = renderAt(120., 60);
    check(atFrame(repeated[24016], 12756.) && History(*store).undo().ok && renderAt(120., 60) == shaped,
          "a piecewise loop wraps by musical position and Undo restores one-pass playback");

    auto unwarped = clip;
    unwarped.audio->warpEnabled = false;
    unwarped.contentOffsetTicks = 0;
    unwarped.lengthTicks = quarter;
    const auto plain = prepareOneShotClip(*store, device, *instrument, unwarped, nullptr, 48000, 10);
    check(commitSampleAssignment(*store, plain).ok && storedParam(*store, device, "81") == 0. &&
              roleHash(kOneShotWarpRole).empty() &&
              History(*store).undo().ok && storedParam(*store, device, "81") == 1. &&
              renderAt(120., 60) == shaped,
          "an unwarped import clears the independent map and one Undo restores the prior warped sound");
    check(History(*store).undo().ok && roleHash(kOneShotWarpRole).empty() && renderAt(120., 60) == normal,
          "Undo of the interior map restores the exact prior affine behavior");
    check(History(*store).undo().ok && storedParam(*store, device, "81") == -1.,
          "one Undo removes the imported map controls from the original device state");
}
// SC-482: Simpler's Reverse and Crop make a changed copy of OneShot's sample, a
// new file beside the original, each one Undo step.
void reverseAndCrop() {
    test::TempDirectory directory{"sample_slots", "processed"};
    StoreError error{};
    auto store = Store::create(directory.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'midi','Keys'),(9,'master','Main')");
    // A stereo ramp, 400 frames: left rises, right falls.
    const auto file = directory.path() / "Ramp.wav";
    {
        std::vector<float> ramp(800);
        for (std::size_t i = 0; i < 400; ++i) {
            ramp[2 * i] = static_cast<float>(i) / 400.f;
            ramp[2 * i + 1] = -static_cast<float>(i) / 400.f;
        }
        audio::WavWriter writer(file, 48000, 2, audio::WavFormat::Float32);
        writer.write(ramp.data(), 400);
        writer.close();
    }
    const auto loaded = prepareSampleInstrument(*store, 1, file, 48000, 7);
    if (!loaded.ok) std::printf("load: %s\n", loaded.error.c_str());
    check(loaded.ok && commitSampleAssignment(*store, loaded).ok, "OneShot loads a stereo ramp");
    const auto device = loaded.deviceId;
    const auto original = slotAudio(*store, device);
    check(original.size() == 800, "its slot holds both channels");
    const auto reversed = prepareSampleReverse(*store, device, 1, 48000, 8);
    if (!reversed.ok) std::printf("reverse: %s\n", reversed.error.c_str());
    check(reversed.ok && commitSampleAssignment(*store, reversed).ok &&
              History(*store).nextUndo()->label == "Reverse Sample",
          "Reverse is one Undo step");
    const auto backward = slotAudio(*store, device);
    bool mirrored = backward.size() == original.size();
    for (std::size_t f = 0; mirrored && f < 400; ++f)
        mirrored = backward[2 * f] == original[2 * (399 - f)] && backward[2 * f + 1] == original[2 * (399 - f) + 1];
    check(mirrored, "Reverse turns the sample around, each channel its own");
    check(std::filesystem::exists(directory.path() / "Samples" / "Processed" / "Reverse" / "Ramp Reverse.wav") &&
              std::filesystem::exists(file) && db.execAndGet("SELECT count(*) FROM media_files").getInt() == 2,
          "the copy is a new file in Samples/Processed/Reverse; the original and its media row stay");
    check(History(*store).undo().ok && slotAudio(*store, device) == original, "Undo brings the original back");
    // Crop: Start 25 % and End 75 % are frames 100 to 300.
    std::vector<OpRequest> region(2);
    for (std::size_t i = 0; i < 2; ++i) {
        region[i].opType = "device.setParam";
        region[i].label = "Region";
        region[i].targetKind = "device";
        region[i].targetId = device;
        region[i].payload = {{"dev", device}, {"param", i == 0 ? "2" : "3"}, {"norm", i == 0 ? .25 : .75},
                             {"real", i == 0 ? 25. : 75.}};
    }
    check(OpJournal(*store).commit(region, CommitOptions{}).ok, "Start 25 % and End 75 %");
    const auto cropped = prepareSampleCrop(*store, device, 1, 48000, 9);
    if (!cropped.ok) std::printf("crop: %s\n", cropped.error.c_str());
    check(cropped.ok && commitSampleAssignment(*store, cropped).ok &&
              History(*store).nextUndo()->label == "Crop Sample",
          "Crop is one Undo step");
    const auto cut = slotAudio(*store, device);
    check(cut.size() == 400 && cut.front() == original[200] && cut[1] == original[201] &&
              cut[398] == original[598] && cut[399] == original[599],
          "Crop keeps the region between Start and End");
    check(storedParam(*store, device, "2") == 0 && storedParam(*store, device, "3") == 1,
          "and moves Start to 0 % and End to 100 %, so the same region plays");
    check(std::filesystem::exists(directory.path() / "Samples" / "Processed" / "Crop" / "Ramp Crop.wav"),
          "the cropped copy is a new file in Samples/Processed/Crop");
    check(History(*store).undo().ok && slotAudio(*store, device) == original &&
              storedParam(*store, device, "2") == .25 && storedParam(*store, device, "3") == .75,
          "Undo brings the whole sample and its region back");
    check(!prepareSampleReverse(*store, 999, 1, 48000, 10).ok, "a missing device refuses");
    // SC-482: slices placed by hand. Key 36 plays from 0, 37 from the first
    // marker; on the ramp a slice's first output sample is its frame / 400.
    const auto stateHash = [&](const char* role) {
        SQLite::Statement row(store->db(),
                              "SELECT state_hash FROM plugin_state WHERE device_id=? AND stream_role=?");
        row.bind(1, device);
        row.bind(2, role);
        return row.executeStep() ? row.getColumn(0).getString() : std::string{};
    };
    const auto storedBytes = [&](const char* role) {
        const auto blob = store->getStateBlob(stateHash(role));
        std::vector<std::uint8_t> bytes;
        if (blob)
            for (const auto byte : *blob) bytes.push_back(static_cast<std::uint8_t>(byte));
        return bytes;
    };
    const auto markerPlayer = [&] {
        auto voice = load("org.adidaw.builtin.oneshot");
        // Slice by Manual, Mono; no snap, filter or fade in; full level.
        const std::array<std::pair<const char*, double>, 7> settings{{
            {"1", 1.}, {"12", 1.}, {"8", 0.}, {"27", 0.}, {"25", 0.}, {"41", 1.}, {"18", .5}}};
        for (const auto& [id, value] : settings)
            check(voice->setParam(id, ParamValue::fromNormalized(value)), "OneShot marker test controls");
        voice->prepare(48000, 64);
        return voice;
    };
    const auto renderKey = [](DeviceInstance& voice, int key) {
        std::array<float, 64> left{}, right{};
        float* out[]{left.data(), right.data()};
        const Event note{0, EventType::NoteOn, 0, static_cast<std::uint16_t>(key), 1, 0, 1};
        NodeIo io;
        io.out = out;
        io.channels = 2;
        io.frames = 64;
        io.events = {&note, 1};
        audio::CallbackScope callback;
        countAllocations = true;
        voice.process(io);
        const auto result = left[0];
        io.events = {};
        for (int block = 0; block < 7; ++block) voice.process(io);
        countAllocations = false;
        return result;
    };
    const auto playKey = [&](int key, bool transients = false) {
        auto voice = markerPlayer();
        if (transients)
            check(voice->setParam("12", ParamValue::fromNormalized(2. / 3.)), "select Transient mode");
        const auto markers = storedBytes(kOneShotSlicesRole);
        // Session reads sample then slices on reopen. The opposite order is
        // covered below with the same persisted bytes.
        if (!voice->loadState("sample:1", storedBytes("sample:1")) ||
            (!markers.empty() && !voice->loadState(kOneShotSlicesRole, markers))) return -1.f;
        return renderKey(*voice, key);
    };
    const auto heard = [](float actual, float expected) { return std::abs(actual - expected) < 1e-6f; };
    // An older project authored its markers inside the sample's PCM payload.
    // Install that payload as the earlier writer would and open it unchanged.
    auto legacyState = Payload::from_cbor(storedBytes("sample:1"));
    legacyState["slices"] = std::vector<std::size_t>{60};
    auto legacyBytes = Payload::to_cbor(legacyState);
    const auto legacyHash = media::blake3Bytes(std::as_bytes(std::span(legacyBytes)));
    auto legacy = prepareSampleAssignment(*store, device, 1, file, 48000, 10);
    if (!legacyHash || !legacy.ok || legacy.blobs.empty() || legacy.requests.empty())
        throw std::runtime_error("cannot install the legacy OneShot fixture");
    legacy.blobs.back() = {legacyHash.hex, std::move(legacyBytes)};
    legacy.requests.back().payload["hash"] = legacyHash.hex;
    check(commitSampleAssignment(*store, legacy).ok && heard(playKey(37), .15f),
          "a project with embedded markers still plays its saved positions");
    const auto legacySampleHash = stateHash("sample:1");
    const std::array<std::size_t, 1> firstTransient{200};
    const auto firstOverride = prepareSampleSlices(*store, device, 1, firstTransient, OneShotSliceMode::Transient);
    check(commitSampleAssignment(*store, firstOverride).ok && heard(playKey(37, true), .5f) &&
              heard(playKey(37), .15f) && stateHash("sample:1") == legacySampleHash,
          "the first Transient override retains legacy Manual positions without rewriting the sample");
    check(History(*store).undo().ok && playKey(37, true) == 0.f && heard(playKey(37), .15f),
          "undo removes Transient overrides but keeps the old Manual positions");
    auto live = markerPlayer();
    check(live->loadState("sample:1", storedBytes("sample:1")), "live player restores legacy sample");
    ParamOps markerReplay;
    check(markerReplay.attach(device, *live), "OneShot's separate state role attaches to the state delivery");
    const auto deliver = [&](const PreparedSampleAssignment& assignment) {
        for (const auto& request : assignment.requests)
            if (request.opType == "device.loadState")
                markerReplay.appliedState(*store, request.payload, 0);
    };
    const auto undoLive = [&](int count) {
        const auto latest = OpJournal(*store).recent(count);
        if (!History(*store).undo().ok) return false;
        for (const auto& op : latest)
            if (op.opType == "device.loadState" && op.inverse)
                markerReplay.appliedState(*store, *op.inverse, 0);
        return true;
    };
    const std::array<std::size_t, 3> marks{300, 100, 100};
    const auto placed = prepareSampleSlices(*store, device, 1, marks);
    if (!placed.ok) std::printf("slices: %s\n", placed.error.c_str());
    check(placed.ok && placed.requests.size() == 1 && placed.blobs.size() == 1 &&
              placed.blobs.front().bytes.size() <= kOneShotSlicesMaxBytes &&
              placed.requests.front().payload.at("role") == kOneShotSlicesRole &&
              commitSampleAssignment(*store, placed).ok && History(*store).nextUndo()->label == "Edit Slices" &&
              stateHash("sample:1") == legacySampleHash,
          "placing slices stores only a compact state role, in one Undo step");
    deliver(placed);
    check(heard(renderKey(*live, 37), .25f), "the new role publishes immediately to the live instrument");
    check(undoLive(1) && stateHash(kOneShotSlicesRole).empty() && heard(renderKey(*live, 37), .15f),
          "undo of the first role edit restores legacy sound on the live instance");
    check(History(*store).redo().ok, "redo restores the separate role");
    deliver(placed);
    check(heard(renderKey(*live, 37), .25f), "redo returns the new marker without rewriting its sample");
    auto reverseOrder = markerPlayer();
    check(reverseOrder->loadState(kOneShotSlicesRole, storedBytes(kOneShotSlicesRole)) &&
              reverseOrder->loadState("sample:1", storedBytes("sample:1")) &&
              heard(renderKey(*reverseOrder, 37), .25f),
          "the marker role also restores before its sample");
    auto invalid = Payload::from_cbor(storedBytes(kOneShotSlicesRole));
    invalid["frames"] = std::vector<std::size_t>{400};
    check(!live->loadState(kOneShotSlicesRole, Payload::to_cbor(invalid)) && heard(renderKey(*live, 37), .25f),
          "an invalid live marker role leaves the previous sample and markers in force");
    check(playKey(36) == 0.f && heard(playKey(37), .25f) && heard(playKey(38), .75f) && playKey(39) == 0.f,
          "Slice by Manual plays the markers placed, in order, each once");
    const auto removed = prepareSampleSlices(*store, device, 1, {});
    check(commitSampleAssignment(*store, removed).ok && playKey(37) == 0.f &&
              stateHash("sample:1") == legacySampleHash && History(*store).undo().ok,
          "an explicitly empty marker role clears embedded markers without changing the sample");
    const std::array<std::size_t, 2> moved{200, 300};
    check(commitSampleAssignment(*store, prepareSampleSlices(*store, device, 1, moved)).ok && heard(playKey(37), .5f),
          "moving a marker moves its slice");
    const std::array<std::size_t, 1> deleted{300};
    check(commitSampleAssignment(*store, prepareSampleSlices(*store, device, 1, deleted)).ok && heard(playKey(37), .75f),
          "deleting a marker joins its slice to the one before");
    const std::array<std::size_t, 1> past{400};
    check(!prepareSampleSlices(*store, device, 1, past).ok, "a marker past the sample's end refuses");
    check(History(*store).undo().ok && heard(playKey(37), .5f), "Undo puts the deleted marker back");
    check(stateHash("sample:1") == legacySampleHash, "moving, deleting and Undo keep the sample blob hash");
    const auto replacement = prepareSampleAssignment(*store, device, 1, file, 48000, 11);
    check(commitSampleAssignment(*store, replacement).ok && stateHash(kOneShotSlicesRole).empty() &&
              playKey(37) == 0.f && History(*store).undo().ok && heard(playKey(37), .5f),
          "same-source replacement clears the role in one undo step and Undo restores markers");
    const auto cleared = prepareSampleClear(*store, device, 1);
    check(commitSampleAssignment(*store, cleared).ok && stateHash(kOneShotSlicesRole).empty() &&
              playKey(36) == 0.f && History(*store).undo().ok && heard(playKey(37), .5f),
          "clearing the sample clears the role in the same Undo step");
    // The parity list's test for hand-placed slices: the project closed and
    // opened again plays each key from the marker stored for it.
    store.reset();
    store = Store::open(directory.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    check(playKey(36) == 0.f && heard(playKey(37), .5f) && heard(playKey(38), .75f) && playKey(39) == 0.f,
          "the hand-placed slices play from their markers after the project is opened again");
    check(stateHash("sample:1") == legacySampleHash && callbackAllocations == 0,
          "reopening keeps the old PCM blob and live marker playback allocates nothing");
    const std::array<std::size_t, 1> reopenTransient{100};
    const auto transient = prepareSampleSlices(*store, device, 1, reopenTransient, OneShotSliceMode::Transient);
    check(commitSampleAssignment(*store, transient).ok &&
              readOneShotSlices(Payload::from_cbor(storedBytes(kOneShotSlicesRole))).transientFrames ==
                  std::vector<std::size_t>{100},
          "Transient positions round-trip in their own list in the same small role");
    store.reset();
    store = Store::open(directory.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    check(heard(playKey(37, true), .25f) && heard(playKey(37), .5f) && stateHash("sample:1") == legacySampleHash,
          "reopening retains Transient and Manual playback independently");
    // SC-482: Normalize. The ramp's loudest sample is 399/400 (either
    // channel), so Sample gain (canvas id 17, -48..24 dB) rises to
    // -20 log10(0.9975) dB; the sample and every other control stay.
    const auto beforeNormalize = slotAudio(*store, device);
    const auto normalized = prepareSampleNormalize(*store, device, 1);
    if (!normalized.ok) std::printf("normalize: %s\n", normalized.error.c_str());
    check(normalized.ok && commitSampleAssignment(*store, normalized).ok &&
              History(*store).nextUndo()->label == "Normalize Sample Gain",
          "Normalize is one Undo step");
    const double want = (-20. * std::log10(static_cast<double>(399.f / 400.f)) + 48.) / 72.;
    check(std::abs(storedParam(*store, device, "17") - want) < 1e-12 &&
              slotAudio(*store, device) == beforeNormalize,
          "Normalize raises Sample gain so the loudest sample reaches 0 dBFS, the sample untouched");
    check(History(*store).undo().ok && std::abs(storedParam(*store, device, "17") - want) > 1e-6,
          "Undo puts Sample gain back");
    check(!prepareSampleNormalize(*store, 999, 1).ok, "Normalize on a missing device refuses");
}
#endif
void callbackRefusal() {
    bool refused=false;audio::CallbackScope callback;
    try{(void)restoreBuiltinSample(emptyBuiltinSample("org.adidaw.builtin.color-cab",1),48000);}catch(const std::exception&){refused=true;}
    check(refused,"sample preparation refuses on audio thread before IO");
}
}
int main(){try{
#if ADI_WITH_PD
assignmentAndPlayback();
rePitchClipAssignment();
reverseAndCrop();
#endif
callbackRefusal();}catch(const std::exception& exception){countAllocations=false;check(false,exception.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}

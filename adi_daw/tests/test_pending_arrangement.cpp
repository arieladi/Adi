// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/io_audit.hpp"
#include "adi/digest.hpp"
#include "adi/engine/pending_arrangement.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <future>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
int failures = 0;
void check(bool valid, const char* name) {
    if (!valid) {
        std::printf("FAIL %s\n", name);
        ++failures;
    }
}
void writeWave(const fs::path& path, float value) {
    audio::WavWriter writer(path, 48000, 1, audio::WavFormat::Float32);
    std::array<float, 4096> samples;
    samples.fill(value);
    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    writer.close();
}
bool plays(engine::Session& session, float value) {
    session.transport().locate(0);
    session.transport().play();
    auto* clips = session.clips();
    if (!clips || !clips->prime()) return false;
    std::array<float, 64> left{}, right{};
    float* out[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = out;
    io.numOut = 2;
    io.frames = 64;
    const auto before = audio::callbackFileIo.load();
    session.process(io);
    return before == audio::callbackFileIo.load() && left == right &&
        std::ranges::all_of(left, [value](float sample) { return sample == value; });
}
struct Gate {
    explicit Gate(std::promise<void>& opened) : opened_(opened) {}
    ~Gate() { release(); }
    void release() noexcept {
        if (!released_) {
            released_ = true;
            opened_.set_value();
        }
    }
private:
    std::promise<void>& opened_;
    bool released_ = false;
};
OpRequest op(const char* name, Payload payload) {
    OpRequest request;
    request.opType = name;
    request.payload = std::move(payload);
    return request;
}
void previewWhileHashIsBlocked(const fs::path& folder) {
    StoreError storeError{};
    auto store = Store::createEmpty(folder / "Song.adi", storeError);
    if (!store) throw std::runtime_error("create pending Arrangement project");
    store->db().exec("INSERT INTO project(id,name) VALUES(1,'Pending');"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                     "(1,'audio','Audio',0),(9,'master','Main',1)");
    const auto path = folder / "Incoming.wav";
    writeWave(path, 0.25f);
    std::error_code error;
    const auto pending = media::capturePendingWaveform(path, error);
    if (!pending) throw std::runtime_error(error.message());
    const auto placement = std::make_shared<const engine::PendingArrangementClip>(
        engine::PendingArrangementClip{1, 5, 10, 0, *pending});
    const auto before = digestProject(*store).text;
    const auto opCount = OpJournal(*store).count();

    engine::Session session;
    engine::SessionSpec spec;
    spec.maxFrames = 64;
    check(session.load(*store, {}, spec), "load a clean Arrangement audio track");
    session.graph().setFadeFrames(0);
    check(plays(session, 0), "the committed Arrangement is silent");

    std::promise<void> entered, allowHash;
    auto started = entered.get_future();
    auto worker = std::async(std::launch::async, [placement, &entered, ready = allowHash.get_future()] {
        entered.set_value();
        ready.wait();
        return media::verifyPendingWaveform(placement->waveform);
    });
    Gate gate(allowHash);
    started.get();
    const auto installed = session.presentPendingArrangementClip(*store, placement);
    check(installed, "publish an unwarped Arrangement clip while verification is blocked");
    if (!installed) std::printf("session: %s\n", session.error().c_str());
    check(plays(session, 0.25f) && worker.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
          "the real Arrangement track produces exact PCM before the BLAKE3 worker can run");
    check(session.model().clips.empty() && session.clips() && session.clips()->externalSources().empty() &&
              digestProject(*store).text == before && OpJournal(*store).count() == opCount,
          "the temporary source does not enter committed rows, history or the verified export set");
    if (!installed) return;
    gate.release();
    const auto verified = worker.get();
    check(verified.hash && verified.revision == pending->revision, "the blocked worker can verify the same source after play");

    const std::vector<OpRequest> requests{
        op("media.import", {{"id", 10}, {"row", {
            {"hash_blake3", verified.hash.hex}, {"orig_name", "Incoming.wav"}, {"rel_path", "Incoming.wav"},
            {"abs_path_hint", nullptr}, {"sample_rate", 48000}, {"channels", 1}, {"frames", 4096},
            {"duration_ns", 85333333}, {"format", "wav"}, {"bit_depth", 32},
            {"size_bytes", static_cast<std::int64_t>(pending->revision.size)}, {"missing", 0},
            {"imported_utc", 0}, {"peaks", nullptr}}}}),
        op("clip.create", {{"id", 5}, {"track", 1}, {"kind", "audio"}, {"pos", 0}, {"length", 5765760}}),
        op("clip.attachAudio", {{"id", 5}, {"media", 10}, {"frames", 4096}}),
    };
    const auto landed = OpJournal(*store).commit(requests);
    check(landed.ok && session.refresh(*store) && plays(session, 0.25f) &&
              !session.clearPendingArrangementClip(*placement) && session.clips()->externalSources().size() == 1,
          "a committed refresh replaces the preview with one verified source");
    const auto overlapping = std::make_shared<const engine::PendingArrangementClip>(
        engine::PendingArrangementClip{1, 6, 11, 0, *pending});
    check(!session.presentPendingArrangementClip(*store, overlapping) && plays(session, 0.25f),
          "a preview does not mix over a span that needs the durable placement planner");
    check(History(*store).undo().ok && session.refresh(*store) && plays(session, 0) &&
              digestProject(*store).text == before,
          "the one committed import undoes without retaining the preview");

    const auto next = std::make_shared<const engine::PendingArrangementClip>(*placement);
    check(session.presentPendingArrangementClip(*store, next) && !session.clearPendingArrangementClip(*placement) &&
              plays(session, 0.25f),
          "a completion from another job cannot withdraw the current preview");
    check(session.clearPendingArrangementClip(*next) && plays(session, 0) && digestProject(*store).text == before,
          "cancelling the current job withdraws the audio without a journal edit");

    const auto later = std::make_shared<const engine::PendingArrangementClip>(*placement);
    check(session.presentPendingArrangementClip(*store, later) && plays(session, 0.25f),
          "a later job can independently present the same uncommitted source");
    const auto originalTime = fs::last_write_time(path);
    {
        // Windows can retain a non-delete-shared handle from a retired graph.
        // Mutate the source in place while the pending reader is still open.
        std::fstream body(path, std::ios::binary | std::ios::in | std::ios::out);
        body.seekp(-1, std::ios::end);
        body.put('\x3f');
        body.close();
        if (!body) throw std::runtime_error("change pending WAV bytes");
    }
    fs::last_write_time(path, originalTime + std::chrono::seconds(2));
    const auto stale = media::verifyPendingWaveform(later->waveform);
    check(!stale.hash && session.clearPendingArrangementClip(*later) && plays(session, 0) &&
              digestProject(*store).text == before,
          "a changed source withdraws its pending playback without committing replacement bytes");
    check(!session.presentPendingArrangementClip(*store, placement) && plays(session, 0) &&
              digestProject(*store).text == before,
          "a stale exact path cannot fall through to the ordinary WAV or decoder path");
}
} // namespace

int main() {
    try {
        adi::test::TempDirectory temp{"pending_arrangement", "project"};
        previewWhileHashIsBlocked(temp.path());
    } catch (const std::exception& error) {
        std::printf("FAIL %s\n", error.what());
        ++failures;
    }
    if (!failures) std::puts("PASS pending Arrangement playback");
    return failures ? 1 : 0;
}

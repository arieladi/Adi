// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/bounce_commands.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/freeze_capture.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {
using namespace adi;
namespace fs = std::filesystem;
using Command = ui::TransportMailbox::Command;
constexpr int frames = 64;
constexpr int rate = 48000;
constexpr std::int64_t track = 4;
int checks = 0, failures = 0;

void check(bool condition, const char *message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL %s\n", message);
    }
}

bool named(std::string_view message, std::string_view subject) {
    return message.find(subject) != std::string_view::npos;
}

bool namesExport(std::string_view message) {
    return named(message, "export") || named(message, "Export");
}

std::unique_ptr<ui::ProjectDocument> makeDocument(const fs::path &project, const fs::path &audioPath) {
    std::string error;
    auto document = ui::ProjectDocument::open(project, true, {}, error);
    if (!document) throw std::runtime_error(error);
    ui::AudioImport import;
    if (!document->prepareImport(media::pathUtf8(audioPath), 1, import))
        throw std::runtime_error(document->error());
    auto dropped = ui::dropAudio(*document->view().current(), track, 0, "Fixture", import);
    if (!dropped.refusal.empty() || !document->ops().submit(std::move(dropped.ops)).ok)
        throw std::runtime_error("could not seed the document's actual audio track");
    OpRequest monitoring;
    monitoring.opType = "track.setMonitorMode";
    monitoring.payload = {{"id", track}, {"mode", 0}};
    if (!document->ops().submit(monitoring).ok || !document->synchronise())
        throw std::runtime_error("could not set the track's monitoring Off");
    document->prepare(rate, frames);
    return document;
}

struct Driver {
    std::array<float, frames> left{}, right{}, input{};
    float *out[2]{left.data(), right.data()};
    const float *in[1]{input.data()};
    engine::AudioIo io{out, in, 2, 1, frames};
    Driver() { input.fill(.2f); }

    void block(ui::ProjectDocument &document) {
        document.process(io);
        io.streamTimeSamples += frames;
    }
    bool play(ui::ProjectDocument &document) {
        if (!document.mailbox().post(Command::Play)) return false;
        for (int i = 0; i < 100; ++i) {
            block(document);
            if (document.mailbox().playing() &&
                std::ranges::any_of(left, [](float sample) { return sample > .01f; }))
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    void stop(ui::ProjectDocument &document) {
        (void)document.mailbox().post(Command::Stop);
        block(document);
    }
};

void checkCompetingRenders(ui::ProjectDocument &document, const fs::path &otherProject, const fs::path &directory,
                           const std::shared_ptr<render::HeavyJobLease> &foreground) {
    render::Job job;
    job.project = otherProject;
    job.directory = directory;
    job.session = {2, rate, frames};
    job.endSample = 3520;
    job.encoding.format = audio::WavFormat::Float32;
    job.nameTemplate = "competing WAV";
    int hostCalls = 0;
    render::Control noPermit;
    noPermit.onHost = [&](auto action) { ++hostCalls; action(); };
    const auto wav = render::renderWav(job, {}, noPermit);
    check(wav.state == render::JobState::Failed && namesExport(wav.error) && hostCalls == 0 &&
              !fs::exists(directory / "competing WAV.wav"),
          "raw renderWav on another project refuses before host work or delivery");

    job.project = document.store().path();
    auto ni = job;
    ni.nameTemplate = "competing NI Stems";
    ni.niStems = render::NiStems{{{{track, engine::OfflineTap::PreFader}, "Audio", {}}}};
    const auto beforeNi = hostCalls;
    const auto encoded = render::renderNiStems(ni, {}, noPermit);
    check(encoded.state == render::JobState::Failed && namesExport(encoded.error) && hostCalls == beforeNi &&
              !fs::exists(directory / "competing NI Stems.stem.mp4"),
          "raw renderNiStems refuses before asking for a codec or doing host work");

    render::Queue queue;
    job.nameTemplate = "competing Queue";
    queue.add(job);
    const auto beforeQueue = hostCalls;
    std::string queueError;
    try {
        queue.run({}, noPermit);
        const auto entries = queue.snapshot();
        if (entries.size() == 1 && entries.front().result.state == render::JobState::Failed)
            queueError = entries.front().result.error;
    } catch (const std::exception &error) {
        queueError = error.what();
    }
    check(namesExport(queueError) && hostCalls == beforeQueue && !fs::exists(directory / "competing Queue.wav"),
          "raw Queue::run refuses before opening the first job");

    render::FreezeCaptureSpec freeze;
    freeze.tracks = {track};
    freeze.session = job.session;
    freeze.endSample = job.endSample;
    const auto beforeFreeze = hostCalls;
    const auto captured = render::captureFreezeAudio(document.store(), freeze, {}, noPermit);
    check(!captured.ready() && namesExport(captured.error()) && hostCalls == beforeFreeze,
          "direct Freeze refuses before loading a second Session");

    clip_edit::BounceOptions material;
    material.job = job;
    material.job.source = {track, engine::OfflineTap::PreFader};
    material.destination.track = track;
    material.destination.clipId = 41;
    material.destination.mediaId = 42;
    material.destination.at = {1, 0};
    const auto beforeMaterial = hostCalls;
    const auto bounced = clip_edit::prepareBounce(document.store(), material, {}, noPermit);
    check(!bounced.edit.ok && namesExport(bounced.edit.error) && hostCalls == beforeMaterial,
          "direct range Bounce refuses during foreground export");

    clip_edit::TrackBounceOptions newTrack;
    newTrack.job = job;
    newTrack.sourceTrack = track;
    newTrack.newTrack = 31;
    newTrack.clipId = 43;
    newTrack.mediaId = 44;
    const auto beforeNew = hostCalls;
    const auto sibling = clip_edit::prepareBounceToNewTrack(document.store(), newTrack, {}, noPermit);
    check(!sibling.ready() && namesExport(sibling.error()) && hostCalls == beforeNew,
          "direct Bounce to New Track refuses during foreground export");

    clip_edit::InPlaceBounceOptions inPlace;
    inPlace.job = job;
    inPlace.sourceTrack = track;
    inPlace.clipId = 45;
    inPlace.mediaId = 46;
    const auto beforeInPlace = hostCalls;
    const auto replacement = clip_edit::prepareBounceInPlace(document.store(), inPlace, {}, noPermit);
    check(!replacement.ready() && namesExport(replacement.error()) && hostCalls == beforeInPlace,
          "direct Bounce in Place refuses during foreground export");

    render::Control permitted;
    permitted.heavyJob = foreground;
    permitted.stop = foreground->stopToken();
    permitted.pinnedProject = render::PinnedProject::capture(document.store());
    render::Queue ownQueue;
    job.nameTemplate = "own export";
    ownQueue.add(job);
    ownQueue.run({}, permitted);
    auto ownDelivery = ownQueue.snapshot();
    check(ownDelivery.size() == 1 && ownDelivery[0].result.state == render::JobState::Completed &&
              fs::exists(directory / "own export.wav"),
          "the real export worker can carry its own lease through Queue into the renderer");
}

fs::path writeFixtureAudio(const fs::path &folder) {
    const auto wav = folder / "source.wav";
    audio::WavWriter writer(wav, rate, 1, audio::WavFormat::Float32);
    std::array<float, 3200> source{};
    source.fill(.25f);
    writer.write(source.data(), static_cast<std::uint32_t>(source.size()));
    writer.close();
    return wav;
}

void nativePlayMailboxLag(const fs::path &folder) {
    auto document = makeDocument(folder / "native-play.adi", writeFixtureAudio(folder));
    if (!document->session().clips()->prime()) throw std::runtime_error("prime the native Play fixture");
    auto &transport = document->session().transport();
    transport.play();
    Driver driver;
    bool audible = false;
    for (int i = 0; i < 100 && !audible; ++i) {
        driver.block(*document);
        audible = std::ranges::any_of(driver.left, [](float sample) { return sample > .01f; });
        if (!audible) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool reserved = !render::tryStartHeavyJob("Playback reservation probe", render::HeavyJobPlayback::stoppedOnly);
    check(transport.playing() && document->mailbox().playing() && audible && reserved,
          "real native Play sounds and owns the callback reservation before Export");

    // Represent the driver's reservation becoming visible before its Play
    // publication. The native transport and real reservation stay rolling.
    engine::Transport previousClock;
    document->mailbox().publish(previousClock);
    check(transport.playing() && document->mailbox().settled() && !document->mailbox().desiredPlaying(),
          "the previous mailbox publication says stopped while native Play is rolling");
    if (!document->beginExport()) throw std::runtime_error(document->error());
    check(!document->exportReady(), "native Play still holds Export before the stopping callback");
    driver.block(*document);
    check(!transport.playing() && document->mailbox().settled() && document->exportReady(),
          "the next real callback stops native Play and releases Export despite the lagging mailbox");
    document->endExport();
    document->release();
}

void run(const fs::path &folder) {
    const auto wav = writeFixtureAudio(folder);
    const auto out = folder / "output";
    fs::create_directory(out);
    auto document = makeDocument(folder / "exporting.adi", wav);
    const auto otherProject = folder / "other.adi";
    auto other = makeDocument(otherProject, wav);
    Driver firstDriver, otherDriver;

    check(otherDriver.play(*other), "the other document is already playing audible material");
    bool admitted = document->beginExport();
    if (admitted) {
        otherDriver.block(*other);
        check(!other->mailbox().playing() && document->exportReady(),
              "admission safely stops other playback before allowing actual export");
        document->endExport();
    } else {
        check(named(document->error(), "playback") && other->mailbox().playing(),
              "the active playback in another document is named when it blocks export");
    }
    otherDriver.stop(*other);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", track}, {"armed", true}};
    check(other->ops().submit(arm).ok && other->synchronise(), "arm the other document's valid audio input");
    const auto recording = other->startRecording(0, 1, false);
    check(recording, "the other document can record before export starts");
    if (recording) {
        otherDriver.block(*other);
        admitted = document->beginExport();
        check(!admitted && other->recording() && named(document->error(), "record"),
              "an ongoing recording in another document refuses foreground export without interrupting the take");
        if (admitted) document->endExport();
        other->stopRecording();
        otherDriver.stop(*other);
        other->release();
        check(other->settleRecording(), "settle the other document's real take before retrying export");
        other.reset();
        std::string reopenError;
        other = ui::ProjectDocument::open(otherProject, false, {}, reopenError);
        if (!other) throw std::runtime_error(reopenError);
        other->prepare(rate, frames);
    }

    check(firstDriver.play(*document), "the foreground export starts from actually playing audio");
    if (!document->beginExport()) throw std::runtime_error(document->error());
    auto foreground = render::currentHeavyJobLease().lock();
    if (!foreground)
        foreground = render::tryStartHeavyJob("Audio export"); // The existing app's foreground lease.
    if (!foreground) throw std::runtime_error("the real foreground export has no heavy job lease");
    check(!document->exportReady(), "the foreground worker waits for its own driver's Stop");
    const auto queued = other->mailbox().post(Command::Play);
    otherDriver.block(*other);
    check(!queued && !other->mailbox().playing(), "another document cannot Play while Export waits for its Stop");
    otherDriver.stop(*other);
    firstDriver.block(*document);
    check(document->exportReady() && !document->mailbox().playing(), "foreground Export acknowledges its current song's Stop");

    const bool throughMailbox = other->mailbox().post(Command::Continue);
    otherDriver.block(*other);
    check(!throughMailbox && !other->mailbox().playing(), "another document cannot Continue during active Export");
    otherDriver.stop(*other);
    const bool take = other->startRecording(0, 1, false);
    check(!take && !other->recording() && !other->landingTake() &&
              (namesExport(other->error()) || named(other->error(), "render")),
          "another document cannot start a take during active Export");
    if (take) {
        other->stopRecording();
        otherDriver.stop(*other);
        other->release();
        (void)other->settleRecording();
    }
    for (auto *live : {document.get(), other.get()}) {
        live->session().transport().play();
        check(!live->session().transport().playing(), "direct Play on either live Session stays stopped during Export");
        live->session().transport().play(false);
    }
    engine::Transport clock;
    clock.play();
    check(clock.playing(), "a stand-alone offline clock remains usable during Export");
    checkCompetingRenders(*document, otherProject, out, foreground);
    document->endExport();
    foreground.reset();
    check(other->mailbox().post(Command::Play), "another document can start fresh Play after Export releases admission");
    otherDriver.stop(*other);
    other->release();
    document->release();
}
} // namespace

int main(int argc, char **argv) {
    try {
        const bool onlyLag = argc == 2 && std::string_view(argv[1]) == "--native-play-mailbox-lag-only";
        if (!onlyLag) {
            test::TempDirectory temporary("foreground_export_exclusion", "projects");
            run(temporary.path());
        }
        test::TempDirectory lag("foreground_export_exclusion", "native-play-mailbox-lag");
        nativePlayMailboxLag(lag.path());
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("%s -- %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}

// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/render_jobs.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/digest.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace adi::control {
namespace {

std::int64_t dataVersion(Store& store) {
    return store.db().execAndGet("PRAGMA main.data_version").getInt64();
}

// The song's content, as the replay oracle defines it: without the view
// state the window writes on every click (selection, scroll, transport,
// ephemeral journal entries). The journal head is checked on its own.
// One read transaction gives the digest and the data_version it belongs to;
// a table that cannot be read throws.
struct ContentSnapshot {
    std::int64_t version = 0;
    std::string content;
};
ContentSnapshot contentSnapshot(const Store& store) {
    const auto snapshot = digestProjectSnapshot(store);
    const auto& text = snapshot.digest.text;
    const auto hash = media::blake3Bytes(std::as_bytes(std::span(text.data(), text.size())));
    if (!hash) throw std::runtime_error("cannot fingerprint the background render project");
    return {snapshot.dataVersion, hash.hex};
}

}  // namespace

TrackedRenderQueue::~TrackedRenderQueue() {
    for (const auto& [unused, member] : members_) {
        (void)unused;
        try { (void)book_.cancel(member.owner, member.id); }
        catch (...) {} // The renderer and its owner are already going away.
    }
}

std::optional<JobInfo> TrackedRenderQueue::enqueue(std::string owner, std::string project, render::Job job,
                                                    JobOwnership ownership) {
    if (audio::onAudioThread) return std::nullopt;
    const auto id = queue_.add(std::move(job));
    try {
        auto member = members_.emplace(id, Member{{}, std::move(owner)}).first;
        auto info = book_.enqueue(member->second.owner,
                                  {"render", std::move(project), JobRevisionPolicy::CheckAtStartOnly, ownership});
        if (info) {
            member->second.id = info->id;
            return info;
        }
    } catch (...) {
        members_.erase(id);
        (void)queue_.remove(id);
        throw;
    }
    members_.erase(id);
    (void)queue_.remove(id);
    return std::nullopt;
}

void TrackedRenderQueue::run(engine::DeviceLoader loader, render::Control control) {
    if (audio::onAudioThread) return;
    if (!render::backgroundWorkerPriorityLowered())
        throw std::logic_error("tracked renders require a dedicated background-priority worker");
    if (running_) throw std::logic_error("tracked render queue is already running");
    running_ = true;
    struct Reset { bool& running; ~Reset() { running = false; } } reset{running_};
    if (control.heavyJob && !control.heavyJob->blocksPlayback())
        throw std::logic_error("tracked renders require stopped-transport admission");
    if (!control.heavyJob)
        control.heavyJob = render::tryStartHeavyJob("Background render", render::HeavyJobPlayback::stoppedOnly);
    if (!control.heavyJob) {
        const auto active = render::currentHeavyJob();
        throw std::runtime_error(active ? active->label + " is already running" : "stop playback and recording before rendering");
    }
    const auto lease = control.heavyJob;
    std::stop_callback stop(control.stop, [lease] { (void)lease->requestStop(); });
    control.stop = lease->stopToken();
    control.offlineAdmission = render::OfflineAdmission::Background;

    struct Capture {
        std::shared_ptr<const render::PinnedProject> project;
        std::exception_ptr failure;
        std::optional<media::FileIdentity> identity;
        // SQLite's data_version values can only be compared on one connection.
        // It changes on any write, a click's view state included, so a changed
        // version is settled by comparing the content digest.
        std::unique_ptr<Store> source;
        // Refreshed when a digest proves a newer version holds the same song,
        // so later checks after one click compare the version alone again.
        mutable std::int64_t version = 0;
        std::string content;
        // Any failure to read counts as a change: the render is refused.
        [[nodiscard]] bool unchanged() const noexcept {
            try {
                if (!source) return false;
                if (dataVersion(*source) == version) return true;
                const auto now = contentSnapshot(*source);
                if (now.content != content) return false;
                version = now.version;
                return true;
            } catch (...) {
                return false;
            }
        }
    };
    struct MemberCapture {
        const Capture* capture;
        std::filesystem::path sourcePath;
    };
    std::map<std::filesystem::path, Capture> captures;
    std::unordered_map<render::JobId, MemberCapture> pinned;
    for (const auto& entry : queue_.snapshot()) {
        if (control.stop.stop_requested()) break;
        if (entry.result.state != render::JobState::Pending) continue;
        const auto member = members_.find(entry.id);
        if (member == members_.end()) continue;
        const auto status = book_.get(member->second.owner, member->second.id);
        if (!status || status->state != JobState::Pending) continue;
        // The absolute path includes the folder used for relative media.
        // Different projects in the same scheduler retain separate snapshots.
        std::error_code pathError;
        auto sourcePath = std::filesystem::absolute(entry.job.project, pathError);
        if (pathError) sourcePath = entry.job.project;
        auto path = std::filesystem::weakly_canonical(sourcePath, pathError);
        if (pathError) path = sourcePath;
        auto [at, inserted] = captures.try_emplace(path);
        if (inserted) {
            try {
                StoreError error{};
                auto& capture = at->second;
                capture.identity = media::readFileIdentity(sourcePath, pathError);
                if (!capture.identity) throw std::runtime_error("cannot identify the background render project");
                auto source = Store::open(sourcePath, error, true);
                if (!source || error != StoreError::Ok)
                    throw std::runtime_error(std::string("open background render project: ") + toString(error));
                auto captured = contentSnapshot(*source);
                capture.version = captured.version;
                capture.content = std::move(captured.content);
                capture.project = render::PinnedProject::capture(*source);
                if (media::readFileIdentity(sourcePath, pathError) != capture.identity)
                    throw std::runtime_error("the background render project was replaced during capture");
                if (dataVersion(*source) != capture.version) {
                    // The version and digest of one snapshot settle it.
                    const auto after = contentSnapshot(*source);
                    if (after.content != capture.content)
                        throw std::runtime_error("the background render project changed during capture");
                    capture.version = after.version;
                }
                capture.source = std::move(source);
            } catch (...) { at->second.failure = std::current_exception(); }
        }
        pinned.emplace(entry.id, MemberCapture{&at->second, std::move(sourcePath)});
    }
    const render::QueueObserver observe{
        [this](render::JobId id) -> std::optional<std::stop_token> {
            const auto member = members_.find(id);
            if (member == members_.end()) return std::nullopt;
            auto stop = book_.start(member->second.id);
            if (!stop) members_.erase(member); // cancelled while pending
            return stop;
        },
        [this](render::JobId id, const render::Result& result) {
            const auto member = members_.find(id);
            if (member == members_.end()) return;
            auto terminal = JobState::Failed;
            if (result.state == render::JobState::Completed) terminal = JobState::Completed;
            if (result.state == render::JobState::Cancelled) terminal = JobState::Cancelled;
            // Admission supplies authored names and fixed reasons. Other
            // diagnostics can include local paths and stay in the trusted queue.
            std::string error;
            if (result.projectStale) error = "the project changed during the render";
            else if (terminal == JobState::Failed)
                error = result.admissionError.empty() ? "render failed" : result.admissionError;
            (void)book_.workerFinished(member->second.id, terminal, std::move(error), result.projectStale);
            members_.erase(member);
        },
        [&pinned](render::JobId id) {
            const auto at = pinned.find(id);
            if (at == pinned.end()) throw std::logic_error("missing background render snapshot");
            const auto& capture = *at->second.capture;
            if (capture.failure) std::rethrow_exception(capture.failure);
            return capture.project;
        }};
    control.revisionCurrent = [&pinned, check = std::move(control.revisionCurrent)](
        render::JobId id, const render::RenderSnapshot& rendered) {
        if (check && !check(id, rendered)) return false;
        const auto at = pinned.find(id);
        if (at == pinned.end()) return false;
        const auto& [capture, path] = at->second;
        std::error_code identityError;
        if (media::readFileIdentity(path, identityError) != capture->identity) return false;
        // A selection or other view-state write by the window changes SQLite's
        // data_version but not the song, so it does not make the render stale.
        if (!capture->unchanged()) return false;
        {
            SQLite::Statement head(capture->source->db(),
                                   "SELECT IFNULL(head_seq,0) FROM op_branches WHERE is_current=1");
            if (!head.executeStep() || head.getColumn(0).getInt64() != rendered.journalHead) return false;
        }
        // The SELECT must finish before rechecking, so it cannot hide a
        // concurrent commit behind its read transaction.
        return media::readFileIdentity(path, identityError) == capture->identity && capture->unchanged();
    };
    control.progress = [this, progress = std::move(control.progress)](
        render::JobId id, std::uint64_t written, std::uint64_t total) {
        if (const auto member = members_.find(id); member != members_.end() && total != 0) {
            const auto fraction = static_cast<double>(written) / static_cast<double>(total);
            (void)book_.progress(member->second.id, std::min(fraction, 1.0));
        }
        if (progress) progress(id, written, total);
    };
    queue_.run(std::move(loader), std::move(control), observe);
}

}  // namespace adi::control

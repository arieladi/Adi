// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/control/stem_jobs.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/store.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

namespace adi::control {
namespace {

std::optional<JobReadSet> stemReads(Store& store, const media::SeparationResult& source) {
    if (audio::onAudioThread || source.sourceMedia <= 0 || source.sourceBegin < 0 || source.frames <= 0)
        return std::nullopt;
    try {
        const auto row = media::mediaRow(store.db(), source.sourceMedia);
        if (row.at("hash_blake3") != source.sourceHash) return std::nullopt;
        const auto length = row.at("frames").get<std::int64_t>();
        if (source.sourceBegin > length || source.frames > length - source.sourceBegin) return std::nullopt;
        std::string error;
        const auto resolved = media::resolveMedia(media::projectFolder(store), row, error);
        if (resolved.empty()) return std::nullopt;
        const auto version = Payload::array({source.sourceHash, source.sourceBegin, source.frames,
                                            row.at("sample_rate"), row.at("channels"), length}).dump();
        return JobReadSet{{"project", store.clientId() + ":" + media::pathUtf8(store.path())},
                          {"media:" + std::to_string(source.sourceMedia), version}};
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool stemReadsMatch(Store& store, const media::SeparationResult& source, const JobReadSet& expected) {
    const auto current = stemReads(store, source);
    return current && *current == expected;
}

}  // namespace

struct StemJobRun::State {
    struct StopWorker {
        render::HeavyJobLease* lease;
        void operator()() const noexcept { lease->requestStop(); }
    };

    State(JobBook& book, std::string_view jobId, std::shared_ptr<render::HeavyJobLease> admitted)
        : jobs(book), id(jobId), lease(std::move(admitted)) {}

    ~State() {
        if (!started) return;
        lease->requestStop();
        try { (void)jobs.workerFinished(id, JobState::Cancelled); }
        catch (...) {} // The handle still releases the slot when reporting fails.
    }

    JobBook& jobs;
    std::string id;
    std::shared_ptr<render::HeavyJobLease> lease;
    std::optional<std::stop_callback<StopWorker>> stopFromBook;
    bool started = false;
};

StemJobRun::StemJobRun(std::unique_ptr<State> state) : state_(std::move(state)) {}
StemJobRun::StemJobRun(StemJobRun&&) noexcept = default;
StemJobRun::~StemJobRun() = default;

std::stop_token StemJobRun::stopToken() const noexcept {
    return state_ ? state_->lease->stopToken() : std::stop_token{};
}

void StemJobRun::requestStop() noexcept {
    if (state_) state_->lease->requestStop();
}

std::optional<StemJobRun> startStemJob(JobBook& jobs, std::string_view id, Store& store,
                                      const media::SeparationResult& source) {
    if (audio::onAudioThread) return std::nullopt;
    if (store.readOnly()) {
        (void)jobs.fail(id, "the stem project is read-only");
        return std::nullopt;
    }
    auto lease = render::tryStartHeavyJob("Stem separation", render::HeavyJobPlayback::stoppedOnly);
    if (!lease) return std::nullopt;
    auto reads = stemReads(store, source);
    if (!reads) {
        (void)jobs.fail(id, "the stem source is unavailable");
        return std::nullopt;
    }
    auto state = std::make_unique<StemJobRun::State>(jobs, id, std::move(lease));
    const auto bookStop = jobs.start(id, std::move(*reads));
    if (!bookStop) return std::nullopt;
    state->started = true;
    state->stopFromBook.emplace(*bookStop, StemJobRun::State::StopWorker{state->lease.get()});
    state->lease->setStage(render::HeavyJobPhase::rendering);
    return StemJobRun(std::move(state));
}

StemJobProposal::StemJobProposal(JobInfo job, media::SeparationResult result)
    : job_(std::move(job)), result_(std::move(result)) {}

std::optional<StemJobProposal> finishStemJob(StemJobRun&& run, Store& store, media::SeparationResult result) {
    if (audio::onAudioThread || !run.state_) return std::nullopt;
    auto state = std::move(run.state_);
    if (state->lease->stopToken().stop_requested()) return std::nullopt;
    auto offered = state->jobs.offer(state->id,
        [&](const JobReadSet& expected) { return stemReadsMatch(store, result, expected); });
    state->started = false;
    if (!offered || offered->state != JobState::AwaitingReview) return std::nullopt;
    return StemJobProposal(std::move(*offered), std::move(result));
}

std::optional<JobInfo> acceptStemJob(JobBook& jobs, std::string_view owner, Store& store,
                                     const StemJobProposal& proposal,
                                     const media::SeparationImportOptions& options, Actor actor) {
    const auto& result = proposal.result();
    media::PreparedSeparation prepared;
    return jobs.accept(owner, proposal.job().id, [&](const JobReadSet& expected) {
        if (!stemReadsMatch(store, result, expected)) return false;
        prepared = media::prepareSeparatedStems(store, result, options);
        if (!prepared.ready()) throw std::runtime_error(prepared.error());
        return stemReadsMatch(store, result, expected);
    }, [&] {
        return media::commitSeparatedStems(store, prepared, options.documentGeneration, actor).ok;
    });
}

}  // namespace adi::control

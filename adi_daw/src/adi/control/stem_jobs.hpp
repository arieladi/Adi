// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/control/jobs.hpp"
#include "adi/media/separated_stems.hpp"

#include <memory>

namespace adi::control {

class StemJobRun;

class StemJobProposal {
public:
    [[nodiscard]] const JobInfo& job() const noexcept { return job_; }
    [[nodiscard]] const media::SeparationResult& result() const noexcept { return result_; }
private:
    StemJobProposal(JobInfo, media::SeparationResult);
    JobInfo job_;
    media::SeparationResult result_;
    friend std::optional<StemJobProposal> finishStemJob(StemJobRun&&, Store&, media::SeparationResult);
};

/// Owns admission until the inference worker exits. The JobBook must outlive
/// the run. Pass stopToken() to the worker and retain this handle until it joins.
class StemJobRun {
public:
    ~StemJobRun();
    StemJobRun(StemJobRun&&) noexcept;
    StemJobRun& operator=(StemJobRun&&) = delete;

    [[nodiscard]] std::stop_token stopToken() const noexcept;
    void requestStop() noexcept;

private:
    struct State;
    explicit StemJobRun(std::unique_ptr<State>);
    std::unique_ptr<State> state_;

    friend std::optional<StemJobRun> startStemJob(JobBook&, std::string_view, Store&, const media::SeparationResult&);
    friend std::optional<StemJobProposal> finishStemJob(StemJobRun&&, Store&, media::SeparationResult);
};

/// Admit one heavy run and capture its source window on the project owner.
/// A busy slot leaves the pending job available for a later start.
[[nodiscard]] std::optional<StemJobRun> startStemJob(JobBook&, std::string_view id, Store&,
                                                    const media::SeparationResult& source);

/// Consume the run after the worker exits. A current successful result is
/// made available for review without keeping the heavy slot or writing files.
[[nodiscard]] std::optional<StemJobProposal> finishStemJob(StemJobRun&&, Store&, media::SeparationResult);

/// Call only from the owner's explicit Apply action. A fresh read-set check
/// and the native stem gateway protect one undoable transaction.
[[nodiscard]] std::optional<JobInfo> acceptStemJob(JobBook&, std::string_view owner, Store&,
                                                   const StemJobProposal&,
                                                   const media::SeparationImportOptions&, Actor);

}  // namespace adi::control

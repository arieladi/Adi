// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/control/jobs.hpp"
#include "adi/media/separated_stems.hpp"

namespace adi::control {

/// Capture the specific source media window before starting inference.
/// Call on the project owner and pass the returned stop token to the worker.
[[nodiscard]] std::optional<std::stop_token> startStemJob(JobBook&, std::string_view id, Store&,
                                                          const media::SeparationResult& source);

class StemJobProposal {
public:
    [[nodiscard]] const JobInfo& job() const noexcept { return job_; }
    [[nodiscard]] const media::SeparationResult& result() const noexcept { return result_; }
private:
    StemJobProposal(JobInfo, media::SeparationResult);
    JobInfo job_;
    media::SeparationResult result_;
    friend std::optional<StemJobProposal> finishStemJob(JobBook&, std::string_view, Store&, media::SeparationResult);
};

/// Check the finished result on the owner, then make it available for review.
/// Changes to the source refuse the job without publishing any project files.
[[nodiscard]] std::optional<StemJobProposal> finishStemJob(JobBook&, std::string_view id, Store&,
                                                           media::SeparationResult);

/// Call only from the owner's explicit Apply action. A fresh read-set check
/// and the native stem gateway protect one undoable transaction.
[[nodiscard]] std::optional<JobInfo> acceptStemJob(JobBook&, std::string_view owner, Store&,
                                                   const StemJobProposal&,
                                                   const media::SeparationImportOptions&, Actor);

}  // namespace adi::control

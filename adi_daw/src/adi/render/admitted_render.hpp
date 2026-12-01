// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/render/heavy_job.hpp"
#include "adi/render/queue.hpp"

namespace adi::render::detail {

// A top-level render uses the public job's stop token even when the caller
// supplies another one. A nested render keeps its parent's member-only stop.
class RenderAdmission {
public:
    RenderAdmission(Control& control, const char* label, bool ownsRunStop = false) {
        const bool startsJob = !control.heavyJob;
        admitHeavyRender(control, label);
        lease_ = control.heavyJob;
        const auto jobStop = lease_->stopToken();
        if ((startsJob || ownsRunStop) && control.stop != jobStop) {
            forwardStop_.emplace(control.stop, RequestStop{lease_});
            control.stop = jobStop;
        }
    }

private:
    struct RequestStop {
        std::shared_ptr<HeavyJobLease> lease;
        void operator()() const noexcept { lease->requestStop(); }
    };
    std::shared_ptr<HeavyJobLease> lease_;
    std::optional<std::stop_callback<RequestStop>> forwardStop_;
};

} // namespace adi::render::detail

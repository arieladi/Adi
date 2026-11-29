// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/control/agent_runtime.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace adi::control {

class AppControl;

struct AgentWorkerBinding {
    std::string project;
    /// The owner advances this whenever it replaces or detaches a document,
    /// including reopening a file with the same project handle.
    std::uint64_t attachment = 0;
    AgentLaunch launch;
};

struct AgentWorkerActions {
    std::function<AgentCheck(const AgentWorkerBinding&, std::stop_token)> check;
    std::function<AgentRunResult(const AgentWorkerBinding&, std::string, RunOrigin, std::stop_token)> ask;
    std::function<AgentRunResult(const AgentWorkerBinding&, std::string_view, std::stop_token)> askAgain;
};

struct AgentWorkerCompletion {
    bool askAgain = false;
    AgentRunResult result;
    /// The original direct request, only when it needs explicit consent and retry.
    std::optional<std::string> consentRetryText;
};

/// Owner-side facade for one cancellable provider worker. No provider starts
/// until the owner explicitly calls check, ask or askAgain. Callbacks execute
/// serially off the owner thread and must honor their stop token.
class AgentWorker {
public:
    explicit AgentWorker(AgentWorkerActions);
    /// The app owner keeps control alive until after this worker is destroyed.
    explicit AgentWorker(AppControl& control);
    ~AgentWorker();
    AgentWorker(const AgentWorker&) = delete;
    AgentWorker& operator=(const AgentWorker&) = delete;

    void bind(std::optional<AgentWorkerBinding>);
    [[nodiscard]] bool check();
    [[nodiscard]] bool ask(std::string request, RunOrigin = RunOrigin::Direct);
    [[nodiscard]] bool askAgain(std::string proposal);
    /// Stop this worker's current and queued requests. In particular, the
    /// host calls this alongside its global Stop Agent command.
    void cancel();
    [[nodiscard]] AgentCheck readiness() const;
    [[nodiscard]] std::vector<AgentWorkerCompletion> takeCompletions();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace adi::control

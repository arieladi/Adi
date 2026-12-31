// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/plan.hpp"
#include "adi/store_rows.hpp"
#include "adi/ui/op_submitter.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <functional>

namespace adi::ui {
inline bool sendPlanned(const engine::GraphPlan& plan, std::int64_t id) {
    return std::ranges::any_of(plan.edges, [id](const auto& edge) {
        return edge.kind == "send" && edge.routingId == id;
    });
}
inline constexpr auto missingSend = "This send is outside the signal path. Check its routing first.";

// A hierarchy edit rewires default outputs even without a routing op.
// Validate the complete batch while its writes can still be rolled back.
inline SubmitResult submitRoutingBatch(OpSubmitter& submitter, std::vector<OpRequest> requests,
        const std::function<bool(const rows::Model&,std::string&)>& validate = {}) {
    auto& store = submitter.store();
    struct Prepared {
        std::vector<OpRequest> requests;
        CommitOptions options;
    } edit{std::move(requests),{}};
    try {
        // Disabled sends are still planned. An old project may already
        // contain an omitted edge, so enabling it produces no new problem.
        std::vector<std::int64_t> requiredSends;
        for (const auto& request : edit.requests)
            if (request.opType == "routing.setGain" ||
                (request.opType == "routing.setEnabled" && request.payload.at("enabled").get<bool>()))
                requiredSends.push_back(request.payload.at("id").get<std::int64_t>());
        const auto baseline = [&] {
            SQLite::Transaction read(store.db(),SQLite::TransactionBehavior::DEFERRED);
            edit.options.expectHead.emplace(OpJournal(store).headSeq());
            const auto plan = engine::planGraph(rows::readModel(store));
            read.commit();
            return plan;
        }();
        edit.options.beforeCommit = [&](SQLite::Database&,std::int64_t,std::string& error) {
            const auto candidate = rows::readModel(store);
            const auto plan = engine::planGraph(candidate);
            if (plan.cycle) {
                error = "That edit would create a routing loop.";
                return false;
            }
            for (const auto& problem : plan.problems)
                if (std::ranges::find(baseline.problems,problem)==baseline.problems.end()) {
                    error = problem;
                    return false;
                }
            for (const auto id : requiredSends)
                if (!sendPlanned(plan,id)) {
                    error = missingSend;
                    return false;
                }
            return !validate || validate(candidate,error);
        };
        return submitter.commitPrepared(std::move(edit),[](Store& target,Prepared& batch,Actor) {
            return OpJournal(target).commit(batch.requests,batch.options);
        });
    } catch (const std::exception& e) {
        SubmitResult result;
        result.error = e.what();
        return result;
    }
}
} // namespace adi::ui

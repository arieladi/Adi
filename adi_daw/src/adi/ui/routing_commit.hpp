// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/plan.hpp"
#include "adi/store_rows.hpp"
#include "adi/ui/op_submitter.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <functional>

namespace adi::ui {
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

// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/applied_batches.hpp"
#include "adi/import_copy.hpp"
#include "adi/op_transaction_resources.hpp"
#include "adi/store.hpp"
#include <map>

namespace adi::library {
// An owned snapshot. No database handle or borrowed row crosses to a file worker.
struct Item {
    std::vector<Payload> tracks;
    std::optional<std::int64_t> clip;
    std::filesystem::path folder;
    // A save into Current Project can run after the naming prompt closes.
    std::filesystem::path sourceProject;
    std::optional<media::FileIdentity> sourceIdentity;
    std::map<std::int64_t, Payload> media, plugins;
    std::map<std::string, std::vector<std::byte>> states;
    bool omittedSessionClips = false; // clips in slots stay in their song, whose scenes they belong to
};
// Track zero captures all ordinary top-level tracks, including each group as a unit.
Item capture(Store &, std::int64_t track, std::optional<std::int64_t> clip);

struct Transfer {
    AppliedSource source;
    CommitOptions options;
    OpTransactionInputs inputs;
    std::vector<OpRequest> requests;
    std::int64_t track = 0, clip = 0;
    bool omittedVariations = false;
    clip_edit::ImportFiles imports;
};
Transfer prepare(Store &, const Item &, std::int64_t target = 0, std::int64_t tick = 0,
                 std::int64_t retainedDeviceId = 0, double referenceRate = 48000., bool copyIn = true);
CommitResult commit(Store &, const Transfer &, Actor);
StoreFileResult save(const Item &, const std::filesystem::path &destination);
} // namespace adi::library

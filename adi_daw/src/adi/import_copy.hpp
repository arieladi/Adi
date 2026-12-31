// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>
#include <vector>

namespace adi::clip_edit {
struct MaterialFiles;
using ImportFiles = std::vector<std::shared_ptr<MaterialFiles>>;

// Off the sound thread. Stage a captured media row and point its import or
// relink request at the verified destination. An existing row can need no op.
[[nodiscard]] std::shared_ptr<MaterialFiles> stageImportCopy(
    Store&, std::int64_t id, OpRequest&, const std::filesystem::path& source, const std::string& hash,
    std::stop_token stop = {});

// The callback commits synchronously. Publish only inside its beforeCommit
// hook and roll back by file identity if the transaction subsequently fails.
[[nodiscard]] CommitResult commitWithImports(Store&, const ImportFiles&, CommitOptions,
    const std::function<CommitResult(const CommitOptions&)>& commit);
} // namespace adi::clip_edit

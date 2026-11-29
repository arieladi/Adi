// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"

#include <stdexcept>
#include <system_error>

namespace adi::media::detail {

inline void enrollStemPublication(SQLite::Database& db, const std::filesystem::path& target,
                                  const std::string& hash, const PublishResult& published,
                                  std::stop_token stop, const MediaRetirementLedger* ledger) {
    if (!ledger || published.status != PublishStatus::published ||
        !published.durabilityConfirmed || !published.identity) return;

    const auto folder = projectFolder(db);
    const auto relative = target.lexically_relative(folder);
    if (relative.empty() || relative.has_root_path() || *relative.begin() == ".." || relative == ".") return;

    // Match the physical destination to the same song-relative path captured
    // in the media row. A redirected directory does not give us ownership.
    std::error_code error;
    if (std::filesystem::relative(target, folder, error) != relative || error) return;
    const auto verified = blake3FileWithRevision(target, stop);
    if (!verified.hash || verified.hash.hex != hash || !verified.revision ||
        verified.revision->identity != *published.identity ||
        std::filesystem::relative(target, folder, error) != relative || error) return;

    if (!ledger->recordPublication(db, {{relative, hash}, *verified.revision}, published))
        throw std::runtime_error("stem ownership receipt did not match its verified publication");
}

} // namespace adi::media::detail

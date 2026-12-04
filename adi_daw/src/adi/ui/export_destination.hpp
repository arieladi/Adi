// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/publication_receipt.hpp"
#include "adi/render/queue.hpp"
#include <functional>
#include <memory>

namespace adi::ui {

// Read when the chooser accepts a literal destination. A missing file is a
// binding too: a file that arrives later has not been approved for replacement.
struct ConfirmedExportDestination {
    std::filesystem::path path;
    std::optional<media::FileRevision> existing;
};
[[nodiscard]] ConfirmedExportDestination confirmExportDestination(const std::filesystem::path&);

// Test support: a null hook uses the real OS. Forcing the hard link to fail
// takes the path a volume without hard links takes (exFAT, FAT32, many SMB).
struct ExportDestinationHooks {
    std::error_code (*createRecoveryLink)(const std::filesystem::path& existing,
                                          const std::filesystem::path& link) = nullptr;
    // Replaces the exclusive rename that restores a private copy. Refusing it
    // as unsupported takes the path of a volume without RENAME_NOREPLACE /
    // RENAME_EXCL: check the name is free, then a plain rename (reported).
    std::error_code (*restoreRename)(const std::filesystem::path& copy,
                                     const std::filesystem::path& destination) = nullptr;
};

// One app export, possibly several files. Render into private folders first.
// The OS Trash callback is supplied by the window. Cancel or failure restores
// the old output without overwriting anything another writer put at its path.
// The old output is kept as a hard link (same file), or as a private copy with
// its modification time on a volume that has no hard links.
class ExportDestinationTransaction {
public:
    explicit ExportDestinationTransaction(std::filesystem::path directory, ExportDestinationHooks = {});
    ~ExportDestinationTransaction();
    ExportDestinationTransaction(const ExportDestinationTransaction&) = delete;
    ExportDestinationTransaction& operator=(const ExportDestinationTransaction&) = delete;

    void prepare(std::vector<render::Job>&, const std::optional<ConfirmedExportDestination>&,
                 const std::function<bool(const std::filesystem::path&, const media::FileRevision&)>& moveToTrash,
                 std::stop_token = {});
    // All jobs must have succeeded. On return entries name their deliveries.
    // Keep them reversible until the owner has prepared the completion.
    [[nodiscard]] std::string publish(std::vector<render::Entry>&, std::stop_token = {},
                                      media::PublicationReceiptHooks = {});
    [[nodiscard]] bool commit(std::stop_token = {}, std::error_code* cleanupError = nullptr) noexcept;
    [[nodiscard]] std::string rollback();

private:
    [[nodiscard]] std::error_code cleanOwnedStage(bool keepRecovery) noexcept;
    struct Publication {
        std::filesystem::path path, recovery;
        media::PublicationReceipt receipt;
        std::error_code rollbackError{};
    };
    std::filesystem::path directory_, stage_, recovery_;
    ExportDestinationHooks hooks_;
    // Set when the former output was copied because the link was refused.
    std::optional<media::FileRevision> recoveryCopy_;
    std::shared_ptr<media::ProjectFileLease> stageOwner_;
    std::optional<ConfirmedExportDestination> replacement_;
    std::vector<std::filesystem::path> jobDirectories_;
    std::vector<Publication> published_;
    bool readyToCommit_ = false, settled_ = false;
    bool recoveryUnflushed_ = false; // the volume could not flush the private copy

};

} // namespace adi::ui

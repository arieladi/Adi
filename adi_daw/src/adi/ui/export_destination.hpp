// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/render/queue.hpp"
#include <functional>

namespace adi::ui {

// Read when the chooser accepts a literal destination. A missing file is a
// binding too: a file that arrives later has not been approved for replacement.
struct ConfirmedExportDestination {
    std::filesystem::path path;
    std::optional<media::FileRevision> existing;
};
[[nodiscard]] ConfirmedExportDestination confirmExportDestination(const std::filesystem::path&);

// One app export, possibly several files. Render into private folders first.
// The OS Trash callback is supplied by the window. Cancel or failure restores
// the old output without overwriting anything another writer put at its path.
class ExportDestinationTransaction {
public:
    explicit ExportDestinationTransaction(std::filesystem::path directory);
    ~ExportDestinationTransaction();
    ExportDestinationTransaction(const ExportDestinationTransaction&) = delete;
    ExportDestinationTransaction& operator=(const ExportDestinationTransaction&) = delete;

    void prepare(std::vector<render::Job>&, const std::optional<ConfirmedExportDestination>&,
                 const std::function<bool(const std::filesystem::path&)>& moveToTrash,
                 std::stop_token = {});
    // All jobs must have succeeded. On error call rollback() and report its
    // warning. On success paths in entries name the delivered files.
    [[nodiscard]] std::string publish(std::vector<render::Entry>&, std::stop_token = {},
                                      media::PublishHooks = {});
    [[nodiscard]] std::string rollback();

private:
    struct Publication {
        std::filesystem::path path;
        std::optional<media::FileRevision> revision;
    };
    std::filesystem::path directory_, stage_, recovery_;
    std::optional<ConfirmedExportDestination> replacement_;
    std::vector<std::filesystem::path> jobDirectories_;
    std::vector<Publication> published_;
    bool settled_ = false;
};

} // namespace adi::ui

// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"

#include <cstdio>
#include <future>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;

void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}
void configuredCollectAndExportAdmitsMediaReaders(bool package) {
    test::TempDirectory song{"document_collect_admission", "song"};
    const auto project = song.path() / "Song.adi";
    std::string error;
    auto document = ui::ProjectDocument::open(project, true, {}, error);
    require(document != nullptr, error);
    auto& store = document->store();
    const auto ledger = media::MediaRetirementLedger::forStore("test.document.collect-admission", store);
    constexpr std::uint32_t domain = 47;
    require(store.configureSongTrash({"FixtureVault", ledger, domain, [](auto) {}}), "configure the native media job domain");
    const auto* file = store.boundFileLease();
    require(file != nullptr, "capture the native identity of the source song");
    const auto nativePath = file->path();
    const auto nativeIdentity = file->identity();
    const auto exclusive = [&] {
        std::error_code lockError;
        return media::ProjectJobAdmission::acquire(nativePath, nativeIdentity, domain,
            media::ProjectJobAdmissionMode::exclusive, lockError);
    };
    require(exclusive() != nullptr, "the native project starts available for maintenance");

    const auto prepare = [&](const fs::path& target, ui::ProjectDocument::ExportJob& job) {
        return package ? document->prepareSongPackage(target, job) : document->prepareCollectAndExport(target, job);
    };
    ui::ProjectDocument::ExportJob job;
    const auto asyncZip = song.path() / "Queued.zip";
    require(prepare(asyncZip, job), document->error());
    const bool heldInQueue = !exclusive();
    bool heldInMediaPhase = false;
    bool heldThroughArchive = false;
    const auto queued = std::async(std::launch::async, [&] {
        media::ArchiveControl archive;
        archive.progress = [&](media::ArchiveProgress progress) {
            if (progress.phase == media::ArchivePhase::CollectMedia)
                heldInMediaPhase = !exclusive();
            if (progress.phase == media::ArchivePhase::Publish)
                heldThroughArchive = !exclusive();
        };
        return ui::ProjectDocument::runCollectAndExport(job, archive);
    }).get();
    require(queued.ok && fs::is_regular_file(asyncZip), queued.error);
    require(exclusive() != nullptr, "returning from the worker releases the domain while the job object is alive");

    ui::ProjectDocument::ExportJob cancelled;
    const auto cancelZip = song.path() / "Cancelled.zip";
    require(prepare(cancelZip, cancelled), document->error());
    std::stop_source stop;
    stop.request_stop();
    const auto cancellation = ui::ProjectDocument::runCollectAndExport(cancelled, {stop.get_token(), {}});
    require(!cancellation.ok && !fs::exists(cancelZip) && exclusive() != nullptr,
            "cancelled worker releases admission without publishing an archive");

    const auto syncZip = song.path() / "Synchronous.zip";
    const auto deniedZip = song.path() / "Denied.zip";
    auto maintenance = exclusive();
    require(maintenance != nullptr, "simulate an active exclusive retirement before a synchronous export");
    const auto refused = store.collectAndExport(deniedZip);
    maintenance.reset();
    require(store.collectAndExport(syncZip).ok && fs::is_regular_file(syncZip) && exclusive() != nullptr,
            "synchronous export succeeds and releases its native admission");
    require(heldInQueue && heldInMediaPhase && heldThroughArchive && !refused.ok && !fs::exists(deniedZip),
            package ? "queued song package holds native admission through archive finish"
                    : "queued and running document exports hold native admission and the synchronous path respects it");
}
} // namespace

int main() {
    try {
        configuredCollectAndExportAdmitsMediaReaders(false);
        configuredCollectAndExportAdmitsMediaReaders(true);
        std::puts("PASS configured Collect and Export holds native admission through worker release");
        return 0;
    } catch (const std::exception& failure) {
        std::printf("FAIL: %s\n", failure.what());
        return 1;
    }
}

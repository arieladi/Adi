// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
void require(bool passed, const std::string& why) {
    if (!passed) throw std::runtime_error(why);
}
void writeTone(const fs::path& path, float sample) {
    audio::WavWriter waveform(path, 48000, 1, audio::WavFormat::Float32);
    std::array<float, 256> frames;
    frames.fill(sample);
    waveform.write(frames.data(), static_cast<std::uint32_t>(frames.size()));
    waveform.close();
}
void defaultCopyEnrolsThroughTheDocument() {
    test::TempDirectory song{"document_owned_import", "song"};
    test::TempDirectory library{"document_owned_import", "library"};
    const auto project = song.path() / "Song.adi";
    const auto libraryFile = library.path() / "Outside.wav";
    const auto placedInPlace = library.path() / "Use in place.wav";
    writeTone(libraryFile, 0.25f);
    writeTone(placedInPlace, 0.5f);
    StoreError openError{};
    auto created = Store::createNewProject(project, openError);
    require(created != nullptr, toString(openError));
    created.reset();
    std::string documentError;
    auto document = ui::ProjectDocument::open(project, false, {}, documentError);
    require(document != nullptr, documentError);
    auto& db = document->store().db();
    const auto track = db.execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    const media::MediaRetirementLedger ledger{"test.document.import-ownership"};
    settings::AppSettings preferences(appdata::App::Daw, song.path() / "preferences.json");
    const auto choices = ui::importChoicesFrom(preferences);
    require(choices.copyIn, "the actual document options copy by default");
    const auto copyJob = document->materialBatchJob({{media::pathUtf8(libraryFile), "Outside"}},
                                                    track, 0, false, choices, {}, 1);
    auto copied = ui::ProjectDocument::prepareMaterialBatch(copyJob);
    require(copied.edit.ok, copied.edit.error);
    require(document->commitMaterialBatch(copied, copyJob, ledger), document->error());
    const auto recorded = ledger.load(db);
    const auto ownedPath = song.path() / "audio/Outside.wav";
    const auto proof = media::blake3FileWithRevision(ownedPath, {});
    require(recorded.owned.size() == 1 && recorded.owned.front().source.relativePath == "audio/Outside.wav" &&
            proof.hash && proof.hash.hex == recorded.owned.front().source.blake3 &&
            proof.revision == recorded.owned.front().revision,
            "the normal document import commits one exact durable receipt with its copied clip");
    require(document->ops().undo().ok && ledger.load(db).owned.size() == 1 && fs::exists(ownedPath),
            "Undo preserves the copy and its provenance for the retained line");
    require(document->synchronise(), document->error());
    const auto referenceJob = document->materialBatchJob({{media::pathUtf8(placedInPlace), "Use in place"}},
                                                         track, 0, false, {}, {}, 2);
    auto referenced = ui::ProjectDocument::prepareMaterialBatch(referenceJob);
    require(referenced.edit.ok && document->commitMaterialBatch(referenced, referenceJob, ledger), document->error());
    require(ledger.load(db).owned.size() == 1 && fs::is_regular_file(placedInPlace),
            "the document callback adds no claim for an explicit use-in-place import");
}
} // namespace

int main() {
    try {
        defaultCopyEnrolsThroughTheDocument();
        std::puts("PASS project document import owns only its published copy");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}

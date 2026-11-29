// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/ui/project_document.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace adi;
using adi::ui::ProjectDocument;
namespace fs = std::filesystem;

int checks = 0;
int failed = 0;

void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failed;
        std::printf("FAIL: %s\n", description);
    }
}

void require(bool value, const std::string& description) {
    if (!value) throw std::runtime_error(description);
}

void create(const fs::path& path, bool readonly = false) {
    StoreError error{};
    auto store = Store::createNewProject(path, error);
    require(bool(store), toString(error));
    if (readonly) store->db().exec("PRAGMA user_version = " + std::to_string((kSchemaMajor + 1) * 1000));
    require(store->close(), store->lastError());
}

media::SongTrashConfiguration configured(const Store& store, std::uint32_t domain = 37) {
    return {"fixture-vault", media::MediaRetirementLedger::forStore("test.document-retirement", store),
            domain, [](media::SongTrashRetirementJob) {}};
}

void writableAndSaveAs() {
    test::TempDirectory tmp{"document_trash_injection", "rebind"};
    const auto original = tmp.path() / "Original.adi";
    const auto saved = tmp.path() / "Destination.adi";
    create(original);
    std::string error;
    {
        const auto ordinary = ProjectDocument::open(original, false, {}, error);
        require(bool(ordinary), error);
        check(!ordinary->store().songTrashAdmissionDomain(), "legacy open stays unconfigured");
    }
    std::vector<fs::path> paths;
    std::vector<media::FileIdentity> identities;
    ProjectDocument::SongTrashFactory factory = [&](const Store& store) {
        paths.push_back(store.path());
        require(store.boundFileLease() != nullptr, "factory sees the native owner");
        identities.push_back(store.boundFileLease()->identity());
        return configured(store);
    };
    auto opening = ProjectDocument::startOpen(original, false, {}, nullptr, factory);
    while (opening->phase() != ProjectDocument::OpenJob::Phase::ready &&
           opening->phase() != ProjectDocument::OpenJob::Phase::failed)
        opening->advance();
    auto doc = opening->takeDocument();
    require(bool(doc), opening->error());
    check(paths == std::vector<fs::path>{original} && doc->store().songTrashAdmissionDomain() == 37,
          "the real writable open calls the factory once before handing out the document");
    if (identities.size() == 1)
        check(doc->store().boundFileLease()->identity() == identities.front(),
              "the first bound ledger belongs to the open native Store");
    else check(false, "the first bound ledger belongs to the open native Store");
    require(doc->saveAs(saved), doc->error());
    check(paths == std::vector<fs::path>{original, saved} && identities.size() == 2 &&
          identities.front() != identities.back() && doc->store().boundFileLease()->identity() == identities.back() &&
          doc->store().songTrashAdmissionDomain() == 37,
          "Save As calls the factory once after adopting the distinct destination");
    check(doc->store().songTrashLedger() && doc->store().songTrashLedger()->load(doc->store().db()).owned.empty() &&
          !fs::exists(tmp.path() / "fixture-vault"),
          "the fresh destination authority starts with no claims and creates no vault on open");
}

void readOnlyNeverConfigures() {
    test::TempDirectory tmp{"document_trash_injection", "read_only"};
    const auto path = tmp.path() / "Future.adi";
    create(path, true);
    int calls = 0;
    std::string error;
    auto doc = ProjectDocument::open(path, false, {}, error, nullptr, [&](const Store& store) {
        ++calls;
        return configured(store);
    });
    require(bool(doc), error);
    check(doc->store().readOnly() && calls == 0 && !doc->store().songTrashAdmissionDomain(),
          "the ordinary newer-major read-only open never invokes the factory");
}

void failureAndInvalidDomainAreNonfatal() {
    test::TempDirectory tmp{"document_trash_injection", "failures"};
    const auto source = tmp.path() / "Failure.adi";
    const auto saved = tmp.path() / "Saved.adi";
    create(source);
    std::string error;
    {
        const auto failedOpen = ProjectDocument::open(source, false, {}, error, nullptr, [](const Store&)
            -> std::optional<media::SongTrashConfiguration> { throw std::runtime_error("policy unavailable"); });
        check(failedOpen && error.empty() && !failedOpen->store().songTrashAdmissionDomain() &&
              failedOpen->warning().find("policy unavailable") != std::string::npos,
              "a throwing optional factory leaves open successful and reports why retirement is disabled");
    }
    {
        const auto declined = ProjectDocument::open(source, false, {}, error, nullptr, [](const Store&)
            -> std::optional<media::SongTrashConfiguration> { return std::nullopt; });
        check(declined && declined->warning().empty() && !declined->store().songTrashAdmissionDomain(),
              "an absent caller policy silently leaves the document unconfigured");
    }
    int attempts = 0;
    auto doc = ProjectDocument::open(source, false, {}, error, nullptr, [&](const Store& store) {
        if (++attempts == 2) throw std::runtime_error("destination policy unavailable");
        return configured(store);
    });
    require(bool(doc), error);
    check(doc->saveAs(saved) && attempts == 2 && doc->store().path() == saved &&
          !doc->store().songTrashAdmissionDomain() &&
          doc->warning().find("destination policy unavailable") != std::string::npos,
          "a failed destination factory cannot undo an adopted Save As or keep the old authority");

    auto invalid = ProjectDocument::open(source, false, {}, error, nullptr, [](const Store& store) {
        return configured(store, 0);
    });
    check(invalid && !invalid->store().songTrashAdmissionDomain() &&
          invalid->warning().find("nonzero") != std::string::npos,
          "a zero domain fails closed without breaking the document");
    StoreError storeError{};
    auto direct = Store::open(source, storeError);
    require(bool(direct), toString(storeError));
    check(!direct->configureSongTrash(configured(*direct, 0)) && !direct->songTrashAdmissionDomain(),
          "the Store configuration itself refuses zero before it can poison reader admission");
}
} // namespace

int main() {
    try {
        writableAndSaveAs();
        readOnlyNeverConfigures();
        failureAndInvalidDomainAreNonfatal();
    } catch (const std::exception& error) {
        std::printf("Fixture failure: %s\n", error.what());
        return 1;
    }
    std::printf("document retirement injection: %d checks, %d failures\n", checks, failed);
    return failed == 0 ? 0 : 1;
}

// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/live_project.hpp"

#include "adi/control/headless_project.hpp"
#include "adi/engine/plan.hpp"
#include "adi/store_rows.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/op_submitter.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

namespace adi::control {
namespace {
constexpr const char* kClosed = "the project is no longer open at this location";
constexpr const char* kActiveDragRefusal = "Finish the active drag or control edit before applying changes.";
constexpr const char* kActiveRecordingOrRenderRefusal =
    "Finish the active recording or track render before applying changes.";
constexpr const char* kOpenPluginEditorRefusal =
    "Close or save the open plug-in editor before replacing or removing that device.";
constexpr const char* kStopPlaybackFirst = "Stop playback first.";

std::optional<std::int64_t> signedIdField(const Payload& payload, const char* key) {
    const auto field = payload.find(key);
    if (field == payload.end() || !field->is_number_integer()) return std::nullopt;
    if (field->is_number_unsigned() &&
        field->get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return std::nullopt;
    return field->get<std::int64_t>();
}

bool deviceSubtreeHasOpenEditor(ui::ProjectDocument& document, SQLite::Database& db, std::int64_t deviceId) {
    if (document.hasPluginEditorState(deviceId)) return true;
    SQLite::Statement read(
        db, "WITH RECURSIVE "
            "devs(id) AS (SELECT ?1 UNION SELECT d.id FROM devices d "
            "JOIN device_chains c ON d.chain_id=c.id JOIN devs p ON c.parent_device_id=p.id) "
            "SELECT id FROM devs");
    read.bind(1, deviceId);
    while (read.executeStep())
        if (document.hasPluginEditorState(read.getColumn(0).getInt64())) return true;
    return false;
}

bool chainSubtreeHasOpenEditor(ui::ProjectDocument& document, SQLite::Database& db, std::int64_t chainId) {
    SQLite::Statement read(
        db, "WITH RECURSIVE "
            "chains(id) AS (SELECT ?1 UNION SELECT c.id FROM device_chains c "
            "JOIN devices d ON d.id=c.parent_device_id JOIN chains p ON p.id=d.chain_id) "
            "SELECT d.id FROM devices d JOIN chains c ON d.chain_id=c.id");
    read.bind(1, chainId);
    while (read.executeStep())
        if (document.hasPluginEditorState(read.getColumn(0).getInt64())) return true;
    return false;
}

bool trackSubtreeHasOpenEditor(ui::ProjectDocument& document, SQLite::Database& db, std::int64_t trackId) {
    SQLite::Statement read(
        db, "WITH RECURSIVE "
            "down(id) AS (SELECT ?1 UNION SELECT t.id FROM tracks t JOIN down d ON t.parent_id=d.id), "
            "chains(id) AS (SELECT id FROM device_chains WHERE track_id IN (SELECT id FROM down) "
            "UNION SELECT c.id FROM device_chains c JOIN devices d ON d.id=c.parent_device_id "
            "JOIN chains p ON p.id=d.chain_id) "
            "SELECT d.id FROM devices d JOIN chains c ON d.chain_id=c.id");
    read.bind(1, trackId);
    while (read.executeStep())
        if (document.hasPluginEditorState(read.getColumn(0).getInt64())) return true;
    return false;
}

bool touchesOpenPluginEditor(ui::ProjectDocument& document, const agent::Changeset& changeset) {
    if (!document.hasPluginEditorState()) return false;
    try {
        auto& db = document.store().db();
        const bool hasRemoval = std::any_of(changeset.ops.begin(), changeset.ops.end(), [](const OpRequest& op) {
            return op.opType == "device.remove" || op.opType == "chain.delete" || op.opType == "track.delete";
        });
        const bool hasTrackDelete = std::any_of(changeset.ops.begin(), changeset.ops.end(), [](const OpRequest& op) {
            return op.opType == "track.delete";
        });
        for (const auto& op : changeset.ops) {
            if (op.opType == "device.loadState") {
                if (const auto dev = signedIdField(op.payload, "dev"); dev && document.hasPluginEditorState(*dev))
                    return true;
            } else if (op.opType == "device.remove" || (hasRemoval && op.opType == "device.move")) {
                if (const auto id = signedIdField(op.payload, "id");
                    id && deviceSubtreeHasOpenEditor(document, db, *id))
                    return true;
            } else if (op.opType == "chain.delete") {
                if (const auto id = signedIdField(op.payload, "id");
                    id && chainSubtreeHasOpenEditor(document, db, *id))
                    return true;
            } else if (op.opType == "track.delete") {
                if (const auto id = signedIdField(op.payload, "id");
                    id && trackSubtreeHasOpenEditor(document, db, *id))
                    return true;
            } else if (hasTrackDelete && op.opType == "track.setParent") {
                if (const auto id = signedIdField(op.payload, "id");
                    id && trackSubtreeHasOpenEditor(document, db, *id))
                    return true;
                if (const auto peers = op.payload.find("companions"); peers != op.payload.end() && peers->is_array()) {
                    for (const auto& peer : *peers) {
                        if (!peer.is_object()) continue;
                        if (const auto id = signedIdField(peer, "id");
                            id && trackSubtreeHasOpenEditor(document, db, *id))
                            return true;
                    }
                }
            }
        }
    } catch (...) {
        return true;
    }
    return false;
}

bool trackOrLineageFrozen(SQLite::Database& db, std::int64_t track, bool includeChildren = true) {
    SQLite::Statement read(
        db, "WITH RECURSIVE "
            "down(id) AS (SELECT ?1 WHERE ?2 UNION SELECT t.id FROM tracks t JOIN down d ON t.parent_id=d.id), "
            "up(id) AS (SELECT ?1 UNION SELECT t.parent_id FROM tracks t JOIN up u ON t.id=u.id "
            "WHERE t.parent_id IS NOT NULL) "
            "SELECT EXISTS(SELECT 1 FROM frozen_renders WHERE track_id IN "
            "(SELECT id FROM down UNION SELECT id FROM up))");
    read.bind(1, track);
    read.bind(2, includeChildren ? 1 : 0);
    return read.executeStep() && read.getColumn(0).getInt() != 0;
}

bool moveTouchesFrozen(SQLite::Database& db, const Payload& move) {
    for (const char* key : {"id", "parent"}) {
        if (const auto field = move.find(key);
            field != move.end() && field->is_number_integer() &&
            trackOrLineageFrozen(db, field->get<std::int64_t>()))
            return true;
    }
    return false;
}

bool touchesFrozenTrack(SQLite::Database& db, const agent::Changeset& changeset) {
    try {
        if (!db.tableExists("frozen_renders") ||
            db.execAndGet("SELECT EXISTS(SELECT 1 FROM frozen_renders)").getInt() == 0)
            return false;
        for (const auto& op : changeset.ops) {
            if (op.opType == "track.setFreeze" || op.opType == "group.setFreezeScope") return true;
            if (op.opType == "track.create") {
                // A new sibling of a frozen track leaves that track intact.
                const auto parent = op.payload.find("parent");
                if (parent != op.payload.end() && parent->is_number_integer() &&
                    trackOrLineageFrozen(db, parent->get<std::int64_t>(), false))
                    return true;
            } else if (op.opType == "track.delete") {
                if (const auto id = op.payload.find("id");
                    id != op.payload.end() && id->is_number_integer() &&
                    trackOrLineageFrozen(db, id->get<std::int64_t>()))
                    return true;
            } else if (op.opType == "track.setParent") {
                if (moveTouchesFrozen(db, op.payload)) return true;
                if (const auto peers = op.payload.find("companions"); peers != op.payload.end() && peers->is_array()) {
                    for (const auto& peer : *peers) {
                        if (peer.is_object() && moveTouchesFrozen(db, peer)) return true;
                    }
                }
            } else if (op.opType == "arranger.splice" || op.opType == "capture.sessionPerformance") {
                if (const auto changes = op.payload.find("changes"); changes != op.payload.end() && changes->is_array()) {
                    for (const auto& change : *changes) {
                        if (!change.is_object()) continue;
                        const auto table = change.find("table");
                        if (table != change.end() && table->is_string() &&
                            (table->get_ref<const std::string&>() == "frozen_renders" ||
                             table->get_ref<const std::string&>() == "frozen_groups" ||
                             table->get_ref<const std::string&>() == "tracks"))
                            return true;
                    }
                }
            }
        }
    } catch (...) {
        return true;
    }
    return false;
}

agent::CandidateValidator routingValidator(ui::ProjectDocument& document, const agent::Changeset& changeset) {
    if (std::none_of(changeset.ops.begin(), changeset.ops.end(), ui::changesRouting)) return {};
    auto prior = engine::planGraph(rows::readModel(document.store())).problems;
    return [&document, prior = std::move(prior)](const rows::Model& candidate, std::string& error) {
        const auto plan = engine::planGraph(candidate);
        if (plan.cycle) {
            error = "That edit would create a routing loop.";
            return false;
        }
        for (const auto& problem : plan.problems) {
            if (std::find(prior.begin(), prior.end(), problem) == prior.end()) {
                error = problem;
                return false;
            }
        }
        // Devices inserted in this transaction have no live input yet.
        return document.session().validateRouting(candidate, error, true);
    };
}
}

LiveProject::LiveProject(ui::ProjectDocument& document, std::shared_ptr<HeadlessProject> reader)
    : path_(document.store().path()), reader_(std::move(reader)),
      writable_(!document.store().readOnly()), document_(&document) {}

std::shared_ptr<LiveProject> LiveProject::open(ui::ProjectDocument& document, std::string& error) {
    auto reader = HeadlessProject::open(document.store().path(), error);
    if (!reader) return nullptr;
    if (reader->projectUuid() != document.store().projectUuid()) {
        error = "the project reader found a different project";
        return nullptr;
    }
    auto live = std::shared_ptr<LiveProject>(new LiveProject(document, std::move(reader)));
    live->publishArms(document);
    return live;
}

// The arm each track's Arm button shows (the lead's answer of 29 December): the Session's arm, which
// puts the Arm switch over the stored arm and adds Auto-arm's arm of the selected track.
void LiveProject::publishArms(ui::ProjectDocument& document) {
    auto shown = std::make_shared<std::map<std::int64_t, bool>>();
    for (const auto& [track, state] : document.recordStates()) (*shown)[track] = state.armed;
    std::lock_guard lock(armMutex_);
    if (!armShown_ || *armShown_ != *shown) armShown_ = std::move(shown);
}

ui::ProjectDocument* LiveProject::ownerDocument() const {
    return document_ && document_->store().path() == path_ ? document_ : nullptr;
}

bool LiveProject::matches(ui::ProjectDocument& document) const {
    return ownerDocument() == &document;
}

void LiveProject::detach() {
    attached_.store(false, std::memory_order_release);
    document_ = nullptr;
    board_.publish(nullptr);
}

const std::string& LiveProject::handle() const { return reader_->handle(); }
std::string LiveProject::projectUuid() const { return reader_->projectUuid(); }
std::string LiveProject::label() const { return live() ? reader_->label() : "Closed project"; }

ReadSnapshot LiveProject::read(std::string& error) {
    if (!live()) {
        error = kClosed;
        return {};
    }
    auto snapshot = reader_->read(error);
    std::shared_ptr<const std::map<std::int64_t, bool>> shown;
    {
        std::lock_guard lock(armMutex_);
        shown = armShown_;
    }
    if (shown)
        for (auto& [track, armed] : snapshot.armShown)
            if (const auto it = shown->find(track); it != shown->end()) armed = it->second;
    return snapshot;
}

std::optional<std::int64_t> LiveProject::head(std::string& error) {
    if (live()) return reader_->head(error);
    error = kClosed;
    return std::nullopt;
}

std::string LiveProject::fileSchema() { return live() ? reader_->fileSchema() : std::string{}; }

agent::Preview LiveProject::preview(const agent::Changeset& changeset, const agent::Limits& limits) {
    if (auto* document = ownerDocument()) {
        if (document->exporting()) {
            agent::Preview result;
            result.refusal = agent::Refusal::ReadOnly;
            result.error = kExportEditRefusal;
            return result;
        }
        try {
            return agent::preview(document->store(), changeset, limits, routingValidator(*document, changeset));
        } catch (const std::exception& e) {
            agent::Preview result;
            result.refusal = agent::Refusal::Invalid;
            result.error = e.what();
            return result;
        }
    }
    agent::Preview result;
    result.refusal = agent::Refusal::ReadOnly;
    result.error = kClosed;
    return result;
}

std::optional<Tier> LiveProject::agentTierOverride() {
    return live() ? reader_->agentTierOverride() : std::optional<Tier>{Tier::Observe};
}

bool LiveProject::allowsAutomaticApply() const { return live() && writable_; }

agent::ApplyResult LiveProject::applyChangeset(const agent::Changeset& changeset, const agent::Limits& limits) {
    auto* document = ownerDocument();
    if (!document) return {false, agent::Refusal::ReadOnly, kClosed};
    if (document->exporting()) return {false, agent::Refusal::ReadOnly, kExportEditRefusal};
    if (document->recording() || document->landingTake() || document->trackRenderRunning())
        return {false, agent::Refusal::ReadOnly, kActiveRecordingOrRenderRefusal};
    if (document->mixerDragging() || document->hasPendingParameterGestures())
        return {false, agent::Refusal::ReadOnly, kActiveDragRefusal};
    if (touchesOpenPluginEditor(*document, changeset))
        return {false, agent::Refusal::ReadOnly, kOpenPluginEditorRefusal};
    if (document->playbackHoldsFreeze() && touchesFrozenTrack(document->store().db(), changeset))
        return {false, agent::Refusal::ReadOnly, kStopPlaybackFirst};

    agent::CandidateValidator validateRouting;
    try {
        validateRouting = routingValidator(*document, changeset);
    } catch (const std::exception& e) {
        return {false, agent::Refusal::Invalid, e.what()};
    }

    ui::OpSubmitter submitter(document->store(), document->view(), Actor::Agent, changeset.actorDetail);
    submitter.followOverrides(document->session().overriddenLanes());
    agent::ApplyResult applied;
    try {
        (void)submitter.commitPrepared([&](Store& store, Actor) {
            applied = agent::apply(store, changeset, limits, validateRouting);
            CommitResult journal;
            journal.ok = applied.ok;
            journal.txnId = applied.txnId;
            journal.seqs = applied.seqs;
            return journal;
        });
    } catch (...) {
        // A failed view refresh cannot turn a durable commit into a refusal.
        if (!applied.ok) throw;
    }
    if (applied.ok) {
        try {
            if (!document->synchronise())
                applied.error = "Edit saved, but playback could not update. " + document->error();
        } catch (...) {
            // The durable transaction must never be retried as a refusal.
            applied.error = "Edit saved, but playback could not update.";
        }
    }
    return applied;
}

bool LiveProject::wasApplied(const std::string& actorDetail) {
    return ownerDocument() && reader_->wasApplied(actorDetail);
}

bool LiveProject::live() const { return attached_.load(std::memory_order_acquire); }

std::shared_ptr<const TelemetryFrame> LiveProject::telemetry() const {
    return live() ? board_.latest() : nullptr;
}

std::string LiveProject::applyHint() const { return "Review this changeset in ADI."; }

void LiveProject::publishTelemetry(std::int64_t nowMs) {
    auto* document = ownerDocument();
    if (!document) return;
    publishArms(*document);
    const auto& session = document->session();
    auto& transport = document->mailbox();
    MeterTaps taps;
    if (const auto snapshot = document->view().committed()) {
        taps.strips.reserve(snapshot->tracks.size());
        for (const auto& track : snapshot->tracks)
            if (const auto* strip = session.strips().stripFor(track->id))
                taps.strips.emplace_back(track->id, &strip->meter());
    }
    taps.main = &session.mainLoudness().readout();
    taps.transport = [&transport] {
        return TransportReading{transport.playing(), transport.position(), transport.sampleRate()};
    };
    board_.publish(sample(taps, ++sequence_, nowMs));
}

}  // namespace adi::control

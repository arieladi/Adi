// SPDX-License-Identifier: AGPL-3.0-or-later
#include "editing_day_song.hpp"
#include "adi/take_lane_ops.hpp"
#include "adi/fade_commands.hpp"
#include "adi/note_transforms.hpp"
#include <chrono>
#include <iostream>
#include <numeric>
#include <string_view>
#include <optional>
#include <sstream>

namespace day {
struct Random {
    std::uint64_t state;
    std::uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
};

struct Action {
    Id number;
    OpRequest op;
    bool listen, save;
    std::string describe() const {
        std::ostringstream out;
        out << number << ". " << op.label;
        for (const auto& [name, value] : op.payload.items())
            out << " " << name << "=" << value.dump();
        return out.str();
    }
};
using Chain = std::vector<Action>;
using Counts = std::map<std::string, std::uint64_t>;
struct Stats {
    Counts committed, refused, plans;
    std::map<std::string, std::set<std::string>> reasons;
    std::set<std::string> generated;
    std::uint64_t steps = 0, seeds = 0, saves = 0, transfers = 0;
    void print() {
        for (const auto& [name, n] : plans)
            std::cout << "gesture " << name << " attempts=" << n << " refused=" << refused[name] << '\n';
        std::size_t used = 0;
        for (const auto& op : OpRegistry::instance().all()) {
            const std::string name(op.name);
            const auto count = committed[name];
            used += count ? 1U : 0U;
            std::cout << name << " used=" << count << " refused=" << refused[name];
            if (!count) {
                if (refused[name]) std::cout << " refused because " << *reasons.at(name).begin();
                else if (generated.contains(name)) std::cout << " not drawn in this run";
                else if (op.ephemeral || op.scope == Scope::Transport) std::cout << " performance control";
                else if (op.scope == Scope::Session || name.starts_with("scene.") || name.starts_with("session."))
                    std::cout << " arrangement only";
                else if (name.find("restore") != std::string::npos || name.starts_with("history."))
                    std::cout << " internal replay";
                else if (name.starts_with("device.") || name.starts_with("pluginRef."))
                    std::cout << " rack only, no hosted plug-in";
                else if (name.starts_with("groove.") || name.starts_with("chain.setDrum") ||
                         name.starts_with("clip.setPitch") || name.starts_with("clip.mergePitch") ||
                         name.starts_with("clip.splitPitch") || name == "clip.setProgram" ||
                         name == "clip.setGroove" || name == "audioClip.setRam" ||
                         name == "audioClip.setEnvelope" || name == "note.setVariation" ||
                         name == "chain.setColor" || name == "chain.setPan" || name == "chain.setVolume")
                    std::cout << " staged feature outside the native fixture";
                else if (name.starts_with("tuning.") || name.find("KeyEvent") != std::string::npos ||
                         name == "project.setKeyScale")
                    std::cout << " default project tuning throughout";
                else if (name.starts_with("controller.") || name.starts_with("capture.") ||
                         name.starts_with("cc.") || name == "track.setInput")
                    std::cout << " no external input or controller stream";
                else if (name.starts_with("media.") || name == "audioClip.setSource")
                    std::cout << " fixed generated sources";
                else if (name == "group.setSumming")
                    std::cout << " avoid stochastic console processing";
                else std::cout << " no generator for " << op.summary;
            }
            std::cout << '\n';
        }
        std::cout << "seeds=" << seeds << " steps=" << steps << " save checks=" << saves
                  << " paired pastes=" << transfers << " commands=" << used << "/"
                  << OpRegistry::instance().all().size() << std::endl;
    }
};

// Use the live registry for names and labels, plus domain-specific argument
// builders. Freeze operands before replay so removing a step never rerolls it.
Chain generate(std::uint64_t seed, Id count, Stats& stats) {
    Random random{seed};
    Chain chain;
    for (Id i = 1; i <= count; ++i) {
        const Id v = static_cast<Id>(random.next() % 96);
        const bool on = v % 2 != 0;
        const Id track = 1 + static_cast<Id>(random.next() % 5);
        const Id clip = 1 + static_cast<Id>(random.next() % 5);
        const Id lane = 1 + static_cast<Id>(random.next() % 2);
        const auto label = "Variation " + std::to_string(v);
        const auto db = static_cast<double>(v) * .25 - 24;
        const auto pan = static_cast<double>(v - 48) / 48;
        const Id pos = (12 + v % 4) * beat;
        const Id slot = 10 + v % 3;
        const Id time = beat * (v % 8) / 4;
        const Id destination = beat * (64 + 8 * i);
        std::vector<OpRequest> choices;
        const auto add = [&](const std::string& name, Payload payload) {
            const auto* descriptor = OpRegistry::instance().find(name);
            need(descriptor != nullptr, "unknown generator", name);
            auto& op = choices.emplace_back();
            op.opType = descriptor->name;
            op.label = descriptor->summary;
            op.payload = std::move(payload);
            stats.generated.insert(name);
        };
        const auto plan = [&](const char* name, Payload payload) {
            auto& op = choices.emplace_back();
            op.label = name;
            op.payload = std::move(payload);
        };
        add("group.setSummingFlavor", {{"id",3},{"flavor",on ? "console.md" : "console9"}});
        add("mixer.setPanMode", {{"id",track},{"mode",on ? "split" : "stereo"}});
        add("mixer.setPanLeft", {{"id",track},{"pan",pan}});
        add("mixer.setPanRight", {{"id",track},{"pan",pan}});
        add("track.setKeepMonitoringLatency", {{"id",lane},{"on",on}});
        add("track.setPlayQuantize", {{"id",2},{"on",on},{"grid","1/16"}});
        add("track.setRecordQuantize", {{"id",2},{"on",on},{"grid","1/16"}});
        add("clip.setScale", {{"id",2},{"root",v % 12},{"scale","major"},{"mask",2741}});
        add("arranger.setLoopRange", {{"start",time},{"end",time + beat * 4}});
        add("routing.connect", {{"id",30},{"srcKind","track"},{"src",5},
                                {"dstKind","track"},{"dst",4},{"kind","send"}});
        add("routing.disconnect", {{"id",30}});
        add("remark.add", {{"id",slot},{"kind","track"},{"target",track},{"author","user"},
                           {"text",label},{"created",i}});
        add("remark.edit", {{"id",slot},{"text",label}});
        add("remark.resolve", {{"id",slot},{"resolved",on}});
        add("remark.remove", {{"id",slot}});
        add("automation.setLaneEnabled", {{"id",1},{"value",on}});
        add("automation.setLaneVisible", {{"id",1},{"value",on}});
        add("automation.setDefaultValue", {{"id",1},{"value",db}});
        add("project.setName", {{"name",label}});
        add("project.insertTempoEvent", {{"pos",pos},{"bpm",90.0 + static_cast<double>(v)}});
        add("project.removeTempoEvent", {{"pos",pos}});
        add("project.insertTimeSignature", {{"pos",pos},{"num",2 + v % 6},{"den",4}});
        add("project.removeTimeSignature", {{"pos",pos}});
        add("track.create", {{"id",slot},{"kind",on ? "audio" : "midi"},{"name",label},{"index",slot}});
        add("track.delete", {{"id",slot}});
        add("track.setParent", {{"id",slot},{"parent",3}});
        add("track.rename", {{"id",track},{"name",label}});
        add("track.setMute", {{"id",track},{"muted",on}});
        add("track.setSolo", {{"id",track},{"soloed",on}});
        add("track.setSoloDefeat", {{"id",track},{"defeat",on}});
        add("track.setArm", {{"id",lane},{"armed",on}});
        add("track.setMonitorMode", {{"id",lane},{"mode",v % 3}});
        add("track.setColor", {{"id",track},{"color",v % 60}});
        add("track.setAutomationMode", {{"id",track},{"mode",v % 3}});
        add("track.setLocked", {{"id",slot},{"locked",on}});
        add("track.setKind", {{"id",slot},{"kind",on ? "midi" : "audio"}});
        add("track.setTimeBase", {{"id",slot},{"base",v % 2}});
        add("group.setSummingDrive", {{"id",3},{"db",pan * 6.0}});
        add("mixer.setVolume", {{"id",track},{"db",db}});
        add("mixer.setInputGain", {{"id",track},{"db",db}});
        add("mixer.setPan", {{"id",track},{"pan",pan}});
        add("mixer.setWidth", {{"id",track},{"width",1.0 + pan}});
        add("mixer.setPhaseInvert", {{"id",track},{"inverted",on}});
        add("mixer.setDelay", {{"id",track},{"samples",v - 48}});
        add("routing.setPreFader", {{"id",6},{"pre",on}});
        add("routing.setEnabled", {{"id",6},{"enabled",on}});
        add("routing.setGain", {{"id",6},{"db",db}});
        add("routing.setPan", {{"id",6},{"pan",pan}});
        add("chain.setMute", {{"id",lane + 1},{"muted",on}});
        add("chain.setSolo", {{"id",lane + 1},{"soloed",on}});
        add("chain.create", {{"id",slot},{"device",1},{"name",label},{"ord",slot}});
        add("chain.delete", {{"id",slot}});
        add("device.setEnabled", {{"id",1},{"enabled",on}});
        add("device.rename", {{"id",1},{"name",label}});
        add("device.setPreset", {{"dev",1},{"preset",label}});
        add("lane.rename", {{"id",lane},{"name",label}});
        add("lane.reorder", {{"track",1},{"lanes",Payload::array({lane,3 - lane})}});
        add("lane.setMute", {{"id",lane},{"on",on}});
        add("clip.create", {{"id",slot},{"track",2},{"kind","midi"},{"pos",slot * beat},{"length",beat}});
        add("clip.delete", {{"id",slot}});
        add("clip.move", {{"id",2},{"track",2},{"to",time}});
        add("clip.resize", {{"id",2},{"pos",0},{"length",beat * (4 + v % 3)}});
        add("clip.setColor", {{"id",clip},{"color",v % 60}});
        add("clip.setName", {{"id",clip},{"name",label}});
        add("clip.setMute", {{"id",clip},{"muted",on}});
        add("audioClip.setTranspose", {{"id",3},{"semitones",static_cast<double>(v % 25 - 12)}});
        add("clip.setGain", {{"id",1},{"gain",db}});
        add("clip.setTimeSignature", {{"id",lane},{"num",2 + v % 7},{"den",4}});
        add("clip.setLoop", {{"id",2},{"on",on},{"start",0},{"length",beat * 2}});
        add("clip.setStartMarker", {{"id",2},{"ticks",time / 2}});
        add("clip.setEndMarker", {{"id",2},{"ticks",beat * 3 + time / 2}});
        add("note.insert", {{"clip",2},{"note",slot},{"start",time},{"dur",beat / 4},
                            {"key",24 + v},{"vel",v + 1}});
        add("note.delete", {{"clip",2},{"note",slot}});
        add("note.move", {{"clip",2},{"note",1},{"key",24 + v},{"start",time}});
        add("note.resize", {{"clip",2},{"note",1},{"dur",beat / (2 + v % 6)}});
        add("note.setVelocity", {{"clip",2},{"note",1},{"vel",v + 1}});
        add("note.setMute", {{"clip",2},{"note",1},{"muted",on}});
        add("marker.create", {{"id",slot},{"pos",pos},{"name",label}});
        add("marker.rename", {{"id",slot},{"name",label}});
        add("marker.move", {{"id",slot},{"pos",time}});
        add("marker.setNote", {{"id",slot},{"text",label}});
        add("marker.setPrompt", {{"id",slot},{"text",label}});
        add("marker.setColor", {{"id",slot},{"color",v % 60}});
        add("marker.delete", {{"id",slot}});
        const auto point = [&](Id id) {
            return Payload::array({{{"id",id},{"time",time},{"value",db},{"curve",1},{"tension",0.0}}});
        };
        choices.push_back(automation::writePoints(1,1,nullptr,point(slot)));
        choices.push_back(automation::movePoints(1,1,nullptr,point(1)));
        choices.push_back(automation::deletePoints(1,1,nullptr,Payload::array({slot})));
        choices.push_back(automation::setCurve(1,1,nullptr,Payload::array({1}),1,pan));
        const std::array<std::uint64_t,2> ids{1,UINT64_MAX - 4};
        choices.push_back(notes::transposeRequest(2, ids, on ? 1 : -1));
        notes::QuantizeSettings quantize;
        quantize.gridTicks = beat / 2;
        quantize.strength = on ? 5000 : 10000;
        choices.push_back(notes::quantizeRequest(2, ids, quantize));
        const clip_volume::Envelope envelope{{0,db,0},{frames / 2,db / 2,pan},{frames,0,0}};
        choices.push_back(clip_volume::set(1, envelope));
        for (auto& op : choices) {
            const auto* descriptor = OpRegistry::instance().find(op.opType);
            need(descriptor != nullptr, "command generator");
            op.label = descriptor->summary;
            stats.generated.insert(op.opType);
        }
        plan("Apply default fade", {{"in",on}});
        plan("Move warp marker", {{"tick",beat / 8 + time / 8}});
        plan("Set beat origin", {{"tick",time / 8}});
        plan("Reverse audio", {{"clip",1}});
        plan("Choose take", {{"clip",2 + lane}});
        plan("Add take lane", {{"lane",slot}});
        add("lane.delete", {{"id",slot}});
        plan("Duplicate clip", {{"clip",lane},{"id",10000 * i},{"at",destination}});
        plan("Paste in both songs", {{"clip",lane},{"id",10000 * i},{"at",destination}});
        // Regular paired paste and a guaranteed invalid edit even in the short gate.
        std::size_t pick = static_cast<std::size_t>(random.next() % choices.size());
        if (i == 1 || i == count || i % 29 == 0) {
            pick = choices.size() - 1;
            if (i == 1 || i == count) choices[pick].payload["clip"] = i == 1 ? 1 : 2;
        } else if (i == 2) {
            pick = choices.size();
            add("clip.delete", {{"id",999999}});
        }
        const bool listen = random.next() % 17 == 0;
        const bool save = random.next() % 47 == 0;
        chain.push_back({i, std::move(choices[pick]), listen, save});
    }
    return chain;
}

Tables clipRows(Store& song, Id id, bool source = false) {
    const auto key = std::to_string(id);
    Tables result;
    result["clips"] = readRows(song, "SELECT * FROM clips WHERE id=" + key, {"id","track_id","pos_ticks"});
    for (const auto* table : {"event_streams","note_expression","audio_clips","automation_data",
                              "automation_segment_ranges","clip_properties","clip_playback_details",
                              "clip_warp_fade_domains","clip_volume_envelopes","clip_fade_shapes",
                              "clip_beat_origins","clip_warp_settings","clip_launch"}) {
        result[table] = readRows(song, "SELECT * FROM " + std::string(table) + " WHERE clip_id=" + key,
                                 {"id","clip_id","media_id","data_id"});
    }
    result["extensions"] = readRows(song, "SELECT * FROM extensions WHERE scope_kind='clip' AND scope_id=" +
                                    key, {"id","scope_id"});
    if (!result.at("audio_clips").empty()) {
        const auto mediaId = song.db().execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=" + key).getInt64();
        result["sample"] = {{{"bytes",sample(song, mediaId)}}};
        // A clipboard image makes implicit Warp fades explicit so their
        // original source ticks survive a move across a tempo change.
        // Derive only absent pairs from the source, never from the paste.
        if (source && result.at("audio_clips").at(0).at("warp_enabled") == "I1") {
            const auto& clip = result.at("clips").at(0);
            const auto ticks = [&](const char* field) { return std::stoll(clip.at(field).substr(1)); };
            const Id begin = ticks("content_offset_ticks");
            const Id end = begin + ticks("length_ticks");
            const Id in = ticks("fade_in_ticks"), out = ticks("fade_out_ticks");
            auto& domains = result.at("clip_warp_fade_domains");
            if (domains.empty() && (in || out))
                domains.push_back({{"in_begin_ticks","N"},{"in_end_ticks","N"},
                                   {"out_begin_ticks","N"},{"out_end_ticks","N"}});
            if (in && domains.front().at("in_begin_ticks") == "N") {
                domains.front()["in_begin_ticks"] = "I" + std::to_string(begin);
                domains.front()["in_end_ticks"] = "I" + std::to_string(begin + in);
            }
            if (out && domains.front().at("out_begin_ticks") == "N") {
                domains.front()["out_begin_ticks"] = "I" + std::to_string(end - out);
                domains.front()["out_end_ticks"] = "I" + std::to_string(end);
            }
        }
    }
    return result;
}
void account(Store& song, const CommitResult& result, Stats& stats) {
    SQLite::Statement query(song.db(), "SELECT op_type FROM ops WHERE seq=?");
    for (auto seq : result.seqs) {
        query.bind(1, seq);
        need(query.executeStep(), "committed command missing");
        ++stats.committed[query.getColumn(0).getString()];
        query.reset();
    }
}
CommitResult paste(Store& song, Id source, Id id, Id at, bool duplicate, Stats& stats) {
    const auto expected = clipRows(song, source, true);
    const Id track = source;
    const auto copy = clip_edit::copyClip(song, source, 48000);
    need(copy.ok, "copy clip", copy.error);
    const auto apply = [&](Store& target, Id destination, const std::string& action) {
        const clip_edit::TimePoint point{0,at};
        const auto edit = duplicate ? clip_edit::prepareDuplicate(target, source, id, destination, point, 48000)
                                    : clip_edit::preparePaste(target, copy, id, destination, point, 48000);
        need(edit.ok, action + " prepare", edit.error);
        const auto result = clip_edit::commitPrepared(target, edit);
        need(result.ok, action + " commit", result.error);
        same(expected, clipRows(target, id), action);
        SQLite::Statement row(target.db(), "SELECT track_id,pos_ticks FROM clips WHERE id=?");
        row.bind(1,id);
        need(row.executeStep() && row.getColumn(0).getInt64() == destination &&
             row.getColumn(1).getInt64() == at, action + " placement");
        return result;
    };
    if (!duplicate) {
        test::TempDirectory other("editing_day", "receiver");
        auto receiver = openSong(other.path() / "other.adi", true);
        receiver->db().exec("INSERT INTO tracks(id,kind,name) VALUES(7,'audio','A'),(8,'midi','B'),"
                            "(9,'master','Main')");
        const auto before = material(*receiver);
        const auto result = apply(*receiver, track + 6, "foreign paste");
        account(*receiver, result, stats);
        const auto after = material(*receiver);
        integrity(*receiver, true);
        need(History(*receiver).undo().ok, "undo foreign paste");
        same(before, material(*receiver), "undo foreign paste");
        need(History(*receiver).redo().ok, "redo foreign paste");
        same(after, material(*receiver), "redo foreign paste");
        ++stats.transfers;
    }
    return apply(song, track, duplicate ? "duplicate" : "local paste");
}

CommitResult perform(Store& song, const OpRequest& op, Stats& stats) {
    if (!op.opType.empty()) return OpJournal(song).commit(op);
    ++stats.plans[op.label];
    using namespace clip_edit;
    const auto value = [&](const char* key) { return op.payload.at(key).get<Id>(); };
    if (op.label == "Add take lane")
        return OpJournal(song).commit(createTakeLane(song, value("lane"), 1));
    PreparedEdit edit;
    if (op.label == "Apply default fade")
        edit = prepareDefaultFade(song, 1, op.payload.at("in").get<bool>());
    else if (op.label == "Move warp marker")
        edit = prepareWarpMarkerEdit(song, 1, WarpMarkerChange::Move, {frames/2,value("tick")}, 48000);
    else if (op.label == "Set beat origin")
        edit = prepareBeatOrigin(song, 1, value("tick"), 48000);
    else if (op.label == "Reverse audio")
        edit = prepareReverse(song, std::array<Id,1>{1}, std::nullopt, 48000);
    else if (op.label == "Choose take")
        edit = prepareChooseTake(song, value("clip"), 48000);
    else return paste(song, value("clip"), value("id"), value("at"), op.label == "Duplicate clip", stats);
    if (!edit.ok) {
        CommitResult refused;
        refused.error = edit.error;
        return refused;
    }
    return commitPrepared(song, edit);
}

void travel(Store& song, bool forward, const Tables& expected, const std::string& label) {
    const auto result = forward ? History(song).redo() : History(song).undo();
    need(result.ok, label, result.error);
    same(expected, material(song), label);
}

void run(std::uint64_t seed, const Chain& chain, Stats& stats, std::size_t& attempted) {
    test::TempDirectory temp("editing_day", "original");
    auto song = openSong(temp.path() / "song.adi", true);
    seedSong(*song, seed);
    integrity(*song, true);
    const auto first = render(*song);
    need(std::any_of(first.begin(), first.end(), [](auto bits) { return (bits & 0x7fffffffU) != 0; }),
         "silent fixture");
    std::vector<Tables> states{material(*song)};
    for (const auto& action : chain) {
        ++attempted;
        ++stats.steps;
        const auto head = History(*song).head();
        const auto logged = OpJournal(*song).count();
        const auto before = action.listen ? render(*song) : Audio{};
        const auto result = perform(*song, action.op, stats);
        if (result.ok && result.seqs.empty()) {
            need(action.op.opType.empty() && History(*song).head() == head &&
                 OpJournal(*song).count() == logged, "unexpected empty commit");
            same(states.back(), material(*song), "empty edit");
        } else if (!result.ok) {
            const auto name = action.op.opType.empty() ? action.op.label : action.op.opType;
            ++stats.refused[name];
            need(!result.error.empty() || !result.issues.empty(), "unexplained refusal", name);
            stats.reasons[name].insert(result.error.empty() ? result.issues.front().problem : result.error);
            need(History(*song).head() == head && OpJournal(*song).count() == logged, "refusal history", name);
            same(states.back(), material(*song), "refusal");
            if (action.listen) need(render(*song) == before, "refusal render");
        } else {
            account(*song, result, stats);
            integrity(*song);
            auto after = material(*song);
            const auto heard = action.listen ? render(*song) : Audio{};
            travel(*song, false, states.back(), "undo");
            if (action.listen) need(render(*song) == before, "undo render");
            travel(*song, true, after, "redo");
            if (action.listen) need(render(*song) == heard, "redo render");
            states.push_back(std::move(after));
        }
        if (action.save) {
            saves(song, temp.path() / std::to_string(action.number), render(*song));
            ++stats.saves;
        }
    }
    const auto final = render(*song);
    saves(song, temp.path() / "final", final);
    ++stats.saves;
    for (auto i = states.size() - 1; i > 0; --i)
        travel(*song, false, states[i - 1], "rewind");
    need(!History(*song).canUndo() && render(*song) == first, "rewind root");
    for (std::size_t i = 1; i < states.size(); ++i)
        travel(*song, true, states[i], "forward");
    need(!History(*song).canRedo() && render(*song) == final, "forward tip");
    integrity(*song, true);
    ++stats.seeds;
}

struct Problem {
    std::string key, detail;
    std::size_t attempted;
};
std::optional<Problem> attempt(std::uint64_t seed, const Chain& chain, Stats& stats) {
    std::size_t attempted = 0;
    try {
        run(seed, chain, stats, attempted);
    } catch (const Failure& f) {
        return Problem{f.key, f.what(), attempted};
    } catch (const std::exception& e) {
        return Problem{e.what(), e.what(), attempted};
    }
    return {};
}

template<class Reproduces>
Chain reduceFailure(const Chain& original, const Reproduces& fails) {
    // A trial can run a complete song. Limit every phase, including the
    // first pass, and always return a chain known to reproduce the failure.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    const std::size_t limit = original.size() <= 32 ? 64 : 256;
    std::size_t trials = 1; // The first trial checks the empty chain.
    const auto startTrial = [&] {
        if (trials >= limit || std::chrono::steady_clock::now() >= deadline) return false;
        ++trials;
        return true;
    };
    if (fails({})) return {};
    Chain best = original;
    // Remove contiguous chunks to bound the search. Non-monotone dependencies
    // (create, edit, erase) mean a deletion fixed point alone is insufficient.
    for (auto width = best.size() / 2; width > 0; width /= 2) {
        for (std::size_t i = 0; i + width <= best.size();) {
            if (!startTrial()) return best;
            auto trial = best;
            const auto first = trial.begin() + static_cast<std::ptrdiff_t>(i);
            trial.erase(first, first + static_cast<std::ptrdiff_t>(width));
            if (fails(trial)) best = std::move(trial);
            else i += width;
        }
    }
    // A later deletion can make an earlier step removable.
    for (std::size_t i = best.size(); i > 0;) {
        if (!startTrial()) return best;
        auto trial = best;
        --i;
        trial.erase(trial.begin() + static_cast<std::ptrdiff_t>(i));
        if (fails(trial)) {
            best = std::move(trial);
            i = best.size();
        }
    }
    // Only search shorter subsequences of small inputs with leftover budget.
    if (original.size() > 32) return best;
    for (std::size_t length = 1; length < best.size(); ++length) {
        std::vector<std::size_t> indices(length);
        std::iota(indices.begin(), indices.end(), std::size_t{0});
        for (;;) {
            if (!startTrial()) return best;
            Chain trial;
            for (auto index : indices) trial.push_back(original[index]);
            if (fails(trial)) return trial;
            auto j = length;
            while (j && indices[j - 1] == original.size() - length + j - 1) --j;
            if (!j) break;
            ++indices[j - 1];
            for (; j < length; ++j) indices[j] = indices[j - 1] + 1;
        }
    }
    return best;
}

Chain shortest(std::uint64_t seed, const Chain& original, const std::string& key) {
    const auto fails = [&](const Chain& candidate) {
        // A paste row mismatch can only occur at its corresponding gesture.
        // Avoid replaying thousands of unrelated single-step candidates.
        const bool pasteRows = key.starts_with("foreign paste/") || key.starts_with("local paste/");
        if ((pasteRows || key.starts_with("duplicate/")) &&
            std::none_of(candidate.begin(), candidate.end(), [&](const auto& action) {
                return action.op.label == (pasteRows ? "Paste in both songs" : "Duplicate clip");
            })) return false;
        Stats scratch;
        const auto result = attempt(seed, candidate, scratch);
        return result && result->key == key;
    };
    return reduceFailure(original, fails);
}

bool play(std::uint64_t seed, Id steps, Stats& stats, const std::vector<Id>& replay = {}) {
    auto chain = generate(seed, steps, stats);
    if (!replay.empty()) {
        Chain selected;
        for (const Id number : replay) {
            if (number < 1 || number > steps || (!selected.empty() && number <= selected.back().number))
                throw std::invalid_argument("use increasing step numbers in range");
            selected.push_back(chain.at(static_cast<std::size_t>(number - 1)));
        }
        chain = std::move(selected);
    }
    std::cout << "seed=" << seed << " steps=" << steps << std::endl;
    const auto problem = attempt(seed, chain, stats);
    if (!problem) return true;
    chain.resize(problem->attempted);
    std::cerr << "FAIL seed=" << seed << " after " << chain.size() << " edits: " << problem->detail << '\n';
    if (!chain.empty()) std::cerr << chain.back().describe() << '\n';
    Stats scratch;
    const auto second = attempt(seed, chain, scratch);
    if (!second || second->key != problem->key) {
        std::cerr << "Not reproduced on second run\n";
        return false;
    }
    std::cerr << "Confirmed, reducing " << chain.size() << " edits\n";
    const auto reduced = shortest(seed, chain, problem->key);
    const auto confirmed = attempt(seed, reduced, scratch);
    std::cerr << "Reproduced twice. Seed " << seed << ", " << reduced.size() << " edits\n";
    for (const auto& step : reduced) std::cerr << step.describe() << '\n';
    if (!confirmed || confirmed->key != problem->key) std::cerr << "Reduced case is intermittent\n";
    else std::cerr << confirmed->detail << '\n';
    return false;
}

void checkReduction() {
    for (const std::size_t count : {12U, 128U}) {
        Chain edits(count);
        for (std::size_t i = 0; i < count; ++i) edits[i].number = static_cast<Id>(i + 1);
        std::size_t calls = 0;
        const auto reduced = reduceFailure(edits, [&](const Chain& trial) {
            ++calls;
            return trial.size() >= 4;
        });
        need(reduced.size() == 4 && calls <= (count == 12 ? 64U : 256U), "bounded four-step reduction",
             std::to_string(calls) + " trials on " + std::to_string(count) + " edits");
    }
}

void checkEnvelopeBounds() {
    test::TempDirectory temp("editing_day", "bounds");
    auto song = openSong(temp.path() / fs::path(u8"\u97f3\u697d.adi"), true);
    seedSong(*song, 44);
    const clip_volume::Envelope envelope{{0, -6, 0}, {8000, 0, 0}};
    need(OpJournal(*song).commit(clip_volume::set(3, envelope)).ok, "add volume points");
    (void)savedBytes(song);
    auto& db = song->db();
    db.exec("UPDATE audio_clips SET src_len_frames=7000 WHERE media_id=2");
    const auto result = [&](const std::string& length) {
        db.exec("UPDATE media_files SET frames=" + length + " WHERE id=2");
        try { integrity(*song); }
        catch (const Failure& failure) { return failure.key; }
        return std::string{};
    };
    need(result("8000").empty(), "volume point at media end");
    need(result("7999") == "volume point bounds", "volume point past media end");
    need(result("NULL") == "volume clip media", "missing source length");
    db.exec("UPDATE media_files SET frames=16000 WHERE id=2");
    const clip_volume::Envelope longer{{0, -6, 0}, {16000, 0, 0}};
    need(OpJournal(*song).commit(clip_volume::set(3, longer)).ok, "add points for a longer source");
    integrity(*song);
}

int execute(int argc, char** argv) {
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    Stats stats;
    bool ok = true;
    if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--short")) {
        checkReduction();
        checkEnvelopeBounds();
        // 1459 pastes after an implicit Fade and drives the group.
        // 44 moves notes and edits both clip volume and a Warp marker.
        for (const auto seed : {1459ULL, 44ULL}) {
            if (!play(seed, 12, stats)) {
                ok = false;
                break;
            }
        }
        if (ok) need(stats.transfers >= 5 && stats.saves >= 2 && stats.steps == 24 &&
                     stats.committed.contains("clip.setVolumeEnvelope") && stats.committed.contains("clip.setFades") &&
                     stats.refused["clip.delete"] >= 2 && stats.committed.size() >= 10, "short coverage");
    } else {
        std::vector<Id> replay;
        if (argc > 4) {
            if (std::string_view(argv[3]) != "--replay")
                throw std::invalid_argument("expected seed steps --replay step [step ...]");
            for (int i = 4; i < argc; ++i) replay.push_back(std::stoll(argv[i]));
        }
        auto seed = static_cast<std::uint64_t>(std::stoull(argv[1], nullptr, 0));
        const Id steps = argc > 2 ? std::stoll(argv[2]) : 128;
        const auto seconds = argc == 4 ? std::stoi(argv[3]) : 0;
        if (!seed || steps < 3 || steps > 1900 || seconds < 0)
            throw std::invalid_argument("nonzero seed, 3..1900 steps and nonnegative seconds required");
        do {
            ok = play(seed, steps, stats, replay);
            if (!ok || seconds == 0) break;
            seed = Random{seed}.next();
        } while (Clock::now() - begin < std::chrono::seconds(seconds));
    }
    stats.print();
    std::cout << "elapsed=" << std::chrono::duration<double>(Clock::now() - begin).count()
              << (ok ? " PASS" : " FAIL") << std::endl;
    return ok ? 0 : 1;
}
} // namespace day

int main(int argc, char** argv) {
    try {
        return day::execute(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 2;
    }
}

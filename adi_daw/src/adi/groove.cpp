// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/groove.hpp"
#include "adi/row_capture.hpp"
#include "adi/note_transforms.hpp"
#include "adi/store_rows.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>

namespace adi::groove {
namespace {
constexpr auto maxLength = Tick{1} << 52;
constexpr std::size_t budget = 1000000;
void validate(const Pattern& p) {
    if (p.name.empty() || p.name.size() > 4096 || p.length <= 0 || p.length > maxLength ||
        p.base <= 0 || p.base > 4 * textproj::kPPQ || p.notes.empty() || p.notes.size() > budget)
        throw std::runtime_error("invalid groove pattern");
    for (double v : {p.quantize, p.timing, p.random, std::abs(p.velocity)})
        if (!std::isfinite(v) || v < 0 || v > 100) throw std::runtime_error("invalid groove amount");
    Tick last = 0;
    for (const auto& n : p.notes) {
        if (n.start_ticks < last || n.start_ticks >= p.length || n.dur_ticks <= 0 || n.dur_ticks > maxLength ||
            n.key > 127 || n.vel_on == 0 || n.vel_on > 127 || n.vel_off > 127 || n.channel > 15 ||
            n.flags || n.probability > 10000 || n.reserved || !std::isfinite(n.tuning_cents))
            throw std::runtime_error("invalid groove note");
        last = n.start_ticks;
    }
}
Tick positiveMod(Tick time, Tick span) {
    const auto remainder = time % span;
    return remainder < 0 ? remainder + span : remainder;
}
}
void Pattern::apply(Tick clip, std::uint64_t voice, Tick& start, Tick& level, double amount) const {
    if (start < -maxLength || start > maxLength || notes.empty()) return;
    const Tick remainder = positiveMod(start, base);
    const Tick correction = remainder * 2 >= base ? base - remainder : -remainder;
    const Tick cell = positiveMod(start + correction, length);
    const auto right = std::lower_bound(notes.begin(), notes.end(), cell,
        [](const auto& n, Tick t) { return n.start_ticks < t; });
    const auto& a = right == notes.begin() ? notes.back() : right[-1];
    const auto& b = right == notes.end() ? notes.front() : *right;
    const auto before = positiveMod(cell - a.start_ticks, length);
    const auto after = positiveMod(b.start_ticks - cell, length);
    const double global = amount / 100.;
    double delta = static_cast<double>(correction) * quantize / 100.;
    // The nearest hit measured from this Base division supplies its offset.
    // Empty divisions still receive straight quantization and Random.
    if (2 * std::min(before, after) <= base) {
        const auto& hit = before < after ? a : b;
        delta += static_cast<double>(before < after ? -before : after) * timing / 100. * global;
        const double target = velocity < 0 ? 128. - hit.vel_on : hit.vel_on;
        level = std::clamp<Tick>(std::llround(std::lerp(static_cast<double>(level), target,
                                                       std::abs(velocity) / 100. * global)), 1, 127);
    }
    if (random > 0 && global > 0) {
        // One repeatable draw per voice so rebuilding, seeking and committing agree.
        // The seed is cut to 32 bits on purpose, so that every platform draws the same value.
        std::minstd_rand rng(static_cast<std::minstd_rand::result_type>(
            static_cast<std::uint32_t>((voice * 48271u) ^ static_cast<std::uint64_t>(clip))));
        rng.discard(2);
        delta += (static_cast<double>(rng()) / std::minstd_rand::max() - .5) *
                 static_cast<double>(base) * random / 100. * global;
    }
    start += std::llround(delta);
}
const std::map<Tick, Pattern>& swings() {
    static const auto generated = [] {
        std::map<Tick, Pattern> result;
        Tick key = -10;
        for (const int denominator : {8, 16}) {
            for (const int percent : {54, 58, 62, 66, 71}) {
                auto& p = result[key++];
                p.name = "1/" + std::to_string(denominator) + " Swing " + std::to_string(percent) + "%";
                p.base = 4 * textproj::kPPQ / denominator;
                p.length = 2 * p.base;
                // 50% is a straight pair, 75% delays the odd hit by half a step.
                const auto odd = notes::swungDivision(p.base, (percent - 50) * 400);
                p.notes = {{0,p.base/2,1,36,100,64,0,0,10000,0,0},
                           {odd,p.base/2,2,36,100,64,0,0,10000,0,0}};
            }
        }
        return result;
    }();
    return generated;
}
const Pattern* Pool::forClip(Tick clip) const {
    const auto found = assignments.find(clip);
    return found == assignments.end() ? nullptr : &patterns.at(found->second);
}
void Pool::projectMidi(rows::Model& model, bool includeArrangement) const {
    if (assignments.empty()) return;
    for (auto* batch : {&model.notes, &model.slotNotes}) {
        if (!includeArrangement && batch == &model.notes) continue;
        std::uint64_t index = 0;
        for (auto& n : *batch) {
            ++index;
            if (const auto* p = forClip(n.clipId)) {
                auto start = n.startTicks;
                p->apply(n.clipId, n.noteId ? n.noteId : index, start, n.velOn, amount);
                if (n.durTicks > 0 && start <= std::numeric_limits<Tick>::max() - n.durTicks) n.startTicks = start;
            }
        }
    }
}
Tick Pool::nextId() const {
    if (patterns.empty()) return 1;
    if (patterns.rbegin()->first == std::numeric_limits<Tick>::max()) throw std::runtime_error("groove id exhausted");
    return patterns.rbegin()->first + 1;
}
Pool read(const SQLite::Database& db) {
    Pool pool;
    if (!db.tableExists("groove_pool")) return pool;
    pool.available = true;
    SQLite::Statement settings(db, "SELECT amount FROM groove_global WHERE id=1");
    if (settings.executeStep()) pool.amount = settings.getColumn(0).getDouble();
    SQLite::Statement entries(db, "SELECT id,name,length_ticks,base_ticks,quantize,timing,random,velocity,data FROM groove_pool");
    while (entries.executeStep()) {
        auto& p = pool.patterns[entries.getColumn(0).getInt64()];
        p.name = entries.getColumn(1).getString();
        p.length = entries.getColumn(2).getInt64();
        p.base = entries.getColumn(3).getInt64();
        p.quantize = entries.getColumn(4).getDouble();
        p.timing = entries.getColumn(5).getDouble();
        p.random = entries.getColumn(6).getDouble();
        p.velocity = entries.getColumn(7).getDouble();
        const auto blob = entries.getColumn(8);
        const auto size = static_cast<std::size_t>(blob.getBytes());
        StreamReader<NoteRecord> stream({static_cast<const std::byte*>(blob.getBlob()), size}, FourCC::Notes);
        auto notes = stream.all(budget);
        if (!notes || stream.version() != 1 || stream.hasUnknownTail() ||
            (stream.header().flags & ~StreamFlags::SortedByTime) != 0 ||
            size != sizeof(StreamHeader) + notes->size() * sizeof(NoteRecord))
            throw std::runtime_error("unsupported groove stream");
        p.notes = std::move(*notes);
        validate(p);
    }
    SQLite::Statement links(db, "SELECT clip_id,groove_id FROM clip_grooves");
    while (links.executeStep()) {
        const auto id = links.getColumn(1).getInt64();
        if (!pool.patterns.contains(id)) throw std::runtime_error("missing groove");
        pool.assignments[links.getColumn(0).getInt64()] = id;
    }
    return pool;
}
Payload edit(Tick id, const Pattern& p) {
    validate(p);
    const auto stream = writeStream<NoteRecord>(FourCC::Notes, p.notes);
    const auto* first = reinterpret_cast<const std::uint8_t*>(stream.data());
    Payload row = {{"id",id},{"name",p.name},{"length_ticks",p.length},{"base_ticks",p.base},
                   {"quantize",p.quantize},{"timing",p.timing},{"random",p.random},{"velocity",p.velocity},
                   {"data",Payload::binary(std::vector<std::uint8_t>(first, first + stream.size()))}};
    return {{"id",id},{"pattern",std::move(row)}};
}
namespace {
enum class Target { Pattern, Assignment, Amount };
template<Target target>
bool inverse(OpContext& c, const Payload& request, Payload& out, std::string& error) {
    try {
        if constexpr (target == Target::Amount) {
            const auto old = detail::captureRow(c.db,"groove_global","id",1);
            out = old ? Payload{{"amount",old->at("amount")}} : Payload::object();
        } else {
            const auto id = detail::signedInteger(request.at("id"));
            if constexpr (target == Target::Assignment) {
                const auto old = detail::captureRow(c.db,"clip_grooves","clip_id",id);
                out = {{"id",id},{"groove",old ? detail::signedInteger(old->at("groove_id")) : 0}};
            } else {
                const auto old = detail::captureRow(c.db,"groove_pool","id",id);
                out = {{"id",id},{"pattern",old.value_or(Payload::object())}};
                if (old && request.at("pattern").empty()) {
                    SQLite::Statement clips(c.db,"SELECT clip_id FROM clip_grooves WHERE groove_id=? ORDER BY clip_id");
                    clips.bind(1,id);
                    while (clips.executeStep()) out["_clips"].push_back(clips.getColumn(0).getInt64());
                }
            }
        }
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
template<Target target>
bool write(OpContext& c, const Payload& request, std::string& error) {
    try {
        if constexpr (target == Target::Amount) {
            if (!request.contains("amount")) c.db.exec("DELETE FROM groove_global WHERE id=1");
            else {
                SQLite::Statement update(c.db,"INSERT INTO groove_global(id,amount) VALUES(1,?) "
                                              "ON CONFLICT(id) DO UPDATE SET amount=excluded.amount");
                update.bind(1,request.at("amount").get<double>());
                update.exec();
            }
        } else {
            const auto id = detail::signedInteger(request.at("id"));
            if constexpr (target == Target::Assignment) {
                const auto groove = detail::signedInteger(request.at("groove"));
                if (!groove) detail::eraseRowKey(c.db,"clip_grooves",{{"clip_id",id}});
                else {
                    SQLite::Statement update(c.db,"INSERT INTO clip_grooves(clip_id,groove_id) VALUES(?,?) "
                                                  "ON CONFLICT(clip_id) DO UPDATE SET groove_id=excluded.groove_id");
                    update.bind(1,id);
                    update.bind(2,groove);
                    update.exec();
                }
            } else {
                const auto& row = request.at("pattern");
                if (row.empty()) {
                    if (!detail::eraseRowKey(c.db,"groove_pool",{{"id",id}})) throw std::runtime_error("missing groove");
                } else {
                    if (detail::signedInteger(row.at("id")) != id || row.size() != 9 || !row.at("data").is_binary() ||
                        !row.at("name").is_string() || !row.at("length_ticks").is_number_integer() ||
                        !row.at("base_ticks").is_number_integer() || !row.at("quantize").is_number() ||
                        !row.at("timing").is_number() || !row.at("random").is_number() || !row.at("velocity").is_number())
                        throw std::runtime_error("invalid groove row");
                    const auto old = detail::captureRow(c.db,"groove_pool","id",id);
                    detail::restoreRow(c.db,"groove_pool",row,old ? "id" : "");
                    if (request.contains("_clips")) {
                        if (!c.replay || !c.replay->asInverse || old) throw std::runtime_error("invalid groove restoration");
                        for (const auto& clip : request.at("_clips"))
                            detail::restoreRow(c.db,"clip_grooves",{{"clip_id",detail::signedInteger(clip)},{"groove_id",id}});
                    }
                    (void)read(c.db); // validate the exact stored stream before committing
                }
            }
        }
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
}
const OpDescriptor& setPattern() {
    static constexpr std::array<Field,3> fields={{{"id",FieldType::Int},{"pattern",FieldType::Object},{"_clips",FieldType::Array,false}}};
    static const OpDescriptor op={"groove.set","Edit Groove Pool",Scope::Edit,EngineImpact::GraphRebuild,fields,
                                  false,false,write<Target::Pattern>,inverse<Target::Pattern>,""};
    return op;
}
const OpDescriptor& assign() {
    static constexpr std::array<Field,2> fields={{{"id",FieldType::Int},{"groove",FieldType::Int}}};
    static const OpDescriptor op={"clip.setGroove","Set Clip Groove",Scope::Edit,EngineImpact::GraphRebuild,fields,
                                  false,false,write<Target::Assignment>,inverse<Target::Assignment>,""};
    return op;
}
const OpDescriptor& setAmount() {
    static constexpr std::array<Field,1> fields={{{"amount",FieldType::Real,false}}};
    static const OpDescriptor op={"groove.setAmount","Global Groove Amount",Scope::Edit,EngineImpact::GraphRebuild,fields,
                                  false,false,write<Target::Amount>,inverse<Target::Amount>,""};
    return op;
}
} // namespace adi::groove

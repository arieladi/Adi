// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/groove.hpp"
#include "adi/row_capture.hpp"
#include "adi/note_transforms.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>

namespace adi::groove {
namespace {
constexpr auto maxLength = Tick{1} << 52;
constexpr std::size_t budget = 1000000;
}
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
namespace {
Tick positiveMod(Tick time, Tick span) {
    const auto remainder = time % span;
    return remainder < 0 ? remainder + span : remainder;
}
}
std::uint64_t newDraw() noexcept {
    static std::atomic<std::uint64_t> serial{
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())};
    return serial.fetch_add(1,std::memory_order_relaxed);
}
void Pattern::apply(Tick clip, std::uint64_t voice, Tick& start, Tick& level, double amount,
                    Tick* duration, std::uint64_t draw) const {
    prepareHit(clip, voice, start, draw).apply(start, level, amount, duration);
}
PreparedHit Pattern::prepareHit(Tick clip, std::uint64_t voice, Tick start, std::uint64_t draw) const {
    PreparedHit result;
    if (start < -maxLength || start > maxLength || notes.empty()) return result;
    const Tick remainder = positiveMod(start, base);
    const Tick correction = remainder * 2 >= base ? base - remainder : -remainder;
    const Tick cell = positiveMod(start + correction, length);
    const auto right = std::lower_bound(notes.begin(), notes.end(), cell,
        [](const auto& n, Tick t) { return n.start_ticks < t; });
    const auto& a = right == notes.begin() ? notes.back() : right[-1];
    const auto& b = right == notes.end() ? notes.front() : *right;
    const auto before = positiveMod(cell - a.start_ticks, length);
    const auto after = positiveMod(b.start_ticks - cell, length);
    result.correction = static_cast<double>(correction) * quantize / 100.;
    // The nearest hit measured from this Base division supplies its offset.
    // Empty divisions still receive straight quantization and Random.
    if (2 * std::min(before, after) <= base) {
        const auto& hit = before < after ? a : b;
        result.timing = static_cast<double>(before < after ? -before : after) * timing / 100.;
        result.target = velocity < 0 ? 128. - hit.vel_on : hit.vel_on;
        result.velocity = std::abs(velocity) / 100.;
    }
    if (random > 0) {
        // SC-240: a 240-tick sixteenth at 960 PPQ gave ±51.3 ticks at 100%.
        // Draw each edge separately. A voice keeps its timing across graph rebuilds.
        const auto id = static_cast<std::uint64_t>(clip);
        std::seed_seq seed{static_cast<std::uint32_t>(id),static_cast<std::uint32_t>(id>>32),
                           static_cast<std::uint32_t>(voice),static_cast<std::uint32_t>(voice>>32),
                           static_cast<std::uint32_t>(draw),static_cast<std::uint32_t>(draw>>32)};
        std::minstd_rand rng(seed);
        result.radius = static_cast<double>(base) * (51.3/240.) * random / 100.;
        const auto noise = [&]() { return 2. * static_cast<double>(rng()) / std::minstd_rand::max() - 1.; };
        result.onNoise = noise();
        result.offNoise = noise();
    }
    return result;
}
void PreparedHit::apply(Tick& start, Tick& level, double amount, Tick* duration) const noexcept {
    const double global = amount / 100.;
    const double delta = correction + timing * global;
    if (target > 0)
        level = std::clamp<Tick>(std::llround(std::lerp(static_cast<double>(level), target, velocity * global)), 1, 127);
    if (radius > 0 && global > 0) {
        const auto spread = radius * global;
        const Tick on = std::llround(delta + onNoise * spread);
        if (duration && *duration>0 && *duration<=maxLength) {
            // Keep the two edges at least one sample apart even at 8 kHz and 999 BPM.
            constexpr Tick minimumDuration = textproj::kPPQ / 480;
            const Tick off = std::llround(delta + offNoise * spread);
            *duration = std::max(minimumDuration, *duration + (off-on));
        }
        start += on;
        return;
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

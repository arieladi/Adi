// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/track_image.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_property_ops.hpp"
#include "adi/clip_volume.hpp"
#include "adi/session_schema.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/edit_rows.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/track_recording.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <cctype>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace adi::detail {
namespace {
std::string quoted(const std::string& name) {
    std::string result="\"";for(char c:name){result+=c;if(c=='"')result+=c;}return result+'"';
}
std::string lower(std::string name) {
    for(char& c:name)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name;
}
void bind(SQLite::Statement& statement,int index,const Payload& value) {
    if(value.is_null())statement.bind(index);
    else if(value.is_number_integer())statement.bind(index,signedInteger(value));
    else if(value.is_number_float())statement.bind(index,value.get<double>());
    else if(value.is_string())statement.bind(index,value.get<std::string>());
    else if(value.is_binary()) {
        const auto& bytes=value.get_binary();static const char empty=0;
        if(bytes.size()>static_cast<std::size_t>(std::numeric_limits<int>::max()))throw std::runtime_error("captured blob too large");
        statement.bind(index,bytes.empty()?static_cast<const void*>(&empty):bytes.data(),static_cast<int>(bytes.size()));
    }else throw std::runtime_error("invalid captured SQLite cell");
}
Payload record(SQLite::Statement& query, std::size_t inverseLimit = 0) {
    // The raw TEXT/BLOB byte count is a lower bound on the inverse size.
    // Reject an oversized cell before copying it into a Payload.
    if (inverseLimit != 0) {
        auto remaining = inverseLimit;
        for (int i = 0; i < query.getColumnCount(); ++i) {
            const auto column = query.getColumn(i);
            const auto type = column.getType();
            if (type != SQLITE_TEXT && type != SQLITE_BLOB) continue;
            const auto bytes = static_cast<std::size_t>(column.getBytes());
            if (bytes > remaining) throw std::length_error(std::string(kRackUndoLimitMessage));
            remaining -= bytes;
        }
    }
    return captureQueryRow(query);
}

struct Table {std::string name;std::vector<std::string> columns,keys;bool generated=false,triggers=false;};
struct ForeignKey {std::string child,parent,action;std::vector<std::string> from,to;};
struct Catalog {
    std::map<std::string,Table> tables;
    std::map<std::string,std::vector<ForeignKey>> references;
    explicit Catalog(SQLite::Database& db) {
        SQLite::Statement names(db,"SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name");
        while(names.executeStep()) {
            Table table;table.name=names.getColumn(0).getString();std::map<int,std::string> keys;
            SQLite::Statement columns(db,"SELECT name,pk,hidden FROM pragma_table_xinfo(?) ORDER BY cid");columns.bind(1,table.name);
            while(columns.executeStep()) {
                const auto name=columns.getColumn(0).getString();table.columns.push_back(name);
                const int order=columns.getColumn(1).getInt();if(order)keys.emplace(order,name);
                if(columns.getColumn(2).getInt()!=0)table.generated=true;
            }
            for(const auto& [order,name]:keys){(void)order;table.keys.push_back(name);}
            SQLite::Statement triggers(db, "SELECT name,sql FROM sqlite_master WHERE type='trigger' AND tbl_name=?");
            triggers.bind(1,table.name);
            while (triggers.executeStep()) {
                const auto name = triggers.getColumn(0).getString();
                const auto definition = triggers.getColumn(1).getString();
                const bool session = (table.name == "clips" || table.name == "clip_slots") &&
                    isKnownSessionTrigger(name, definition);
                const bool volume = table.name == clip_volume::kTable && clip_volume::isKnownTrigger(name, definition);
                const bool manualFade =
                    table.name == clip_fade_shapes::kTable && clip_fade_shapes::isKnownTrigger(name, definition);
                if (!session && !volume && !manualFade) {
                    table.triggers = true;
                    break;
                }
            }
            tables.emplace(lower(table.name),std::move(table));
        }
        for(const auto& [name,table]:tables) {
            std::map<int,ForeignKey> keys;
            SQLite::Statement foreign(db,"SELECT id,\"table\",\"from\",\"to\",on_delete FROM pragma_foreign_key_list(?) ORDER BY id,seq");foreign.bind(1,table.name);
            while(foreign.executeStep()) {
                auto& key=keys[foreign.getColumn(0).getInt()];key.child=name;key.parent=lower(foreign.getColumn(1).getString());key.action=foreign.getColumn(4).getString();
                key.from.push_back(foreign.getColumn(2).getString());key.to.push_back(foreign.getColumn(3).isNull()?"":foreign.getColumn(3).getString());
            }
            for(auto& [id,key]:keys) {
                (void)id;
                if(std::all_of(key.to.begin(),key.to.end(),[](const auto& column){return column.empty();}))key.to=get(key.parent).keys;
                if(key.from.size()!=key.to.size())throw std::runtime_error("invalid captured foreign-key arity");
                references[key.parent].push_back(std::move(key));
            }
        }
    }
    const Table& get(const std::string& name)const {
        const auto found=tables.find(lower(name));if(found==tables.end())throw std::runtime_error("missing captured table "+name);return found->second;
    }
};
void safeTable(const Table& table) {
    if(table.keys.empty() || table.generated || table.triggers)
        throw std::runtime_error("track delete cannot safely capture "+table.name+" (primary key, generated column or trigger)");
}
Payload keyOf(const Table& table,const Payload& row) {
    Payload key=Payload::object();for(const auto& column:table.keys) {
        const auto& value=row.at(column);if(value.is_null())throw std::runtime_error("nullable captured primary key");key[column]=value;
    }
    return key;
}
std::string predicate(const Payload& key) {
    std::string result;for(auto it=key.begin();it!=key.end();++it){if(!result.empty())result+=" AND ";result+=quoted(it.key())+" IS ?";}return result;
}
void bindKey(SQLite::Statement& query,const Payload& key,int index=0) {
    for(const auto& value:key)bind(query,++index,value);
}
Payload current(SQLite::Database& db,const Table& table,const Payload& key,std::size_t inverseLimit=0) {
    SQLite::Statement query(db,"SELECT * FROM "+quoted(table.name)+" WHERE "+predicate(key));bindKey(query,key);
    if(!query.executeStep())return nullptr;
    return record(query,inverseLimit);
}
using Identity=std::pair<std::string,std::string>;
struct Row {std::string table;Payload key,before,after;};
class Image {
public:
  Image(SQLite::Database &database, const Catalog &schema, bool source = false, std::size_t inverseLimit = 0)
      : db(database), catalog(schema), sourceRead(source), inverseLimit_(inverseLimit), remaining_(inverseLimit) {}
  bool ignored(const std::string &name) const {
      return sourceRead && (name == "frozen_renders" || name == "frozen_groups" || name == "device_panels" ||
                            name == "rack_auto_select" || name == "object_info" || name == "device_panel_params" ||
                            name == "device_panel_axes" || name == "controller_maps" ||
                            name == "clip_slots" || name == "clip_launch" || name == "auto_fade_settings");
  }
    std::map<Identity,Row> rows;
    void remove(const std::string& name,const Payload& before) {
        if (ignored(lower(name)))
            return;
        const auto &table = catalog.get(name);
        if (!sourceRead)
            safeTable(table);
        if (sourceRead && table.keys.empty())
            throw std::runtime_error("freeze source table requires a primary key: " + table.name);
        auto key = keyOf(table, before);
        const Identity identity{lower(name), key.dump()};
        if (sourceRead && rows.size() >= 100000 && !rows.contains(identity))
            throw std::runtime_error("freeze source row count exceeds limit");
        const auto found=rows.find(identity);
        if(found==rows.end()){
            account(before);
            rows.emplace(identity,Row{lower(name),std::move(key),before,nullptr});
            pending.push_back(identity);
        }
        else if(!found->second.after.is_null()){found->second.after=nullptr;pending.push_back(identity);}
    }
    void nullReferences(const ForeignKey& foreign,const Payload& before) {
        const auto& table=catalog.get(foreign.child);safeTable(table);auto key=keyOf(table,before);const Identity identity{foreign.child,key.dump()};
        auto found = rows.find(identity);
        if (found == rows.end()) {
            account(before);
            found = rows.emplace(identity, Row{foreign.child,key,before,before}).first;
        }
        if(found->second.after.is_null())return;
        for(const auto& column:foreign.from)found->second.after[column]=nullptr;
        if(keyOf(table,found->second.after)!=key)throw std::runtime_error("track delete changes a surviving primary key");
    }
    void matching(const std::string& name,const std::string& where,const Payload& values) {
        if(!catalog.tables.contains(name))return;
        SQLite::Statement query(db,"SELECT * FROM "+quoted(catalog.get(name).name)+" WHERE "+where);int index=0;
        for(const auto& value:values)bind(query,++index,value);
        while(query.executeStep())remove(name,record(query,inverseLimit_));
    }
    // Without slots, clips in Session slots and all they own stay out: a slot's scene belongs to its song.
    void collect(const std::string& table, std::int64_t root, std::optional<std::int64_t> onlyClip = std::nullopt,
                 bool withoutSlots = false) {
        const auto row=current(db,catalog.get(table),Payload{{"id",root}},inverseLimit_);
        if(row.is_null())throw std::runtime_error("no matching root row in "+table);
        const auto first = pending.size();
        remove(table,row);
        for(std::size_t next=first;next<pending.size();++next) {
            // Copy: discovering a later deletion may change an earlier row.
            const auto removed=rows.at(pending[next]);
            const auto references=catalog.references.find(removed.table);
            if(references!=catalog.references.end())for(const auto& foreign:references->second) {
                    if (ignored(foreign.child))
                        continue;
                    if (onlyClip && (foreign.child == "tracks" || foreign.child == "lanes" ||
                                     (foreign.child == "clips" && *onlyClip == 0)))
                        continue;
                    if ((onlyClip || withoutSlots) && (foreign.child == "clip_slots" || foreign.child == "clip_launch"))
                        continue;
                    if (!sourceRead && foreign.action != "CASCADE" && foreign.action != "SET NULL" &&
                        foreign.action != "SET DEFAULT")
                        continue;
                    std::string where;
                    Payload values = Payload::array();
                    bool null = false;
                    for (std::size_t field = 0; field < foreign.from.size(); ++field) {
                        const auto &value = removed.before.at(foreign.to[field]);
                        if (value.is_null()) {
                            null = true;
                            break;
                        }
                        if (!where.empty())
                            where += " AND ";
                        where += quoted(foreign.from[field]) + "=?";
                        values.push_back(value);
                }
                if(null)continue;
                if ((sourceRead || withoutSlots) && foreign.child == "clips")
                    where += engine::excludeSlotClips(db, "clips.id");
                if (withoutSlots && foreign.child == "automation_data")
                    where += engine::excludeSlotClips(db, "automation_data.clip_id");
                if (onlyClip && (foreign.child == "clips" || foreign.child == "automation_data")) {
                    where += foreign.child == "clips" ? " AND id=?" : " AND clip_id=?";
                    values.push_back(*onlyClip);
                }
                SQLite::Statement children(db,"SELECT * FROM "+quoted(catalog.get(foreign.child).name)+" WHERE "+where);int index=0;
                for(const auto& value:values)bind(children,++index,value);
                while(children.executeStep()) {
                    if (sourceRead || foreign.action == "CASCADE")
                        remove(foreign.child, record(children,inverseLimit_));
                    else if(foreign.action=="SET NULL")nullReferences(foreign,record(children,inverseLimit_));
                    else throw std::runtime_error("track delete cannot safely capture SET DEFAULT");
                }
            }
            std::string kind;std::string idColumn;
            if(removed.table=="tracks"){kind="track";idColumn="id";}
            else if(removed.table=="clips"){kind="clip";idColumn="id";}
            else if(removed.table=="devices"){kind="device";idColumn="id";}
            else if(removed.table=="routing"){kind="routing";idColumn="id";}
            if (removed.table == "automation_lanes" && removed.before.at("owner_kind") == "device" &&
                removed.before.at("param_ref") == "1")
                matching("extensions", "scope_kind='automation_lane' AND scope_id=? AND ns='org.adidaw.builtin.auto-filter' "
                         "AND key='type_11'", Payload::array({removed.before.at("id")}));
            if(kind.empty())continue;
            const auto& id=removed.before.at(idColumn);
            if(kind=="track" || kind=="device")matching("routing","(src_kind=? AND src_id=?) OR (dst_kind=? AND dst_id=?)",Payload::array({kind,id,kind,id}));
            if (kind == "track" && !sourceRead) {
                matching("track_inputs", "source_track_id=?", Payload::array({id}));
                matching("midi_track_outputs", "destination_track_id=?", Payload::array({id}));
            }
            // A library clip brings only the track lanes used by its own envelopes.
            if(onlyClip && kind=="track")
                matching("automation_lanes","owner_kind=? AND owner_id=? AND id IN "
                         "(SELECT lane_id FROM automation_data WHERE clip_id=?)",Payload::array({kind,id,*onlyClip}));
            else
                matching("automation_lanes","owner_kind=? AND owner_id=?"+(withoutSlots?lanesInUse():std::string{}),
                         Payload::array({kind,id}));
            if(kind=="clip" && !sourceRead)
                matching("extensions","scope_kind='clip' AND scope_id=? AND ns=? AND key=? AND criticality='advisory' "
                    "AND mime='application/json' AND min_reader=0",Payload::array({
                    id,clip_properties::scaleMemoryNamespace,clip_properties::scaleMemoryKey}));
            matching("controller_maps","target_kind=? AND target_id=?",Payload::array({kind,id}));
        }
    }
    Payload encode(std::int64_t root)const {
        Payload result={{"version",1},{"root",root},{"rows",Payload::array()}};
        for(const auto& [identity,row]:rows){(void)identity;result["rows"].push_back({{"table",row.table},{"key",row.key},{"before",row.before},{"after",row.after}});}
        return result;
    }
private:
  // Leaves out a lane that holds only envelopes of clips in slots.
  std::string lanesInUse() const {
      const std::string held = "EXISTS (SELECT 1 FROM automation_data AS held WHERE held.lane_id=automation_lanes.id";
      return " AND (NOT " + held + ") OR " + held + engine::excludeSlotClips(db, "held.clip_id") + "))";
  }
  void account(const Payload& row) {
      if (inverseLimit_ == 0) return;
      // Every distinct before row remains in the complete encoded inverse.
      const auto bytes = Payload::to_cbor(row).size();
      if (bytes > remaining_) throw std::length_error(std::string(kRackUndoLimitMessage));
      remaining_ -= bytes;
  }
  SQLite::Database &db;
  const Catalog &catalog;
  bool sourceRead = false;
  std::size_t inverseLimit_, remaining_;
  std::vector<Identity> pending;
};
void fullRow(const Table& table,const Payload& row) {
    if(!row.is_object() || row.size()!=table.columns.size())throw std::runtime_error("captured columns differ from table "+table.name);
    for(const auto& column:table.columns)if(!row.contains(column))throw std::runtime_error("missing captured column "+column);
}
Image decode(SQLite::Database& db,const Catalog& catalog,const std::string& rootTable,
             std::int64_t root,const Payload& packet) {
    if(!packet.is_object() || packet.size()!=3 || packet.at("version")!=1 || signedInteger(packet.at("root"))!=root || !packet.at("rows").is_array())
        throw std::runtime_error("invalid track contents packet");
    Image image(db,catalog);
    for(const auto& entry:packet.at("rows")) {
        if(!entry.is_object() || entry.size()!=4)throw std::runtime_error("invalid track contents row");
        const auto name=entry.at("table").get<std::string>();const auto& table=catalog.get(name);safeTable(table);
        const auto& key=entry.at("key");const auto& before=entry.at("before");const auto& after=entry.at("after");fullRow(table,before);
        if(key!=keyOf(table,before))throw std::runtime_error("captured row key differs");
        if(!after.is_null()){fullRow(table,after);if(keyOf(table,after)!=key)throw std::runtime_error("captured row changes key");}
        if(name!=lower(table.name) || !image.rows.emplace(Identity{name,key.dump()},Row{name,key,before,after}).second)throw std::runtime_error("duplicate captured row");
        if(current(db,table,key)!=after)throw std::runtime_error("track restore target changed: "+name);
    }
    const auto captured=image.rows.find({rootTable,Payload{{"id",root}}.dump()});
    if(captured==image.rows.end() || !captured->second.after.is_null())throw std::runtime_error("track contents lack their root");
    return image;
}
class Atomic {
public:
    explicit Atomic(SQLite::Database& database):db(database),deferred(db.execAndGet("PRAGMA defer_foreign_keys").getInt()!=0) {
        if(sqlite3_get_autocommit(db.getHandle())!=0 || db.execAndGet("PRAGMA foreign_keys").getInt()==0)throw std::runtime_error("track image needs a foreign-key journal transaction");
        db.exec("SAVEPOINT adi_track_image_change");db.exec("PRAGMA defer_foreign_keys=ON");
    }
    ~Atomic(){if(active){try{db.exec("ROLLBACK TO adi_track_image_change");db.exec("RELEASE adi_track_image_change");restoreFlag();}catch(const std::exception&){}}}
    void finish() {
        SQLite::Statement violations(db,"PRAGMA foreign_key_check");if(violations.executeStep())throw std::runtime_error("track image leaves a foreign-key violation");
        db.exec("RELEASE adi_track_image_change");active=false;restoreFlag();
    }
private:
    SQLite::Database& db;bool deferred=false,active=true;
    void restoreFlag(){if(!deferred)db.exec("PRAGMA defer_foreign_keys=OFF");}
};
void update(SQLite::Database& db,const Table& table,const Row& row) {
    std::string assignments;for(auto it=row.before.begin();it!=row.before.end();++it){if(!assignments.empty())assignments+=',';assignments+=quoted(it.key())+"=?";}
    SQLite::Statement statement(db,"UPDATE "+quoted(table.name)+" SET "+assignments+" WHERE "+predicate(row.key));int index=0;
    for(const auto& value:row.before)bind(statement,++index,value);
    bindKey(statement,row.key,index);
    if(statement.exec()!=1)throw std::runtime_error("captured update target missing");
}
void removeImage(SQLite::Database& db, const Catalog& catalog, const Image& image) {
    Atomic atomic(db);
    for (const auto& [identity, row] : image.rows) {
        (void)identity;
        if (!row.after.is_null()) continue;
        SQLite::Statement statement(db, "DELETE FROM " + quoted(catalog.get(row.table).name) +
                                         " WHERE " + predicate(row.key));
        bindKey(statement, row.key);
        statement.exec();
    }
    for (const auto& [identity, row] : image.rows) {
        (void)identity;
        if (current(db, catalog.get(row.table), row.key) != row.after)
            throw std::runtime_error("row deletion differs from captured image");
    }
    atomic.finish();
}
void restoreImage(SQLite::Database& db, const std::string& rootTable, std::int64_t root,
                  const Payload& packet, const Payload* expectedRoot = nullptr) {
    const Catalog catalog(db);
    const auto image = decode(db, catalog, rootTable, root, packet);
    if (expectedRoot) {
        const auto& captured = image.rows.at({rootTable, Payload{{"id", root}}.dump()});
        if (captured.before != *expectedRoot)
            throw std::runtime_error("captured routing contents belong to another connection");
    }
    Atomic atomic(db);
    for (const auto& [identity, row] : image.rows) {
        (void)identity;
        if (row.after.is_null()) restoreRow(db, catalog.get(row.table).name, row.before);
    }
    for (const auto& [identity, row] : image.rows) {
        (void)identity;
        if (!row.after.is_null()) update(db, catalog.get(row.table), row);
    }
    Image restored(db, catalog);
    restored.collect(rootTable, root);
    if (restored.encode(root) != packet)
        throw std::runtime_error("captured contents contain unrelated or incomplete effects");
    atomic.finish();
}
} // namespace
Payload captureTrack(SQLite::Database& db,std::int64_t root) {
    const Catalog catalog(db);Image image(db,catalog);image.collect("tracks",root);return image.encode(root);
}
Payload captureTrackForAudioConversion(SQLite::Database& db,std::int64_t root) {
    const Catalog catalog(db);
    Image image(db,catalog);
    image.collect("tracks",root);
    std::set<std::int64_t> slottedClips;
    for(const auto& [identity,row]:image.rows) {
        (void)identity;
        if(row.table=="clip_slots" && row.after.is_null() && !row.before.at("clip_id").is_null())
            slottedClips.insert(signedInteger(row.before.at("clip_id")));
    }
    // Collect native delete effects once for the unwanted clips. A lane
    // with audio or an unrelated empty lane must survive the conversion.
    Image dropped(db,catalog);
    std::set<std::int64_t> midiLanes, keptLanes;
    for(const auto& [identity,row]:image.rows) {
        (void)identity;
        if(row.table!="clips" || !row.after.is_null() || signedInteger(row.before.at("track_id"))!=root)continue;
        const auto id=signedInteger(row.before.at("id"));
        const bool midi=row.before.at("kind")=="midi";
        const auto& lane=row.before.at("lane_id");
        if(!lane.is_null())(midi?midiLanes:keptLanes).insert(signedInteger(lane));
        if(midi && (!lane.is_null() || slottedClips.contains(id)))dropped.collect("clips",id);
    }
    for(const auto& [identity,row]:image.rows) {
        (void)identity;
        if(row.table!="lanes" || row.before.at("kind")!="take")continue;
        const auto id=signedInteger(row.before.at("id"));
        if(midiLanes.contains(id) && !keptLanes.contains(id))dropped.collect("lanes",id);
    }
    // Keep surviving SET NULL rows, including the slot and its Stop button.
    // The original delete inverse still holds the complete image for Undo.
    for(const auto& [id,row]:dropped.rows) {
        const auto found=image.rows.find(id);
        if(found==image.rows.end())continue;
        if(row.after.is_null()) {
            image.rows.erase(found);
        } else {
            for(auto it=row.after.begin();it!=row.after.end();++it)
                if(it.value().is_null() && !row.before.at(it.key()).is_null())
                    found->second.before[it.key()]=nullptr;
            if(found->second.before==found->second.after)image.rows.erase(found);
        }
    }
    return image.encode(root);
}
namespace {
Identity identityOf(const std::string &table, const Payload &id) {
    return {table, Payload{{"id", id}}.dump()};
}
std::string endpointTable(const Payload &kind) {
    if (kind == "track") return "tracks";
    if (kind == "device") return "devices";
    if (kind == "clip") return "clips";
    if (kind == "routing") return "routing";
    return {};
}
using CopyRows = std::map<Identity, Row>;
using CopyKeys = std::map<Identity, std::int64_t>;
using ForeignByChild = std::map<std::string, std::vector<const ForeignKey *>>;
// R12 will settle whether a copied track starts armed.
constexpr bool kCopyArmState = false;

bool pitchExtractionRow(const Payload &entry) {
    return entry.at("table") == "clip_pitch_extractions";
}

Payload pooledKeys(SQLite::Database &db, const Catalog &catalog, const Payload &capture) {
    Payload keys = Payload::object();
    for (const auto &[table, columns] : {std::pair{"media_files", "hash_blake3"},
                                        std::pair{"plugin_refs", "format,uid,shell_id"}}) {
        const auto references = catalog.references.find(table);
        if (references == catalog.references.end())
            continue;
        std::set<std::int64_t> ids;
        for (const auto &entry : capture.at("rows")) {
            if (!entry.at("after").is_null())
                continue;
            for (const auto &foreign : references->second) {
                if (entry.at("table") != foreign.child || foreign.to.size() != 1 || foreign.to.front() != "id")
                    continue;
                const auto &value = entry.at("before").at(foreign.from.front());
                if (!value.is_null())
                    ids.insert(signedInteger(value));
            }
        }
        for (const auto id : ids) {
            SQLite::Statement read(db, std::string("SELECT ") + columns + " FROM " + table + " WHERE id=?");
            read.bind(1, id);
            if (!read.executeStep())
                throw std::runtime_error("The track's original media or plug-in is missing from the project.");
            keys[table][std::to_string(id)] = record(read);
        }
    }
    return keys;
}
// Form the referenced row's original identity using the foreign key's column
// names. Pooled rows and connections to an existing external track keep their
// original identity because they have no row in the clipboard image.
std::optional<Identity> referencedRow(const ForeignKey &foreign, const Payload &source) {
    Payload key = Payload::object();
    for (std::size_t i = 0; i < foreign.from.size(); ++i) {
        const auto &value = source.at(foreign.from[i]);
        if (value.is_null())
            return std::nullopt;
        key[foreign.to[i]] = value;
    }
    return Identity{foreign.parent, key.dump()};
}
// The tracks and devices of the other images of one Browser import, and the
// new ids they get. An Audio From or MIDI To between two of them follows both.
struct CopyPeers {
    std::set<Identity> rows;
    CopyKeys keys;
};
class TrackCopyImage {
  public:
    TrackCopyImage(SQLite::Database &db, const Catalog &catalog, const Payload &capture, std::int64_t retainedDeviceId,
                   bool foreignProject = false, RowIds *sharedIds = nullptr, std::int64_t destinationParent = 0,
                   const CopyPeers *peers = nullptr)
        : originalRoot_(signedInteger(capture.at("root"))), foreignProject_(foreignProject), peers_(peers) {
        for (const auto &entry : capture.at("rows")) {
            if (!entry.at("after").is_null())
                continue; // The deletion image can contain changes to surviving tracks.
            if (pitchExtractionRow(entry))
                continue;
            const auto name = entry.at("table").get<std::string>();
            if ((name == "midi_track_outputs" || name == "device_mpe_zones") && !catalog.tables.contains(name))
                continue;
            // Imported tracks can carry staged children absent from an older song.
            // A local duplicate still requires the original schema.
            if (foreignProject_ && !catalog.tables.contains(lower(name)))
                continue;
            const auto &source = entry.at("before");
            const auto &table = catalog.get(name);
            fullRow(table, source);
            auto key = keyOf(table, source);
            const Identity identity{name, key.dump()};
            rows_.emplace(identity, Row{name, std::move(key), source, nullptr});
        }
        const auto root = rows_.find(identityOf("tracks", originalRoot_));
        if (root == rows_.end())
            throw std::runtime_error("The clipboard has no track.");
        for (const auto &entry : catalog.references)
            for (const auto &link : entry.second)
                links_[link.child].push_back(&link);

        std::set<Identity> omitted;
        const auto owned = [&](const std::string &table, const Payload &id) {
            return !table.empty() && rows_.contains(identityOf(table, id));
        };
        // A copied source has no live row yet. Only its new parent and that
        // parent's ancestors can own a return outside the copied subtree.
        const auto permitsSend = [&](std::int64_t destination) {
            SQLite::Statement blocked(db,
                "WITH RECURSIVE parents(id) AS (SELECT ? UNION SELECT t.parent_id FROM tracks t "
                "JOIN parents p ON t.id=p.id WHERE t.parent_id IS NOT NULL) "
                "SELECT 1 FROM tracks r JOIN tracks g ON g.id=r.parent_id "
                "WHERE r.id=? AND r.kind='return' AND g.kind='group' AND g.id NOT IN (SELECT id FROM parents)");
            blocked.bind(1, destinationParent);
            blocked.bind(2, destination);
            return !blocked.executeStep();
        };
        const auto endpointExists = [&](const std::string &table, const Payload &id) {
            return table.empty() || owned(table, id) ||
                   (!foreignProject_ && !current(db, catalog.get(table), Payload{{"id", id}}).is_null());
        };
        const auto reachable = [&](const std::string &table, const Payload &id) {
            return endpointExists(table, id) || (peers_ && peers_->rows.contains(identityOf(table, id)));
        };
        for (const auto &[identity, row] : rows_) {
            const auto &values = row.before;
            if (row.table == "tracks" && values.at("kind") == "master")
                throw std::runtime_error("The Main track cannot be copied.");
            if (row.table == "routing") {
                const auto source = endpointTable(values.at("src_kind")), destination = endpointTable(values.at("dst_kind"));
                const bool ownSource = owned(source, values.at("src_id"));
                const bool ownDestination = owned(destination, values.at("dst_id"));
                const bool sidechain = values.at("kind") == "sidechain";
                const bool copyRoute = sidechain ? ownDestination : ownSource;
                if (!copyRoute ||
                    !endpointExists(source, values.at("src_id")) || !endpointExists(destination, values.at("dst_id")) ||
                    (!ownDestination && values.at("kind") == "send" && source == "tracks" && destination == "tracks" &&
                     !permitsSend(signedInteger(values.at("dst_id")))))
                    omitted.insert(identity);
            } else if (row.table == "midi_track_outputs") {
                if (!owned("tracks", values.at("track_id")) ||
                    !reachable("tracks", values.at("destination_track_id")))
                    omitted.insert(identity);
            } else if (row.table == "track_inputs") {
                // The input belongs to its receiver. The deletion image also contains tracks listening to us.
                const auto device = values.find("source_device_id");
                if (!owned("tracks", values.at("track_id")) || !reachable("tracks", values.at("source_track_id")) ||
                    (device != values.end() && !device->is_null() && !reachable("devices", *device)))
                    omitted.insert(identity);
            } else if (row.table == "frozen_renders" || row.table == "frozen_groups") {
                // Cache fingerprints describe the original track identities.
                omitted.insert(identity);
            } else if (row.table == "automation_data" && (!owned("automation_lanes", values.at("lane_id")) ||
                       (!values.at("clip_id").is_null() && !owned("clips", values.at("clip_id"))))) {
                omitted.insert(identity);
            } else if (row.table == "macro_mappings" &&
                       (!owned("macros", values.at("macro_id")) || !owned("devices", values.at("target_device_id")))) {
                omitted.insert(identity);
            } else if (row.table == "clip_slots" &&
                       (!owned("tracks", values.at("track_id")) || !endpointExists("scenes", values.at("scene_id")))) {
                omitted.insert(identity);
                if (!values.at("clip_id").is_null())
                    omitted.insert(identityOf("clips", values.at("clip_id")));
            } else if (row.table == "clip_grooves" &&
                       (!owned("clips", values.at("clip_id")) || !endpointExists("groove_pool", values.at("groove_id")))) {
                omitted.insert(identity);
            } else if (row.table == "rack_chain_sends" &&
                       (!owned("device_chains", values.at("chain_id")) ||
                        (!values.at("return_chain_id").is_null() && !owned("device_chains", values.at("return_chain_id"))) ||
                        (!values.at("return_track_id").is_null() &&
                         (!endpointExists("tracks", values.at("return_track_id")) ||
                          (!owned("tracks", values.at("return_track_id")) &&
                           !permitsSend(signedInteger(values.at("return_track_id")))))))) {
                omitted.insert(identity);
            }
        }

        // Drop rows owned by an excluded route or dependency, including the
        // track-format's polymorphic automation and controller links.
        std::size_t previous;
        do {
            previous = omitted.size();
            for (const auto &[identity, row] : rows_) {
                if (omitted.contains(identity))
                    continue;
                if (const auto target = polymorphicOwner(row); target && omitted.contains(*target))
                    omitted.insert(identity);
                if (const auto found = links_.find(row.table); found != links_.end())
                    for (const auto *foreign : found->second)
                        if (foreign->action == "CASCADE")
                            if (const auto target = referencedRow(*foreign, row.before); target && omitted.contains(*target))
                                omitted.insert(identity);
            }
        } while (previous != omitted.size());
        for (const auto &identity : omitted)
            rows_.erase(identity);

        RowIds localIds(db);
        auto &allocator = sharedIds ? *sharedIds : localIds;
        if (retainedDeviceId > 0)
            allocator.reserve("devices", retainedDeviceId);
        for (const auto &[identity, row] : rows_)
            if (row.key.size() == 1 && row.key.contains("id"))
                allocator.reserve(identity.first, signedInteger(row.key.at("id")));
        for (const auto &[identity, row] : rows_)
            if (row.key.size() == 1 && row.key.contains("id"))
                keys_.emplace(identity, allocator.next(identity.first));
    }

    Payload clone(SQLite::Database &db, const Catalog &catalog, std::int64_t parent, std::int64_t index,
                  RackAutoSelect::Switches *switches = nullptr) const {
        const auto rootKey = identityOf("tracks", originalRoot_);
        const auto id = keys_.at(rootKey);
        Image image(db, catalog);
        for (const auto &[identity, row] : rows_) {
            auto values = row.before;
            for (auto at = values.begin(); at != values.end(); ++at)
                at.value() = remapCell(identity, row, at.key(), 0);
            if (row.table == "tracks") {
                values["frozen"] = 0;
                values["freeze_media_id"] = nullptr;
                if (!kCopyArmState)
                    values["record_armed"] = 0;
                if (values.contains("role"))
                    values["role"] = nullptr; // A project has only one Reference track.
                if (identity == rootKey) {
                    values["parent_id"] = parent == 0 ? Payload(nullptr) : Payload(parent);
                    values["index_in_parent"] = index;
                }
            }

            if (row.table == "clip_launch") {
                const std::pair<const char *, const char *> jumps[] = {
                    {"follow_a", "follow_a_scene_id"},
                    {"follow_b", "follow_b_scene_id"}
                };
                for (const auto &[action, scene] : jumps) {
                    if (!values.at(scene).is_null() &&
                        (foreignProject_ || current(db, catalog.get("scenes"), Payload{{"id", values.at(scene)}}).is_null())) {
                        values[action] = 0;
                        values[scene] = nullptr;
                    }
                }
            }
            if (row.table == "clips" && !row.before.at("alias_of").is_null() &&
                !keys_.contains(identityOf("clips", row.before.at("alias_of"))) &&
                (foreignProject_ || current(db, catalog.get("clips"), Payload{{"id", values.at("alias_of")}}).is_null()))
                values["alias_of"] = nullptr;
            if (row.table == "mixer_strip" && !row.before.at("vca_group_id").is_null() &&
                !keys_.contains(identityOf("tracks", row.before.at("vca_group_id"))) &&
                (foreignProject_ || current(db, catalog.get("tracks"), Payload{{"id", values.at("vca_group_id")}}).is_null()))
                values["vca_group_id"] = nullptr;
            if (row.table == "devices" && !row.before.at("remote_host_id").is_null() &&
                (foreignProject_ || current(db, catalog.get("remote_hosts"), Payload{{"id", values.at("remote_host_id")}}).is_null()))
                values["remote_host_id"] = nullptr;
            auto key = keyOf(catalog.get(row.table), values);
            const Identity newIdentity{row.table, key.dump()};
            if (!image.rows.emplace(newIdentity,
                                    Row{row.table, std::move(key), std::move(values), nullptr}).second)
                throw std::runtime_error("The duplicate would reuse a row identity.");
        }
        if (switches) {
            RackAutoSelect::Switches copied;
            for (const auto &[source, on] : *switches) {
                const auto device = copiedId("devices", source);
                if (!device) continue;
                copied.emplace(*device, on);
                // Only staged songs carry a row in the track.create image. Replace
                // even an existing row, which may predate the user's last click.
                if (catalog.tables.contains("rack_auto_select")) {
                    const Payload key{{"device_id", *device}};
                    image.rows.insert_or_assign(Identity{"rack_auto_select", key.dump()},
                        Row{"rack_auto_select", key, {{"device_id", *device}, {"enabled", on ? 1 : 0}}, nullptr});
                }
            }
            *switches = std::move(copied);
        }
        return image.encode(id);
    }

    const CopyKeys &keys() const { return keys_; }

    std::optional<std::int64_t> copiedId(const char *table, std::int64_t before) const {
        const auto found = keys_.find(identityOf(table, before));
        return found != keys_.end() ? std::optional(found->second) : std::nullopt;
    }

    static std::optional<Identity> polymorphicOwner(const Row &row) {
        if (row.table == "automation_lanes")
            return identityOf(endpointTable(row.before.at("owner_kind")), row.before.at("owner_id"));
        if (row.table == "controller_maps")
            return identityOf(endpointTable(row.before.at("target_kind")), row.before.at("target_id"));
        if (row.table == "extensions" && filter_scale::isMarker(row.before))
            return identityOf("automation_lanes", row.before.at("scope_id"));
        if (row.table == "extensions" && clip_properties::isScaleMemoryRow(row.before))
            return identityOf("clips", row.before.at("scope_id"));
        return std::nullopt;
    }
  private:
    Payload remapCell(const Identity &identity, const Row &row, const std::string &column, std::size_t depth) const {
        if (depth > rows_.size())
            throw std::runtime_error("The track copy contains a circular foreign key.");
        if (column == "id")
            if (const auto id = keys_.find(identity); id != keys_.end())
                return id->second;
        if (const auto links = links_.find(row.table); links != links_.end())
            for (const auto *foreign : links->second)
                for (std::size_t i = 0; i < foreign->from.size(); ++i)
                    if (foreign->from[i] == column)
                        if (const auto target = referencedRow(*foreign, row.before)) {
                            if (const auto found = rows_.find(*target); found != rows_.end())
                                return remapCell(*target, found->second, foreign->to[i], depth + 1);
                            if (peers_ && peers_->rows.contains(*target)) {
                                const auto key = peers_->keys.find(*target);
                                if (key == peers_->keys.end() || foreign->to[i] != "id")
                                    throw std::runtime_error("An imported route lost the track it names.");
                                return key->second;
                            }
                        }
        std::optional<Identity> polymorphic;
        if (row.table == "routing" && (column == "src_id" || column == "dst_id"))
            polymorphic = identityOf(endpointTable(row.before.at(column == "src_id" ? "src_kind" : "dst_kind")),
                                     row.before.at(column));
        else if ((row.table == "automation_lanes" && column == "owner_id") ||
                 (row.table == "controller_maps" && column == "target_id") ||
                 (row.table == "extensions" && column == "scope_id"))
            polymorphic = polymorphicOwner(row);
        if (polymorphic)
            if (const auto id = keys_.find(*polymorphic); id != keys_.end())
                return id->second;
        return row.before.at(column);
    }
    CopyRows rows_;
    CopyKeys keys_;
    ForeignByChild links_;
    std::int64_t originalRoot_;
    bool foreignProject_;
    const CopyPeers *peers_;
};
Payload captureCopyRows(SQLite::Database &db, std::int64_t track, std::optional<std::int64_t> clip, bool withoutSlots) {
    const Catalog catalog(db);
    Image image(db, catalog);
    image.collect("tracks", track, clip, withoutSlots);
    auto capture = image.encode(track);
    auto &rows = capture.at("rows");
    rows.erase(std::remove_if(rows.begin(), rows.end(), pitchExtractionRow), rows.end());
    capture["assets"] = pooledKeys(db, catalog, capture);
    return capture;
}
} // namespace
Payload captureLibraryRows(SQLite::Database &db, std::int64_t track, std::optional<std::int64_t> clip) {
    return captureCopyRows(db, track, clip, !clip);
}
ClipDropTrack cloneLibraryRows(SQLite::Database &db, const Payload &capture, std::optional<std::int64_t> clip,
                               std::int64_t index, std::int64_t retainedDeviceId, RowIds &ids) {
    const Catalog catalog(db);
    const TrackCopyImage prepared(db, catalog, capture, retainedDeviceId, true, &ids);
    ClipDropTrack result;
    result.contents = prepared.clone(db, catalog, 0, index);
    result.id = signedInteger(result.contents.at("root"));
    if (clip) {
        const auto copied = prepared.copiedId("clips", *clip);
        if (!copied)
            throw std::runtime_error("The clip is no longer on its source track.");
        result.clip = *copied;
    }
    return result;
}
std::vector<ClipDropTrack> cloneLibraryTracks(SQLite::Database &db, std::span<const Payload> captures,
                                              std::span<const std::int64_t> indices, std::int64_t retainedDeviceId,
                                              RowIds &ids) {
    if (captures.size() != indices.size())
        throw std::invalid_argument("Each imported track needs its own position.");
    const Catalog catalog(db);
    CopyPeers peers;
    for (const auto &capture : captures)
        for (const auto &entry : capture.at("rows")) {
            const auto &table = entry.at("table");
            if (entry.at("after").is_null() && (table == "tracks" || table == "devices"))
                peers.rows.insert(identityOf(table.get<std::string>(), entry.at("before").at("id")));
        }
    std::vector<std::unique_ptr<TrackCopyImage>> images;
    for (const auto &capture : captures) {
        images.push_back(std::make_unique<TrackCopyImage>(db, catalog, capture, retainedDeviceId, true, &ids, 0, &peers));
        for (const auto &[identity, key] : images.back()->keys())
            if (identity.first == "tracks" || identity.first == "devices")
                peers.keys.emplace(identity, key);
    }
    std::vector<ClipDropTrack> copies(captures.size());
    std::map<std::int64_t, std::size_t> copyOfTrack;
    for (std::size_t i = 0; i < images.size(); ++i) {
        copies[i].contents = images[i]->clone(db, catalog, 0, indices[i]);
        copies[i].id = signedInteger(copies[i].contents.at("root"));
        for (const auto &entry : copies[i].contents.at("rows"))
            if (entry.at("table") == "tracks")
                copyOfTrack.emplace(signedInteger(entry.at("before").at("id")), i);
    }
    // Each track.create checks that its rows are what the new track holds.
    // A route that names a track made later belongs to that later image, as
    // a deletion image holds the routes of the tracks listening to it.
    bool moved = false;
    for (std::size_t i = 0; i < copies.size(); ++i) {
        auto &rows = copies[i].contents.at("rows");
        auto kept = Payload::array();
        for (auto &entry : rows) {
            const auto &table = entry.at("table");
            const char *column = table == "track_inputs" ? "source_track_id"
                               : table == "midi_track_outputs" ? "destination_track_id" : nullptr;
            const auto later = column ? copyOfTrack.find(signedInteger(entry.at("before").at(column)))
                                      : copyOfTrack.end();
            if (later != copyOfTrack.end() && later->second > i) {
                copies[later->second].contents.at("rows").push_back(std::move(entry));
                moved = true;
            } else {
                kept.push_back(std::move(entry));
            }
        }
        rows = std::move(kept);
    }
    if (moved)
        for (auto &copy : copies) {
            auto &rows = copy.contents.at("rows");
            std::vector<Payload> sorted(std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
            std::ranges::sort(sorted, {}, [](const Payload &entry) {
                return Identity{entry.at("table").get<std::string>(), entry.at("key").dump()};
            });
            rows = Payload(std::move(sorted));
        }
    return copies;
}
std::vector<Payload> takeLibraryDevices(SQLite::Database &db, Payload &rows) {
    // Reuse the copy's keys and ownership links. A nested rack belongs to
    // its outer device. Its rows stay together for device.insert and Undo.
    const Catalog catalog(db);
    ForeignByChild links;
    for (const auto &[name, references] : catalog.references)
        for (const auto &link : references)
            if (link.action == "CASCADE")
                links[link.child].push_back(&link);
    std::set<std::int64_t> chains;
    for (const auto &entry : rows)
        if (entry.at("table") == "device_chains" && !entry.at("before").at("track_id").is_null())
            chains.insert(signedInteger(entry.at("before").at("id")));
    const auto identity = [](const Payload &entry) {
        return Identity{entry.at("table").get<std::string>(), entry.at("key").dump()};
    };
    std::map<Identity, std::size_t> owner;
    std::vector<Payload> devices;
    for (const auto &entry : rows) {
        const auto &values = entry.at("before");
        if (entry.at("table") == "devices" && chains.contains(signedInteger(values.at("chain_id")))) {
            owner.emplace(identity(entry), devices.size());
            devices.push_back({{"version", 1}, {"root", values.at("id")}, {"rows", Payload::array()}});
        }
    }
    std::size_t known;
    do {
        known = owner.size();
        for (const auto &entry : rows) {
            const auto key = identity(entry);
            if (owner.contains(key))
                continue;
            const auto &values = entry.at("before");
            const auto inherit = [&](const std::optional<Identity> &parent) {
                if (parent)
                    if (const auto found = owner.find(*parent); found != owner.end())
                        owner.emplace(key, found->second);
            };
            if (key.first == "automation_lanes" || key.first == "controller_maps" ||
                (key.first == "extensions" && filter_scale::isMarker(values)))
                inherit(TrackCopyImage::polymorphicOwner({key.first, entry.at("key"), values, nullptr}));
            for (const auto *link : links[key.first])
                inherit(referencedRow(*link, values));
        }
    } while (known != owner.size());
    auto remaining = Payload::array();
    for (auto &entry : rows) {
        const auto found = owner.find(identity(entry));
        if (found == owner.end())
            remaining.push_back(std::move(entry));
        else
            devices[found->second]["rows"].push_back(std::move(entry));
    }
    rows = std::move(remaining);
    return devices;
}
Payload captureTrackForCopy(SQLite::Database &db, std::int64_t root) {
    return captureCopyRows(db, root, std::nullopt, false);
}
RackAutoSelect::Switches captureTrackSwitches(const Payload &capture, const RackAutoSelect &live) {
    RackAutoSelect::Switches switches;
    for (const auto &entry : capture.at("rows")) {
        if (entry.at("table") != "devices" || !entry.at("after").is_null()) continue;
        const auto &row = entry.at("before");
        if (row.at("is_rack") == 0) continue;
        const auto id = signedInteger(row.at("id"));
        switches.emplace(id, live.enabled(id, row.at("rack_kind") == "drum"));
    }
    return switches;
}
Payload copyTrackContents(SQLite::Database &db, const Payload &capture, std::int64_t parent, std::int64_t index,
                          std::int64_t retainedDeviceId, RowIds *ids, RackAutoSelect::Switches *switches) {
    const Catalog catalog(db);
    if (capture.at("assets") != pooledKeys(db, catalog, capture))
        throw std::runtime_error("The track's media or plug-in identities have changed since it was copied.");
    return TrackCopyImage(db, catalog, capture, retainedDeviceId, false, ids, parent).clone(db, catalog, parent, index, switches);
}
ClipDropTrack copyTrackForClipDrop(SQLite::Database &db, std::int64_t source, std::int64_t clip, bool copy,
                                  std::int64_t parent, std::int64_t index, std::int64_t retainedDeviceId,
                                  const RackAutoSelect *live) {
    const Catalog catalog(db);
    const auto clipRow = current(db, catalog.get("clips"), {{"id", clip}});
    if (clipRow.is_null() || signedInteger(clipRow.at("track_id")) != source || !clipRow.at("lane_id").is_null())
        throw std::runtime_error("The clip is no longer on its Arrangement lane.");
    Image image(db, catalog);
    image.collect("tracks", source, copy ? clip : 0);
    const auto captured = image.encode(source);
    const TrackCopyImage prepared(db, catalog, captured, retainedDeviceId, false, nullptr, parent);
    ClipDropTrack result;
    if (live) result.switches = captureTrackSwitches(captured, *live);
    result.contents = prepared.clone(db, catalog, parent, index, &result.switches);
    result.id = result.contents.at("root").get<std::int64_t>();
    if (copy) {
        const auto copied = prepared.copiedId("clips", clip);
        if (!copied)
            throw std::runtime_error("The clip could not be copied to the new track.");
        result.clip = *copied;
        return result;
    }

    result.clip = clip;
    edit::RowEdits edits(db);
    // Routing lanes can be removed when the new track leaves the source group.
    SQLite::Statement data(db, "SELECT d.* FROM automation_data d JOIN automation_lanes l ON l.id=d.lane_id "
                               "WHERE d.clip_id=? AND l.owner_kind IN ('track','device') ORDER BY d.id");
    data.bind(1, clip);
    while (data.executeStep()) {
        auto row = record(data);
        if (const auto lane = prepared.copiedId("automation_lanes", signedInteger(row.at("lane_id")))) {
            row["lane_id"] = *lane;
            const auto id = signedInteger(row.at("id"));
            edits.set("automation_data", id, std::move(row));
        }
    }
    if (auto changes = edits.changes(); !changes.empty()) {
        OpRequest edit;
        edit.opType = "arranger.splice";
        edit.payload = {{"id", clip}, {"changes", std::move(changes)}};
        result.moveEnvelopes = std::move(edit);
    }
    return result;
}
Payload captureTrackSource(SQLite::Database &db, std::int64_t root) {
    const Catalog catalog(db);
    Image image(db, catalog, true);
    image.collect("tracks", root);
    return image.encode(root);
}
void deleteTrack(SQLite::Database& db,std::int64_t root) {
    const Catalog catalog(db);
    Image image(db, catalog);
    image.collect("tracks", root);
    for (const auto& [key, row] : image.rows)
        if (key.first == "tracks" && row.after.is_null() && row.before.at("kind") == "master")
            throw std::runtime_error("The Main track cannot be deleted.");
    SQLite::Statement removeArm(db, "DELETE FROM session_state WHERE key=?");
    for (const auto &[key, row] : image.rows) {
        if (key.first != "tracks" || !row.after.is_null()) continue;
        removeArm.bind(1, manualTrackArmKey(signedInteger(row.before.at("id"))));
        removeArm.exec();
        removeArm.reset();
    }
    removeImage(db, catalog, image);
}
void restoreTrack(SQLite::Database& db,std::int64_t root,const Payload& packet) {
    restoreImage(db, "tracks", root, packet);
}
std::vector<Payload> captureRouting(SQLite::Database& db, std::span<const std::int64_t> ids) {
    if (ids.empty()) return {};
    const Catalog catalog(db);
    std::vector<Payload> packets;
    packets.reserve(ids.size());
    for (const auto id : ids) {
        Image image(db, catalog);
        image.collect("routing", id);
        packets.push_back(image.encode(id));
    }
    return packets;
}
void deleteRouting(SQLite::Database& db, std::span<const std::int64_t> ids) {
    if (ids.empty()) return;
    const Catalog catalog(db);
    Image image(db, catalog);
    for (const auto id : ids) image.collect("routing", id);
    removeImage(db, catalog, image);
}
void restoreRouting(SQLite::Database& db, const Payload& route, const Payload& packet) {
    restoreImage(db, "routing", signedInteger(route.at("id")), packet, &route);
}
Payload captureDevice(SQLite::Database& db,std::int64_t root,std::size_t inverseLimit) {
    const Catalog catalog(db);
    Image image(db, catalog, false, inverseLimit);
    image.collect("devices", root);
    return image.encode(root);
}
void deleteDevice(SQLite::Database& db, std::int64_t root, const Payload* expected) {
    const Catalog catalog(db);
    Image image(db, catalog);
    image.collect("devices", root);
    if (expected && Payload::to_cbor(image.encode(root)) != Payload::to_cbor(*expected))
        throw std::runtime_error("device subtree changed since its recorded removal");
    removeImage(db, catalog, image);
}
void restoreDevice(SQLite::Database& db,std::int64_t root,const Payload& packet) {
    restoreImage(db, "devices", root, packet);
}
Payload captureChain(SQLite::Database& db, std::int64_t root, std::size_t inverseLimit) {
    const Catalog catalog(db);
    Image image(db, catalog, false, inverseLimit);
    image.collect("device_chains", root);
    return image.encode(root);
}
void deleteChain(SQLite::Database& db, std::int64_t root, const Payload* expected) {
    const Catalog catalog(db);
    Image image(db, catalog);
    image.collect("device_chains", root);
    if (expected && Payload::to_cbor(image.encode(root)) != Payload::to_cbor(*expected))
        throw std::runtime_error("chain subtree changed since its recorded removal");
    removeImage(db, catalog, image);
}
void restoreChain(SQLite::Database& db, std::int64_t root, const Payload& packet) {
    restoreImage(db, "device_chains", root, packet);
}
} // namespace adi::detail

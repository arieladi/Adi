// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/cue_settings.hpp"
#include "adi/json_reader.hpp"
#include "adi/store.hpp"
#include "adi/track_audio_output.hpp"
#include <charconv>
#include <SQLiteCpp/SQLiteCpp.h>
#include <cmath>
#include <algorithm>
namespace adi {
std::string monitorOutputRef(int first, bool mono) {
    return (mono ? "ext:mono:" : "ext:stereo:") + std::to_string(first + 1);
}
namespace {
bool validOutput(int first, bool mono) {
    return first >= 0 && first <= (mono ? 63 : 62);
}
// ADR-0291. Old settings and audit rows used the zero-based left channel.
bool readOutput(const Payload& data, const char* key, const char* legacy, int& first, bool& mono) {
    if (data.contains(key) == data.contains(legacy)) return false;
    if (data.contains(legacy)) {
        const auto& value = data.at(legacy);
        if (!value.is_number_integer() || value < 0 || value > 62) return false;
        first = value.get<int>();
        if (first % 2 != 0) return false;
        mono = false;
    } else {
        const auto& ref = data.at(key).get_ref<const std::string&>();
        if (!rows::validOutputRef(ref)) return false;
        mono = ref.starts_with("ext:mono:");
        const auto* end = ref.data() + ref.size();
        int channel = 0;
        if (std::from_chars(ref.data() + (mono ? 9 : 11), end, channel).ec != std::errc{}) return false;
        first = channel - 1;
    }
    return validOutput(first, mono);
}
bool valid(const CueSettings& s) {
    return validOutput(s.firstOutputChannel, s.monoOutput) && validOutput(s.firstMainOutputChannel, s.monoMainOutput) && std::isfinite(s.volumeDb) && s.volumeDb>=-150 && s.volumeDb<=6 &&
        s.referenceTrack>=0 && (!s.referenceOn || s.referenceTrack!=0) &&
        std::is_sorted(s.selectedTracks.begin(),s.selectedTracks.end()) &&
        std::adjacent_find(s.selectedTracks.begin(),s.selectedTracks.end())==s.selectedTracks.end() &&
        std::all_of(s.selectedTracks.begin(),s.selectedTracks.end(),[](std::int64_t id){return id>0;});
}
Payload value(const CueSettings& s, bool staged) {
    Payload data = {{"cue",s.cueMode},{"sip",s.soloInPlace},{"db",s.volumeDb},{"reference",s.referenceFromRole?0:s.referenceTrack},{"reference_on",s.referenceOn},{"selected",s.selectedTracks}};
    if (staged) {
        data["output_ref"] = monitorOutputRef(s.firstOutputChannel, s.monoOutput);
        data["main_output_ref"] = monitorOutputRef(s.firstMainOutputChannel, s.monoMainOutput);
    } else {
        data["first"] = s.firstOutputChannel;
        if (s.firstMainOutputChannel != 0) data["main_first"] = s.firstMainOutputChannel;
    }
    return data;
}
bool update(OpContext& c,const Payload& p,std::string& error,int field) {
    try {
        auto s=readCueSettings(c.store);
        const bool staged = hasTrackAudioOutputStorage(c.store);
        switch(field) {
            case 0:s.cueMode=p.at("on").get<bool>();break;
            case 1:
            case 6: {
                if ((!staged && p.contains("output_ref")) || !readOutput(p, "output_ref", "first",
                                field == 6 ? s.firstMainOutputChannel : s.firstOutputChannel,
                                field == 6 ? s.monoMainOutput : s.monoOutput)) {
                    error = "Choose a mono output or a stereo pair.";
                    return false;
                }
                break;
            }
            case 2:s.volumeDb=p.at("db").get<double>();break;
            case 3:
                s.referenceOn=p.at("on").get<bool>();
                if(p.contains("id")){const auto id=p.at("id").get<std::int64_t>();s.referenceFromRole=id==0;s.referenceTrack=s.referenceFromRole?s.projectReferenceTrack:id;}
                break;
            case 4:s.soloInPlace=p.at("on").get<bool>();break;
            case 5:{
                const auto id=p.at("id").get<std::int64_t>();
                SQLite::Statement track(c.db,"SELECT kind FROM tracks WHERE id=?");track.bind(1,id);
                if(id<=0 || !track.executeStep()){error="Cue target does not exist";return false;}
                const auto kind=track.getColumn(0).getString();
                if(kind!="audio" && kind!="midi" && kind!="instrument" && kind!="group" && kind!="return"){error="Cue target carries no monitor audio";return false;}
                const auto at=std::lower_bound(s.selectedTracks.begin(),s.selectedTracks.end(),id);
                if(p.at("on").get<bool>()){if(at==s.selectedTracks.end() || *at!=id)s.selectedTracks.insert(at,id);}
                else if(at!=s.selectedTracks.end() && *at==id)s.selectedTracks.erase(at);
                break;
            }
            default:error="unknown cue field";return false;
        }
        if(!valid(s)){error="invalid cue output, gain or reference selection";return false;}
        if(field==3 && s.referenceTrack) {
            SQLite::Statement track(c.db,"SELECT kind FROM tracks WHERE id=?");track.bind(1,s.referenceTrack);
            if(!track.executeStep()){error="reference track does not exist";return false;}
            const auto kind=track.getColumn(0).getString();
            if(kind!="audio" && kind!="midi" && kind!="instrument" && kind!="group" && kind!="return"){error="reference must be an audio-carrying non-Main track";return false;}
        }
        SQLite::Statement q(c.db,"INSERT INTO session_state(key,value) VALUES('cue.controls',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
        q.bind(1,value(s, staged).dump());q.exec();return true;
    }catch(const std::exception& e){error=e.what();return false;}
}
CueSettings readControls(const SQLite::Database& db, Payload* cleaned) {
    CueSettings s;
    // Read an optional format field without requiring its migration to land
    // with this monitor backend. Win owns the tracks.role placement (N38).
    bool hasRole=false;
    {SQLite::Statement columns(db,"PRAGMA table_info(tracks)");while(columns.executeStep())hasRole=hasRole || columns.getColumn(1).getString()=="role";}
    if(hasRole){SQLite::Statement role(db,"SELECT id FROM tracks WHERE role='reference' AND id>0 AND kind IN ('audio','midi','instrument','group','return') ORDER BY id LIMIT 1");if(role.executeStep())s.projectReferenceTrack=role.getColumn(0).getInt64();}
    s.referenceTrack=s.projectReferenceTrack;
    const auto defaults=s;
    SQLite::Statement q(db,"SELECT value FROM session_state WHERE key='cue.controls'");
    if(!q.executeStep())return s;
    Payload p;
    try {
        p=json_reader::parse(q.getColumn(0).getString());
        s.cueMode=p.at("cue").get<bool>();s.soloInPlace=p.at("sip").get<bool>();
        if (!readOutput(p, "output_ref", "first", s.firstOutputChannel, s.monoOutput)) return defaults;
        if (p.contains("main_output_ref") || p.contains("main_first")) {
            if (!readOutput(p, "main_output_ref", "main_first", s.firstMainOutputChannel, s.monoMainOutput)) {
                s.firstMainOutputChannel = 0;
                s.monoMainOutput = false;
            }
        }
        s.volumeDb=p.at("db").get<double>();s.referenceTrack=p.at("reference").get<std::int64_t>();s.referenceOn=p.at("reference_on").get<bool>();
        s.referenceFromRole=s.referenceTrack==0;
        if(s.referenceFromRole)s.referenceTrack=s.projectReferenceTrack;
        if(p.contains("selected"))s.selectedTracks=p.at("selected").get<std::vector<std::int64_t>>();
    } catch (const std::exception&) { return defaults; }
    // Look up just the saved monitor targets. A removed explicit reference
    // must never turn on another track, even when a role is available.
    const auto savedCount = s.selectedTracks.size();
    bool lostReference = false;
    const bool wasOn = s.referenceOn;
    if (savedCount != 0 || !s.referenceFromRole) {
        SQLite::Statement track(db, "SELECT 1 FROM tracks WHERE id=? AND kind IN ('audio','midi','instrument','group','return')");
        const auto missing = [&](std::int64_t id) {
            track.reset();
            track.bind(1, id);
            return !track.executeStep();
        };
        std::erase_if(s.selectedTracks, missing);
        if (!s.referenceFromRole && s.referenceTrack > 0 && missing(s.referenceTrack)) {
            lostReference = true;
            s.referenceFromRole = true;
            s.referenceTrack = s.projectReferenceTrack;
            s.referenceOn = false;
        }
    }
    if (!s.referenceTrack) s.referenceOn = false;
    if (!valid(s)) return defaults;
    if (cleaned && (savedCount != s.selectedTracks.size() || lostReference || wasOn != s.referenceOn)) {
        if (savedCount != s.selectedTracks.size()) p["selected"] = s.selectedTracks;
        if (lostReference) p["reference"] = 0;
        p["reference_on"] = s.referenceOn;
        *cleaned = std::move(p);
    }
    return s;
}
}
CueSettings readCueSettings(const Store& store) {
    return readControls(store.db(), nullptr);
}
void reconcileCueTargets(SQLite::Database& db) {
    // ADR-0269 d9-10. The undoable handlers and their inverses never see
    // monitor values. Reconcile only existing controls after the edit, before
    // another operation in the same transaction can reuse the removed ID.
    if (!db.execAndGet("SELECT EXISTS(SELECT 1 FROM session_state WHERE key='cue.controls')").getInt())
        return;
    Payload cleaned;
    readControls(db, &cleaned);
    if (cleaned.is_null()) return;
    SQLite::Statement write(db, "UPDATE session_state SET value=? WHERE key='cue.controls'");
    write.bind(1, cleaned.dump());
    write.exec();
}
void reconcileCueTargets(SQLite::Database& db, std::string_view applied) {
    if (applied != "track.delete" && applied != "track.setRole") return;
    reconcileCueTargets(db);
}
bool cueModeApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,0);}
bool cueOutputApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,1);}
bool mainOutputApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,6);}
bool cueVolumeApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,2);}
bool cueTrackApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,5);}
bool cueReferenceApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,3);}
bool soloInPlaceApply(OpContext& c,const Payload& p,std::string& e){return update(c,p,e,4);}
}

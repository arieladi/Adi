// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
namespace adi {
struct CueSettings {
    bool cueMode=false,soloInPlace=true,referenceOn=false,referenceFromRole=true;
    int firstOutputChannel=0;
    int firstMainOutputChannel=0;
    bool monoOutput=false,monoMainOutput=false;
    double volumeDb=0;
    std::int64_t referenceTrack=0;
    std::int64_t projectReferenceTrack=0; // derived from tracks.role when that format field exists
    std::vector<std::int64_t> selectedTracks;
    friend bool operator==(const CueSettings&,const CueSettings&)=default;
};
std::string monitorOutputRef(int first, bool mono);
CueSettings readCueSettings(const Store&);
// Session maintenance after the journal has applied the edit or its inverse.
void reconcileCueTargets(SQLite::Database&);
void reconcileCueTargets(SQLite::Database&, std::string_view applied);
bool cueModeApply(OpContext&,const Payload&,std::string&);
bool cueOutputApply(OpContext&,const Payload&,std::string&);
bool mainOutputApply(OpContext&,const Payload&,std::string&);
bool cueVolumeApply(OpContext&,const Payload&,std::string&);
bool cueTrackApply(OpContext&,const Payload&,std::string&);
bool cueReferenceApply(OpContext&,const Payload&,std::string&);
bool soloInPlaceApply(OpContext&,const Payload&,std::string&);
}

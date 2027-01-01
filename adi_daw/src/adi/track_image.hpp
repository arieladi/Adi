// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
#include "adi/rack_auto_select.hpp"
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>
namespace adi { class RowIds; }
namespace adi::detail {
inline constexpr std::size_t kRackUndoLimitBytes = 4 * 1024 * 1024;
inline constexpr std::string_view kRackUndoLimitMessage = "lossy_undo would exceed the 4 MiB exact rack undo limit";
inline bool isRackUndoPacket(const Payload& inverse) {
    // New rack inverses use the typed image with only its legacy identity fields.
    return inverse.is_object() && inverse.size() == 3 && inverse.contains("contents") &&
           inverse.contains("id") && inverse.contains("chain");
}
// Owner-thread causal row image for track.delete's paired track.create inverse.
// The journal owns the transaction. Audio and shared plug-in blobs stay pooled.
Payload captureTrack(SQLite::Database&,std::int64_t);
Payload captureTrackForAudioConversion(SQLite::Database&,std::int64_t);
Payload captureTrackForCopy(SQLite::Database &, std::int64_t);
// Keep live switches alongside the clipboard image, including racks in child chains.
RackAutoSelect::Switches captureTrackSwitches(const Payload &capture, const RackAutoSelect &live);
// Re-key a captured track and its owned rows for an ordinary track.create op.
// All referenced pooled assets belong to the same project. The source may have
// been cut since capture, so new identities also skip every captured identity.
// Several copies made for one batch share `ids`, so no two take the same identity.
// A private copy of the clipboard switches is re-keyed for publication on success.
Payload copyTrackContents(SQLite::Database &, const Payload &capture, std::int64_t parent, std::int64_t index,
                          std::int64_t retainedDeviceId = 0, RowIds *ids = nullptr,
                          RackAutoSelect::Switches *switches = nullptr);
struct ClipDropTrack {
    Payload contents;
    std::int64_t id = 0, clip = 0;
    std::optional<OpRequest> moveEnvelopes;
    RackAutoSelect::Switches switches{};
};
// Clone the source track's device chain and static settings. Copy carries the one clip; Move
// keeps the original clip id and transfers its envelopes to the cloned device/track lanes.
ClipDropTrack copyTrackForClipDrop(SQLite::Database &, std::int64_t source, std::int64_t clip, bool copy,
                                  std::int64_t parent, std::int64_t index, std::int64_t retainedDeviceId = 0,
                                  const RackAutoSelect *live = nullptr);
// SC-143: the source and destination can be different stores. Keep pooled ids
// for the caller to resolve by hash or plug-in identity before publication.
// Clips in Session slots stay out, since their scenes belong to the source song.
Payload captureLibraryRows(SQLite::Database &, std::int64_t track, std::optional<std::int64_t> clip);
ClipDropTrack cloneLibraryRows(SQLite::Database &, const Payload &, std::optional<std::int64_t> clip,
                               std::int64_t index, std::int64_t retainedDeviceId, RowIds &ids);
// Clone the whole tracks of one Browser import together. An Audio From or MIDI
// To between two of them follows both copies; one to a track left behind is
// cleared, as for a single track.
std::vector<ClipDropTrack> cloneLibraryTracks(SQLite::Database &, std::span<const Payload> captures,
                                              std::span<const std::int64_t> indices, std::int64_t retainedDeviceId,
                                              RowIds &ids);
// Split a cloned clip into device.insert packets and the remaining clip rows.
std::vector<Payload> takeLibraryDevices(SQLite::Database &, Payload &rows);
// Read-only causal source rows for render fingerprints. Includes restrictive
// FK dependants, with no delete/restore safety relaxation. Freeze metadata and
// purely visual/controller layout rows are excluded to avoid self-reference.
Payload captureTrackSource(SQLite::Database &, std::int64_t);
// Same causal image authority for devices, including nested chains, polymorphic
// key connections and their owned taps. No parallel row-copy implementation.
// Clipboard settings have no original identity image or external dependants.
bool captureDeviceForCopy(OpContext&, std::int64_t, Payload&, std::string&);
Payload captureDevice(SQLite::Database&, std::int64_t, std::size_t inverseLimit = 0);
void deleteDevice(SQLite::Database&, std::int64_t, const Payload* expected = nullptr);
void restoreDevice(SQLite::Database&,std::int64_t,const Payload&);
/// Causal image rooted at a device chain, including all nested devices.
Payload captureChain(SQLite::Database&, std::int64_t, std::size_t inverseLimit = 0);
void deleteChain(SQLite::Database&, std::int64_t, const Payload* expected = nullptr);
void restoreChain(SQLite::Database&, std::int64_t, const Payload&);
void deleteTrack(SQLite::Database&,std::int64_t);
void restoreTrack(SQLite::Database&,std::int64_t,const Payload&);
/// Routing rows and their polymorphic owners, in the same order as ids.
std::vector<Payload> captureRouting(SQLite::Database&, std::span<const std::int64_t> ids);
void deleteRouting(SQLite::Database&, std::span<const std::int64_t> ids);
void restoreRouting(SQLite::Database&, const Payload& route, const Payload& packet);
}

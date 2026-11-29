// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/edit_plan.hpp"
#include "adi/audio/auto_warp.hpp"
#include "adi/audio/short_sample_warp.hpp"
#include "adi/audio/warp.hpp"
#include "adi/library/sample_warp_policy.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/queue.hpp"
#include <functional>
namespace adi::library {class Index;}
namespace adi::media {struct MediaResult; class ProjectJobAdmission;}
namespace adi::clip_edit {
struct MaterialFiles;
struct MaterialEdit {
    // A configured import protects its captured song while the owner holds
    // the prepared edit. Staged file cleanup can use the admission until then.
    std::shared_ptr<const media::ProjectJobAdmission> jobAdmission{};
    PreparedEdit edit;
    std::vector<std::shared_ptr<MaterialFiles>> files;
    std::optional<std::size_t> refusedImport;
};
struct ImportOptions {
    std::filesystem::path source;
    std::int64_t track=0,clipId=0,mediaId=0,importedUtc=0;
    TimePoint at;
    bool copyIn=false,warp=false,edgeFades=false; // Create Fades defaults off
    audio::WarpMode warpMode=audio::WarpMode::Beats;
    audio::AutoWarpOptions warpAnalysis;
    std::stop_token stop;
    std::optional<edit_plan::EditPolicy> arrangementPlacement; // the Arrangement drop owns overlap policy
    std::optional<audio::ShortSampleWarpInput> shortSample = {};
    std::optional<library::SampleWarpPolicy> shortSamplePolicy = {};
    // When a pending source was already presented, commit those same bytes.
    std::string verifiedPendingHash{};
};
/// Off-callback, on this connection's owner. Does not change project rows.
/// Keep the document generation with the job. Hosts keep their thread contract.
[[nodiscard]] MaterialEdit prepareImportAudio(Store&,const ImportOptions&,double referenceRate);
// Explicit app-owned library: authored defaults override automatic Warp. Missing
// defaults use normal import; unsupported/mismatched authored data refuse. The
// captured native request owns all values; no library survives into commit/play.
[[nodiscard]] MaterialEdit prepareImportAudio(Store&,const ImportOptions&,double referenceRate,const library::Index*);
struct ImportBatch {
    std::vector<ImportOptions> imports;
    std::vector<OpRequest> createTracks;
    std::optional<std::int64_t> expectedHead;
    bool consecutive = false;
    std::optional<edit_plan::EditPolicy> placementPolicy;
};
/// Prepare all destinations from one store snapshot. Clip positions are taken from each input
/// unless consecutive is true, when the previous clip's authored end is used.
[[nodiscard]] MaterialEdit prepareImportAudioBatch(Store&, const ImportBatch&, double referenceRate,
                                                   const library::Index* sampleDefaults = nullptr);
/// Capture a closed rendered WAV as owned material without creating a clip.
/// The caller owns the read snapshot and the remaining captured edit ops.
/// A readable identical pool entry keeps its existing id and path.
[[nodiscard]] media::MediaResult stageRenderedAudio(Store&,MaterialEdit&,const std::filesystem::path&,
                                                   std::int64_t mediaId,std::int64_t importedUtc,
                                                   std::stop_token={});
struct BounceOptions {
    render::Job job; // source/range/rate/encoding; project/directory assigned by capture
    ImportOptions destination;
    std::optional<RangeSelection> replace; // explicit Bounce in Place selection
};
/// Captures a private SQLite backup (including WAL) before rendering; the live
/// Session is never processed. The output becomes media+clip in one undo step.
[[nodiscard]] MaterialEdit prepareBounce(Store&,const BounceOptions&,engine::DeviceLoader={},render::Control={});
/// Publication is no-clobber, immediately before SQL commit. Failure removes
/// only files this attempt created; private originals survive for same-job
/// retry after late SQL failure. Successful undo retains imported media.
[[nodiscard]] CommitResult commitMaterial(Store&,MaterialEdit&,Actor=Actor::User);
struct MaterialPublication {
    std::filesystem::path relativePath;
    std::string blake3;
    media::FileRevision revision;
    media::PublishResult delivery;
};
// Optional enrollment in this same SQL transaction. Called only for a fresh
// durable no-clobber publication verified at its destination. The observer
// may write its metadata through this connection but must not commit or
// change published files. A thrown exception vetoes the enclosing edit.
using MaterialPublicationObserver = std::function<void(SQLite::Database&, const MaterialPublication&)>;
[[nodiscard]] CommitResult commitMaterial(Store&,MaterialEdit&,Actor,MaterialPublicationObserver);
}

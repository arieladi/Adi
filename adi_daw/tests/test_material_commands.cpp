// SPDX-License-Identifier: AGPL-3.0-or-later
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"
#include "adi/material_commands.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cstdio>
#include <fstream>
#include <stdexcept>
namespace {
using namespace adi;
int checks=0,failures=0;
void check(bool ok,const char* what){++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);}}
struct Project {
    test::TempDirectory temporary{"material_commands","actions"};
    std::unique_ptr<Store> store;
    Project() {
        StoreError error{};store=Store::create(temporary.path()/"song.adi",error);
        if(!store)throw std::runtime_error(toString(error));
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Audio'),(29,'master','Main')");
        std::vector<float> samples(2048);
        for(std::size_t i=0;i<samples.size();++i)samples[i]=static_cast<float>(i%31)/64;
        audio::WavWriter writer(temporary.path()/"source.wav",48000,2,audio::WavFormat::Float32);
        writer.write(samples.data(),1024);writer.close();
    }
    clip_edit::ImportOptions options()const {
        clip_edit::ImportOptions result;result.source=temporary.path()/"source.wav";result.track=21;
        result.clipId=7;result.mediaId=8;result.at={1,0};result.copyIn=true;return result;
    }
};
void imports() {
    Project p;auto& db=p.store->db();auto options=p.options();
    auto prepared=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(prepared.edit.ok && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM clips").getInt()==0,"import capture hashes and stages without project writes");
    const auto committed=clip_edit::commitMaterial(*p.store,prepared);
    if(!committed.ok)std::printf("import: %s\n",committed.error.c_str());
    check(committed.ok && committed.seqs.size()==2,"media and complete playing clip share one native transaction");
    check(db.execAndGet("SELECT frames FROM media_files WHERE id=8").getInt64()==1024 &&
          db.execAndGet("SELECT sample_rate FROM media_files WHERE id=8").getInt()==48000 &&
          db.execAndGet("SELECT channels FROM media_files WHERE id=8").getInt()==2 &&
          db.execAndGet("SELECT src_len_frames FROM audio_clips").getInt64()==1024,"audio attachment has complete immutable source dimensions");
    const auto path=media::projectFolder(*p.store)/media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files").getString());
    check(std::filesystem::exists(path) && path.parent_path().filename()=="audio" && path.filename()=="source.wav",
          "copy-in publishes under the sample's own name in the project media folder");
    check(!clip_edit::commitMaterial(*p.store,prepared).ok && std::filesystem::exists(path),"reusing a completed material result cannot delete its committed media");
    check(db.execAndGet("SELECT fade_in_ticks+fade_out_ticks FROM clips").getInt64()==0 &&
          db.execAndGet("SELECT warp_enabled FROM audio_clips").getInt()==0,"clean import defaults to no automatic fades and Warp off");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 && std::filesystem::exists(path),"undo removes media and clip together while retaining the owned source file");
    check(History(*p.store).redo().ok && db.execAndGet("SELECT count(*) FROM audio_clips").getInt()==1,"redo needs no external source probe");
    options.clipId=9;options.mediaId=10;options.at={0,5765760};options.edgeFades=true;
    auto duplicate=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(duplicate.edit.ok && clip_edit::commitMaterial(*p.store,duplicate).ok &&
          db.execAndGet("SELECT count(*) FROM media_files").getInt()==1 &&
          db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=9").getInt64()>0,"reimport deduplicates media and explicit edge-fade choice acts");
    options.warp=true;auto unsupported=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(!unsupported.edit.ok && unsupported.edit.error.find("source tempo")!=std::string::npos,"a short sample without a measured beat needs an explicit source tempo");
}
void refusalAndRollback() {
    Project p;auto options=p.options();auto& db=p.store->db();
    auto prepared=clip_edit::prepareImportAudio(*p.store,options,48000);
    OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Newer"}};
    check(OpJournal(*p.store).commit(rename).ok,"intervening project edit");
    const auto stale=clip_edit::commitMaterial(*p.store,prepared);
    check(!stale.ok && stale.stale && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0,"stale import refuses before publication or any media row");
    prepared=clip_edit::prepareImportAudio(*p.store,options,48000);
    {
        auto current=prepared.edit.options.beforeCommit;
        (void)current;
        // Fail after publication, during SQL COMMIT, through a deferred FK.
        db.exec("CREATE TABLE future_deferred(id INTEGER PRIMARY KEY,parent INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED) STRICT");
        db.exec("CREATE TRIGGER fail_import AFTER INSERT ON clips BEGIN INSERT INTO future_deferred VALUES(new.id,999);END");
        const auto result=clip_edit::commitMaterial(*p.store,prepared);
        check(!result.ok && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 &&
              db.execAndGet("SELECT count(*) FROM clips").getInt()==0,"late SQL commit failure rolls back every project row");
        bool empty=true;for(const auto& entry:std::filesystem::directory_iterator(p.temporary.path()/"audio")){(void)entry;empty=false;}
        check(empty,"late SQL failure removes only the newly published media");
        db.exec("DROP TRIGGER fail_import;DROP TABLE future_deferred");
        const auto retry=clip_edit::commitMaterial(*p.store,prepared);
        check(retry.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,
              "same prepared material survives publication and late SQL rollback for retry");
    }
}
void copyInNameCollision() {
    namespace fs = std::filesystem;
    Project project;
    auto options = project.options();
    const auto mediaFolder = project.temporary.path() / "audio";
    fs::create_directory(mediaFolder);
    const auto collision = mediaFolder / "SOURCE.WAV";
    {
        std::ofstream body(collision, std::ios::binary);
        body << "unrelated media";
    }
    const auto original = media::blake3File(collision).hex;
    auto prepared = clip_edit::prepareImportAudio(*project.store, options, 48000);
    const auto committed = clip_edit::commitMaterial(*project.store, prepared);
    check(committed.ok && media::mediaRow(project.store->db(), 8).at("rel_path") == "audio/source (2).wav" &&
          media::blake3File(collision).hex == original,
          "a different file of the same portable name survives and the sample receives a clash suffix");
}
void nativePublicationLedger() {
    namespace fs = std::filesystem;
    const media::MediaRetirementLedger ledger{"test.fixture.material-retirement"};
    Project copied;
    auto& db = copied.store->db();
    SQLite::Database* expectedDb = &db;
    unsigned observed = 0;
    bool visibleInTransaction = false;
    const auto enroll = [&](SQLite::Database& connection, const clip_edit::MaterialPublication& proof) {
        ++observed;
        if (&connection != expectedDb) throw std::runtime_error("wrong publication owner");
        const media::OwnedMediaRevision claim{{proof.relativePath, proof.blake3}, proof.revision};
        if (!ledger.recordPublication(connection, claim, proof.delivery))
            throw std::runtime_error("invalid receipt from native Material publication");
        visibleInTransaction = ledger.load(connection).owned.size() == 1;
    };
    const auto source = copied.options().source;
    const auto sourceDigest = media::blake3File(source).hex;
    auto prepared = clip_edit::prepareImportAudio(*copied.store, copied.options(), 48000);
    check(prepared.edit.ok && ledger.load(db).owned.empty(), "prepare creates no durable publication claim");
    if (!prepared.edit.ok) return;

    // The deferred constraint fires at the outer SQL COMMIT, after receipt enrollment.
    db.exec("CREATE TABLE material_receipt_veto(id INTEGER PRIMARY KEY,parent INTEGER "
            "REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED) STRICT;"
            "CREATE TRIGGER material_receipt_veto_insert AFTER INSERT ON clips "
            "BEGIN INSERT INTO material_receipt_veto VALUES(new.id,999);END;");
    const auto veto = clip_edit::commitMaterial(*copied.store, prepared, Actor::User, enroll);
    check(!veto.ok && observed == 1 && visibleInTransaction,
          "a new publication reaches the owner transaction before deferred SQL veto");
    check(ledger.load(db).owned.empty() && ledger.load(db).pending.empty() &&
              db.execAndGet("SELECT count(*) FROM media_files").getInt() == 0 &&
              fs::is_empty(media::projectFolder(*copied.store) / "audio") &&
              media::blake3File(source).hex == sourceDigest,
          "SQL veto rolls back the claim and project rows and retains the original source");
    db.exec("DROP TRIGGER material_receipt_veto_insert; DROP TABLE material_receipt_veto");

    const auto retry = clip_edit::commitMaterial(*copied.store, prepared, Actor::User, enroll);
    const auto enrolled = ledger.load(db);
    check(retry.ok && observed == 2 && enrolled.owned.size() == 1 && enrolled.pending.empty(),
          "the same capture publishes and enrolls successfully after deferred SQL veto");
    if (enrolled.owned.size() == 1) {
        const auto& claim = enrolled.owned.front();
        const auto native = media::blake3FileWithRevision(
            media::projectFolder(*copied.store) / claim.source.relativePath, {});
        check(native.hash && native.hash.hex == sourceDigest && claim.source.blake3 == sourceDigest &&
                  native.revision == claim.revision && claim.source.relativePath == media::pathFromUtf8(
                      media::mediaRow(db, 8).at("rel_path").get<std::string>()),
              "the committed receipt names and identifies the actual verified final copy");
    }
    auto repeat = copied.options();
    repeat.clipId = 9;
    repeat.mediaId = 10;
    repeat.at = {1, 100000000};
    auto reused = clip_edit::prepareImportAudio(*copied.store, repeat, 48000);
    const auto beforeReused = observed;
    check(clip_edit::commitMaterial(*copied.store, reused, Actor::User, enroll).ok && observed == beforeReused,
          "sound reused from the committed media pool emits no publisher receipt");
    {
        StoreError error{};
        const auto reopened = Store::open(copied.store->path(), error, true);
        check(reopened && ledger.load(reopened->db()).owned.size() == 1,
              "a new read connection observes the same committed ownership");
    }

    Project inPlace;
    expectedDb = &inPlace.store->db();
    auto local = inPlace.options();
    local.copyIn = false;
    auto reference = clip_edit::prepareImportAudio(*inPlace.store, local, 48000);
    const auto beforeInPlace = observed;
    check(clip_edit::commitMaterial(*inPlace.store, reference, Actor::User, enroll).ok && observed == beforeInPlace &&
              ledger.load(inPlace.store->db()).owned.empty(),
          "an explicitly in-place file inside the song emits no receipt");

    Project existing;
    expectedDb = &existing.store->db();
    auto intended = clip_edit::prepareImportAudio(*existing.store, existing.options(), 48000);
    fs::path target;
    for (const auto& request : intended.edit.requests)
        if (request.opType == "media.import")
            target = media::projectFolder(*existing.store) /
                media::pathFromUtf8(request.payload.at("row").at("rel_path").get<std::string>());
    if (target.empty()) throw std::runtime_error("missing capture target for collision fixture");
    fs::copy_file(existing.options().source, target);
    std::error_code identityError;
    const auto preexisting = media::readFileRevision(target, identityError);
    const auto beforeCollision = observed;
    check(clip_edit::commitMaterial(*existing.store, intended, Actor::User, enroll).ok && observed == beforeCollision &&
              ledger.load(existing.store->db()).owned.empty() && preexisting &&
              media::readFileRevision(target, identityError) == preexisting,
          "an identical no-clobber collision leaves the pre-existing file unchanged and unclaimed");
}
void externalCopyOwnership() {
    Project p;auto options=p.options();options.copyIn=false;
    test::TempDirectory library{"material_commands","external_library"};
    const auto source=library.path()/"source.wav";
    std::filesystem::copy_file(options.source,source);
    options.source=source;
    auto external=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(clip_edit::commitMaterial(*p.store,external).ok,"first import references external source explicitly");
    const auto externalRow=media::mediaRow(p.store->db(),8);
    options.copyIn=true;options.clipId=10;options.mediaId=11;
    auto owned=clip_edit::prepareImportAudio(*p.store,options,48000);
    const auto copied=clip_edit::commitMaterial(*p.store,owned);
    const auto row=media::mediaRow(p.store->db(),8);std::string error;
    const auto playable=media::resolveMedia(media::projectFolder(*p.store),row,error);
    check(copied.ok && playable.parent_path().filename()=="audio" &&
          p.store->db().execAndGet("SELECT count(*) FROM media_files").getInt()==1,
          "copy-in rehomes an existing valid external media identity into owned audio");
    check(History(*p.store).undo().ok && media::mediaRow(p.store->db(),8)==externalRow && std::filesystem::exists(options.source),
          "undo of rehoming restores the still-existing external source path");
    Project changed;auto notCopied=changed.options();notCopied.copyIn=false;
    auto captured=clip_edit::prepareImportAudio(*changed.store,notCopied,48000);
    {std::ofstream writer(notCopied.source,std::ios::binary|std::ios::trunc);writer<<"changed after prepare";}
    const auto refused=clip_edit::commitMaterial(*changed.store,captured);
    check(!refused.ok && changed.store->db().execAndGet("SELECT count(*) FROM media_files").getInt()==0 && std::filesystem::exists(notCopied.source),
          "external material changes refuse native commit without deleting that source");
}
void retainedCopyOwnership() {
    namespace fs=std::filesystem;
    Project p;
    test::TempDirectory library{"material_commands","duplicate_library"};
    auto options=p.options();
    const auto incoming=library.path()/"incoming.wav";
    fs::copy_file(options.source,incoming);
    fs::remove(options.source);
    options.source=incoming;
    auto first=clip_edit::prepareImportAudio(*p.store,options,48000);
    if(!clip_edit::commitMaterial(*p.store,first).ok)throw std::runtime_error("publish first owned import");
    const auto folder=media::projectFolder(*p.store);
    const auto oldPath=folder/media::pathFromUtf8(media::mediaRow(p.store->db(),8).at("rel_path").get<std::string>());
    const auto retained=folder/"Samples/Recorded/relocated.wav";
    fs::create_directories(retained.parent_path());
    fs::rename(oldPath,retained);
    if(!media::relinkMedia(*p.store,8,retained).ok)throw std::runtime_error("capture the native relocation");
    const auto retainedRow=media::mediaRow(p.store->db(),8);

    options.clipId=10;options.mediaId=11;
    auto copy=clip_edit::prepareImportAudio(*p.store,options,48000);
    {std::ofstream changed(incoming,std::ios::binary|std::ios::trunc);changed<<"changed after private copy";}
    const auto copied=clip_edit::commitMaterial(*p.store,copy);
    check(copied.ok && copied.seqs.size()==1 && media::mediaRow(p.store->db(),8)==retainedRow && fs::is_empty(folder/"audio"),
          "copy-in keeps the relocated owned path after the incoming alias changes");

    fs::remove(incoming);
    fs::copy_file(retained,incoming);
    clip_edit::ImportBatch batch;
    batch.expectedHead=OpJournal(*p.store).headSeq();
    options.clipId=12;options.mediaId=13;batch.imports.push_back(options);
    options.clipId=14;options.mediaId=15;batch.imports.push_back(options);
    auto batchCopy=clip_edit::prepareImportAudioBatch(*p.store,batch,48000);
    const auto batchResult=clip_edit::commitMaterial(*p.store,batchCopy);
    check(batchResult.ok && batchResult.seqs.size()==2 && fs::is_empty(folder/"audio") &&
          p.store->db().execAndGet("SELECT count(*) FROM audio_clips WHERE media_id=8").getInt()==4,
          "batch duplicates reuse the same song file and append only clip edits");
    fs::remove(incoming);
    History history(*p.store);
    std::string error;
    check(history.undo().ok && history.redo().ok && media::mediaRow(p.store->db(),8)==retainedRow &&
          media::resolveMedia(folder,retainedRow,error)==retained,
          "Undo and Redo keep the relocated file after the outside alias is removed");

    fs::copy_file(retained,incoming);
    options.clipId=16;options.mediaId=17;
    auto stale=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(stale.edit.ok,"capture another import against the verified owned file");
    const auto before=OpJournal(*p.store).headSeq();
    {
        std::fstream changed(retained,std::ios::binary|std::ios::in|std::ios::out);
        changed.seekg(-1,std::ios::end);
        char previous=0;changed.get(previous);
        changed.seekp(-1,std::ios::end);changed.put(static_cast<char>(previous^1));
        if(!changed)throw std::runtime_error("mutate the retained bytes at the same length");
    }
    const auto rejected=clip_edit::commitMaterial(*p.store,stale);
    check(!rejected.ok && rejected.error.find("owned media changed")!=std::string::npos &&
          OpJournal(*p.store).headSeq()==before && fs::is_empty(folder/"audio") &&
          p.store->db().execAndGet("SELECT count(*) FROM clips WHERE id=16").getInt()==0,
          "a change to the retained file refuses the prepared clip and leaves no journal step");
}
void reuseHistoryOnlyMedia() {
    namespace fs=std::filesystem;
    Project p;
    test::TempDirectory library{"material_commands","history_library"};
    auto options=p.options();
    auto first=clip_edit::prepareImportAudio(*p.store,options,48000);
    if(!clip_edit::commitMaterial(*p.store,first).ok)throw std::runtime_error("publish the first owned import");
    const auto folder=media::projectFolder(*p.store);
    const auto oldPath=folder/media::pathFromUtf8(media::mediaRow(p.store->db(),8).at("rel_path").get<std::string>());
    const auto retained=folder/"Samples/Recorded/retained.wav";
    fs::create_directories(retained.parent_path());
    fs::rename(oldPath,retained);
    if(!media::relinkMedia(*p.store,8,retained).ok)throw std::runtime_error("record the relocation in native history");
    fs::remove(options.source);
    History history(*p.store);
    if(!history.undo().ok || !history.undo().ok)throw std::runtime_error("return to before the import and relink");
    auto& db=p.store->db();
    check(db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 && fs::exists(retained),
          "Undo leaves the relocated file reachable only through native history");

    const auto incoming=library.path()/"alias.WAV";
    fs::copy_file(retained,incoming);
    options.source=incoming;options.clipId=10;options.mediaId=11;
    const auto before=digestProject(*p.store).text;
    auto reimport=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(reimport.edit.ok && digestProject(*p.store).text==before,"historical lookup does not write the project");
    const auto copied=clip_edit::commitMaterial(*p.store,reimport);
    check(copied.ok && copied.seqs.size()==2 && media::mediaRow(db,11).at("rel_path")=="Samples/Recorded/retained.wav" &&
          db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=10").getInt64()==11 && fs::is_empty(folder/"audio"),
          "new import reuses the historical song path with a different media id and filename extension");
    fs::remove(incoming);
    check(history.undo().ok && history.redo().ok &&
          media::mediaRow(db,11).at("rel_path")=="Samples/Recorded/retained.wav" && fs::exists(retained),
          "Undo and Redo keep the new import attached to the retained file without its outside alias");

    if(!history.undo().ok)throw std::runtime_error("remove the reimport's live row before recapture");
    fs::copy_file(retained,incoming);
    options.clipId=12;options.mediaId=13;
    auto stale=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(stale.edit.ok,"capture again while the retained bytes are verified");
    const auto expectedHead=OpJournal(*p.store).headSeq();
    {
        std::fstream changed(retained,std::ios::binary|std::ios::in|std::ios::out);
        changed.seekg(-1,std::ios::end);
        char previous=0;changed.get(previous);
        changed.seekp(-1,std::ios::end);changed.put(static_cast<char>(previous^1));
        if(!changed)throw std::runtime_error("change the retained sample at the same size");
    }
    const auto rejected=clip_edit::commitMaterial(*p.store,stale);
    check(!rejected.ok && rejected.error.find("owned media changed")!=std::string::npos &&
          OpJournal(*p.store).headSeq()==expectedHead && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0,
          "changing a history-only file after capture refuses the new row and clip atomically");
}
void batchImports() {
    Project p;
    auto &db = p.store->db();
    auto first = p.options();
    first.at = {0, 0};
    first.track = 22;
    first.edgeFades = true;
    auto second = first;
    second.source = p.temporary.path() / "same-bytes.wav";
    std::filesystem::copy_file(first.source, second.source);
    second.clipId = 9;
    second.mediaId = 10;
    auto third = first;
    third.source = p.temporary.path() / "another.wav";
    third.clipId = 11;
    third.mediaId = 12;
    clip_edit::ImportBatch batch;
    batch.expectedHead = OpJournal(*p.store).headSeq();
    batch.consecutive = true;
    batch.imports = {first, second, third};
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 22}, {"kind", "audio"}, {"name", "Imported"}, {"index", 1}};
    batch.createTracks.push_back(create);
    auto bad = clip_edit::prepareImportAudioBatch(*p.store, batch, 48000);
    check(!bad.edit.ok && bad.refusedImport == 2 && !clip_edit::commitMaterial(*p.store, bad).ok &&
          db.execAndGet("SELECT count(*) FROM tracks WHERE id=22").getInt() == 0 && !History(*p.store).head(),
          "SC-158: a missing last file refuses the complete batch before editing the project");
    {
        std::vector<float> samples(2048, 0.1f);
        audio::WavWriter writer(third.source, 48000, 2, audio::WavFormat::Float32);
        writer.write(samples.data(), 1024);
        writer.close();
    }
    auto ready = clip_edit::prepareImportAudioBatch(*p.store, batch, 48000);
    check(ready.edit.ok, "SC-158: prepare consecutive files, fades, copy and a new track");
    if (!ready.edit.ok) return;
    db.exec("CREATE TABLE batch_deferred(id INTEGER PRIMARY KEY,parent INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED) STRICT");
    db.exec("CREATE TRIGGER fail_batch AFTER INSERT ON clips WHEN new.id=11 BEGIN INSERT INTO batch_deferred VALUES(new.id,999);END");
    const auto refused = clip_edit::commitMaterial(*p.store, ready);
    check(!refused.ok && std::filesystem::is_empty(p.temporary.path() / "audio") &&
          db.execAndGet("SELECT count(*) FROM tracks WHERE id=22").getInt() == 0 && !History(*p.store).head(),
          "SC-158: deferred SQL refusal retracts both new copied assets and all project rows");
    db.exec("DROP TRIGGER fail_batch;DROP TABLE batch_deferred");
    const auto before = digestProject(*p.store).text;
    const auto landed = clip_edit::commitMaterial(*p.store, ready);
    const auto after = digestProject(*p.store).text;
    check(landed.ok && db.execAndGet("SELECT count(*) FROM media_files").getInt() == 2 &&
          db.execAndGet("SELECT count(*) FROM audio_clips WHERE media_id=8").getInt() == 2 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND fade_in_ticks>0 AND fade_out_ticks>0").getInt() == 3 &&
          db.execAndGet("SELECT b.pos_ticks=a.pos_ticks+a.length_ticks AND c.pos_ticks=b.pos_ticks+b.length_ticks "
                        "FROM clips a,clips b,clips c WHERE a.id=7 AND b.id=9 AND c.id=11").getInt() == 1,
          "SC-158: one commit preserves order and fades and deduplicates different files of the same content");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt() == 0 &&
          db.execAndGet("SELECT count(*) FROM tracks WHERE id=22").getInt() == 0 && !History(*p.store).head() &&
          History(*p.store).redo().ok && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22").getInt() == 3,
          "SC-158: one Undo and one Redo cover the complete drop");
    // Every stored row, the media pool included, not only the clips and the track.
    check(History(*p.store).undo().ok && digestProject(*p.store).text == before,
          "SC-158: Undo of the drop restores every project row, the media pool included");
    check(History(*p.store).redo().ok && digestProject(*p.store).text == after,
          "SC-158: Redo of the drop repeats every project row");
}
// SC-35: an audio file dropped on the Arrangement over a clip replaces what it
// covers, in the same Undo step as its import (arrangementPlacement).
void dropReplacesCovered() {
    Project p;
    auto &db = p.store->db();
    auto earlier = p.options();
    earlier.clipId = 5;
    earlier.mediaId = 6;
    auto seeded = clip_edit::prepareImportAudio(*p.store, earlier, 48000);
    if (!seeded.edit.ok || !clip_edit::commitMaterial(*p.store, seeded).ok) {
        check(false, "SC-35: seed the clip the drop covers");
        return;
    }
    auto dropped = p.options();
    dropped.source = p.temporary.path() / "dropped.wav";
    {
        std::vector<float> samples(2048, 0.2f);
        audio::WavWriter writer(dropped.source, 48000, 2, audio::WavFormat::Float32);
        writer.write(samples.data(), 1024);
        writer.close();
    }
    dropped.at = {1, 10000000};
    dropped.arrangementPlacement = edit_plan::EditPolicy{};
    const auto before = digestProject(*p.store).text;
    const auto head = History(*p.store).head();
    auto prepared = clip_edit::prepareImportAudio(*p.store, dropped, 48000);
    const auto landed = prepared.edit.ok ? clip_edit::commitMaterial(*p.store, prepared) : CommitResult{};
    check(prepared.edit.ok && landed.ok, ("SC-35: the drop over a clip commits: " + prepared.edit.error + landed.error).c_str());
    if (!landed.ok)
        return;
    check(db.execAndGet("SELECT count(*) FROM clips WHERE id=5 AND pos_ns=0 AND length_ns=10000000").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=7 AND pos_ns=10000000").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM media_files").getInt() == 2,
          "SC-35: the dropped file is imported and the covered part of the clip is gone");
    const auto after = digestProject(*p.store).text;
    check(History(*p.store).undo().ok && History(*p.store).head() == head && digestProject(*p.store).text == before,
          "SC-35: one Undo of the drop restores the covered clip, the media pool and every other row");
    check(History(*p.store).redo().ok && digestProject(*p.store).text == after,
          "SC-35: Redo of the drop repeats every project row");
}
void batchReplacement() {
    Project project;
    auto& db = project.store->db();
    db.exec("INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) "
            "VALUES(6,21,'midi','Original',0,1000000)");
    auto first = project.options();
    first.at = {0, 200000};
    auto second = first;
    second.clipId = 9;
    second.mediaId = 10;
    clip_edit::ImportBatch batch;
    batch.expectedHead = OpJournal(*project.store).headSeq();
    batch.consecutive = true;
    batch.placementPolicy.emplace();
    batch.imports = {first, second};
    auto prepared = clip_edit::prepareImportAudioBatch(*project.store, batch, 48000);
    const auto applied = clip_edit::commitMaterial(*project.store, prepared);
    if (!applied.ok)
        std::printf("batch replacement: %s\n", applied.error.c_str());
    check(prepared.edit.ok && applied.ok &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21").getInt() == 4 &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=6").getInt64() == 200000 &&
              db.execAndGet("SELECT count(*) FROM clips a,clips b,clips tail WHERE a.id=7 AND b.id=9 "
                            "AND tail.name='Original' AND b.pos_ticks=a.pos_ticks+a.length_ticks "
                            "AND tail.pos_ticks=b.pos_ticks+b.length_ticks "
                            "AND tail.pos_ticks+tail.length_ticks=1000000").getInt() == 1,
          "SC-35/158: consecutive files in one drop clear the same original together and preserve both faces");
    check(applied.ok && History(*project.store).undo().ok &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21").getInt() == 1 &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=6").getInt64() == 1000000,
          "SC-35/158: one Undo restores the whole original after a consecutive replacement");
}

void dropsIgnoreSessionSlots() {
    for (const bool consecutive : {false, true}) {
        Project project;
        auto& store = *project.store;
        auto& db = store.db();
        test::applySessionSchema(db);
        db.exec("INSERT INTO scenes(id,ord) VALUES(1,0);"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(101,21,'midi',0,5765760);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(21,1,101);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) "
                "VALUES(91,'track',21,'volume','real');");
        test::seedSessionMarker(db);
        AutomationPoint point{};
        point.time = 50000;
        point.value = -6;
        point.point_id = 1;
        const auto automation = writeStream<AutomationPoint>(FourCC::Automation, {&point, 1});
        check(store.putAutomationData(91, {}, automation), "drop fixture writes Volume automation inside the import");

        const edit_plan::EditPolicy replace{.deleteOverlaps = true, .automationFollowsClips = true};
        auto first = project.options();
        auto prepared = [&] {
            if (!consecutive) {
                first.arrangementPlacement = replace;
                return clip_edit::prepareImportAudio(store, first, 48000);
            }
            auto second = first;
            second.clipId = 9;
            second.mediaId = 10;
            clip_edit::ImportBatch batch;
            batch.imports = {first, second};
            batch.expectedHead = OpJournal(store).headSeq();
            batch.consecutive = true;
            batch.placementPolicy = replace;
            return clip_edit::prepareImportAudioBatch(store, batch, 48000);
        }();
        const auto landed = clip_edit::commitMaterial(store, prepared);
        if (!landed.ok)
            std::printf("drop with Session slot: %s\n", landed.error.c_str());
        check(landed.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id IN (7,9)").getInt() ==
                  (consecutive ? 2 : 1) &&
              db.execAndGet("SELECT clip_id FROM clip_slots WHERE track_id=21 AND scene_id=1").getInt64() == 101 &&
              store.getAutomationData(91, {}) == automation,
              consecutive ? "batch drop ignores the Session slot and keeps Arrangement Volume automation"
                          : "single drop ignores the Session slot and keeps Arrangement Volume automation");
    }
}

void bounce() {
    Project p;auto& db=p.store->db();auto imported=clip_edit::prepareImportAudio(*p.store,p.options(),48000);
    check(clip_edit::commitMaterial(*p.store,imported).ok,"bounce fixture imports source");
    p.store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain)"
                       " VALUES(91,'track',21,'volume','real')");
    AutomationPoint point{};point.time=50000;point.value=-6;point.point_id=1;
    const auto automation=writeStream<AutomationPoint>(FourCC::Automation,{&point,1});
    check(p.store->putAutomationData(91,{},automation),"Bounce in Place fixture has track Volume automation");
    clip_edit::BounceOptions options;options.job.source={21,engine::OfflineTap::PreFader};
    options.job.beginSample=127;options.job.endSample=639;options.job.session={2,48000,64};
    options.job.encoding.format=audio::WavFormat::Float32;
    options.destination=p.options();options.destination.clipId=10;options.destination.mediaId=11;options.destination.at={1,1000000000};options.destination.warp=true;
    auto material=clip_edit::prepareBounce(*p.store,options);
    if(!material.edit.ok)std::printf("bounce: %s\n",material.edit.error.c_str());
    check(material.edit.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"bounce renders private WAL snapshot without changing the live project");
    const auto result=clip_edit::commitMaterial(*p.store,material);
    if(!result.ok)std::printf("bounce commit: %s\n",result.error.c_str());
    check(result.ok && db.execAndGet("SELECT src_len_frames FROM audio_clips WHERE clip_id=10").getInt64()==512 &&
          db.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=10").getInt()==0,"bounce publishes the exact render range with Warp off despite an import preference");
    const auto path=media::projectFolder(*p.store)/media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=11").getString());
    audio::WavReader wave(path);std::vector<float> samples(1024);const auto read=wave.read(samples.data(),512);
    bool exact=read==512;
    for(std::size_t i=0;i<samples.size();++i)exact=exact && samples[i]==static_cast<float>((i+254)%31)/64;
    check(exact,"bounce PCM matches the source range at its requested offset");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"bounce undo restores project before rendered clip");
    std::stop_source stop;stop.request_stop();render::Control control;control.stop=stop.get_token();
    auto cancelled=clip_edit::prepareBounce(*p.store,options,{},control);
    check(!cancelled.edit.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"cancelled bounce never commits a clip");
}
void bounceInPlaceAndStale() {
    Project p;auto imported=clip_edit::prepareImportAudio(*p.store,p.options(),48000);
    check(clip_edit::commitMaterial(*p.store,imported).ok,"Bounce in Place fixture source");
    p.store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain)"
                       " VALUES(91,'track',21,'volume','real')");
    AutomationPoint point{};point.time=50000;point.value=-6;point.point_id=1;
    const auto automation=writeStream<AutomationPoint>(FourCC::Automation,{&point,1});
    check(p.store->putAutomationData(91,{},automation),"Bounce in Place fixture has track Volume automation");
    clip_edit::BounceOptions options;options.job.source={21,engine::OfflineTap::PreFader};
    options.job.beginSample=127;options.job.endSample=639;options.job.session={2,48000,64};
    options.job.encoding.format=audio::WavFormat::Float32;
    options.destination=p.options();options.destination.clipId=8;options.destination.mediaId=11;options.destination.at={1,2645833};
    options.replace=clip_edit::RangeSelection{{21},{1,2645833},{1,13312500}};
    auto material=clip_edit::prepareBounce(*p.store,options);
    const auto result=clip_edit::commitMaterial(*p.store,material);
    if(!result.ok)std::printf("bounce in place: %s\n",result.error.c_str());
    check(material.edit.ok && result.ok && p.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==3,"Bounce in Place trims crossing material and reserves the caller's next clip ID");
    auto& db = p.store->db();
    check(result.ok &&
              db.execAndGet("SELECT src_len_frames FROM audio_clips WHERE clip_id=8").getInt64()==512 &&
              db.execAndGet("SELECT min(clip_id) FROM audio_clips WHERE clip_id NOT IN (7,8)").getInt64()==9 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=7").getInt()==1,
          "the supplied next ID belongs to the bounce and the crossing source uses two other IDs");
    check(p.store->getAutomationData(91,{})==automation,"Bounce in Place leaves the live Volume envelope byte-exact");
    check(History(*p.store).undo().ok && p.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==1,"Bounce in Place undo restores the source whole");
    options.replace.reset();options.destination.clipId=20;options.destination.mediaId=21;
    bool edited=false;render::Control control;
    control.progress=[&](render::JobId,std::uint64_t,std::uint64_t) {
        if(edited)return;
        edited=true;
        OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Changed during bounce"}};
        if(!OpJournal(*p.store).commit(rename).ok)throw std::runtime_error("concurrent bounce fixture edit");
    };
    auto stale=clip_edit::prepareBounce(*p.store,options,{},control);
    const auto refused=clip_edit::commitMaterial(*p.store,stale);
    check(edited && stale.edit.ok && !refused.ok && refused.stale &&
          p.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==1,"a project edit during render refuses its captured result before publication");
}

}
int main(){try{imports();refusalAndRollback();copyInNameCollision();nativePublicationLedger();externalCopyOwnership();retainedCopyOwnership();reuseHistoryOnlyMedia();batchImports();dropReplacesCovered();batchReplacement();dropsIgnoreSessionSlots();bounce();bounceInPlaceAndStale();}catch(const std::exception& e){check(false,e.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}

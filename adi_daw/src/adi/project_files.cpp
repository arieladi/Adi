// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/store.hpp"
#include "adi/check.hpp"
#include "adi/json_reader.hpp"
#include "adi/library_transfer.hpp"
#include "adi/project_backup.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/gesture_navigation_detail.hpp"
#include "adi/gesture_capture_detail.hpp"
#include "adi/applied_batches_detail.hpp"
#include "adi/ops.hpp"
#include "adi/history_content.hpp"
#include "adi/history_roots.hpp"
#include "adi/plugin_editor_save.hpp"
#include "adi/rack_auto_select.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/published_rollback.hpp"
#include "adi/media/owned_sample.hpp"
#include "adi/media/collect_export.hpp"
#include "adi/media/blake3.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <SQLiteCpp/Backup.h>
#include <sqlite3.h>
#include <utf8proc.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <limits>
#include <map>
#include <mutex>
#include <functional>
#include <set>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace adi {
namespace {
namespace fs=std::filesystem;
struct SaveCancelled {};
// The one refusal of an adoption after which the same save may simply be made again.
constexpr const char* kSourceChangedBeforeSwitch = "copy saved but the original project changed before switching";

constexpr auto kExportFileSaveRefusal = "Wait for the export to finish before saving or backing up this project.";
struct ProjectFileActivity {
    struct Entry {
        std::size_t saves = 0;
        bool exporting = false;
    };
    std::mutex mutex;
    std::map<media::FileIdentity, Entry> byFile;
};

ProjectFileActivity& projectFileActivity() {
    static ProjectFileActivity activity;
    return activity;
}

// Export excludes file saves on the same native file, including other Store
// connections. Saves can share admission, and hold it without holding the
// registry mutex across database or filesystem work.
class FileSaveAdmission {
public:
    explicit FileSaveAdmission(const std::shared_ptr<media::ProjectFileLease>& lease)
        : FileSaveAdmission(lease ? std::optional{lease->identity()} : std::nullopt) {}
    explicit FileSaveAdmission(std::optional<media::FileIdentity> identity) {
        if (!identity) return;
        auto& activity = projectFileActivity();
        std::lock_guard lock(activity.mutex);
        auto& entry = activity.byFile[*identity];
        if (entry.exporting) {
            admitted_ = false;
            return;
        }
        ++entry.saves;
        identity_ = identity;
    }
    FileSaveAdmission(const FileSaveAdmission&) = delete;
    FileSaveAdmission& operator=(const FileSaveAdmission&) = delete;
    ~FileSaveAdmission() {
        if (!identity_) return;
        auto& activity = projectFileActivity();
        std::lock_guard lock(activity.mutex);
        const auto entry = activity.byFile.find(*identity_);
        if (--entry->second.saves == 0) activity.byFile.erase(entry);
    }
    explicit operator bool() const noexcept { return admitted_; }

private:
    std::optional<media::FileIdentity> identity_;
    bool admitted_ = true;
};

void checkSaveCancellation(std::stop_token stop) {
    if (stop.stop_requested()) throw SaveCancelled{};
}

struct Stage {
    fs::path path;
    explicit Stage(const fs::path& parent) {
        static std::atomic<unsigned long long> serial{0};
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        for(unsigned attempt=0;attempt<128;++attempt) {
            const auto candidate=parent/(".adi-save-"+std::to_string(stamp)+"-"+std::to_string(serial.fetch_add(1)));
            std::error_code ec;
            if(fs::create_directory(candidate,ec)){path=candidate;return;}
            if(ec && ec!=std::errc::file_exists)throw fs::filesystem_error("create save stage",candidate,ec);
        }
        throw std::runtime_error("cannot reserve a save stage");
    }
    ~Stage(){std::error_code ec;fs::remove_all(path,ec);}
};
// A first save keeps paths within the project, but does not collect external
// samples. With an older, flat staging layout, audio/ may belong to many songs.
bool localPath(const fs::path& relative) {
    return !relative.empty() && !relative.is_absolute() && *relative.begin()!=".." && relative!=".";
}
std::string collectionNameKey(const fs::path& filename);
struct UntitledMedia {
    struct Reuse { media::FileRevision source, target; std::string hash; };
    struct Move {
        std::optional<media::FileIdentity> identity;
        fs::path destination;
        std::optional<Reuse> reused;
        std::string hash;
    };
    struct Publication {
        fs::path path;
        std::optional<media::FileIdentity> identity;
        std::string digest;
    };
    fs::path staged, canonicalSource, targetFolder;
    bool privateFolder;
    bool networkOnly = false;
    StoreFileCollision collision;
    const std::map<fs::path,media::FileIdentity>* previousFiles;
    // Only private relative paths can be retired. Transfers off a share are
    // indexed by digest and must never enter first-save cleanup.
    using SourceKey = std::variant<fs::path, std::string>;
    std::map<SourceKey,Move> sources;
    std::set<std::string> destinations;
    std::vector<fs::path> createdDirectories;
    std::vector<Publication> published;
    bool keepPublished=false;
    bool durable=true;

    UntitledMedia(fs::path stageFolder,fs::path source,fs::path target,bool ownsFolder,StoreFileCollision mode,
                  const std::map<fs::path,media::FileIdentity>* previous)
        :staged(std::move(stageFolder)),canonicalSource(std::move(source)),targetFolder(std::move(target)),
         privateFolder(ownsFolder),collision(mode),previousFiles(previous){}

    void makeDirectory(const fs::path& directory) {
        if(directory==targetFolder)return;
        makeDirectory(directory.parent_path());
        if(fs::create_directory(directory))createdDirectories.push_back(directory);
        else if(!fs::is_directory(fs::symlink_status(directory)))
            throw std::runtime_error("project media folder is not an ordinary directory");
    }
    std::optional<Reuse> reusable(const fs::path& source,const fs::path& target) const {
        std::error_code error;
        if(collision==StoreFileCollision::ShareLibraryMedia &&
           (!fs::is_directory(fs::symlink_status(target.parent_path())) ||
            !fs::is_regular_file(fs::symlink_status(target))))return {};
        const auto targetRevision=media::readFileRevision(target,error);
        if(!targetRevision)return {};
        if(collision!=StoreFileCollision::ShareLibraryMedia) {
            if(!previousFiles)return {};
            const auto previous=previousFiles->find(target);
            if(previous==previousFiles->end() || targetRevision->identity!=previous->second)return {};
        }
        const auto sourceRevision=media::readFileRevision(source,error);
        if(!sourceRevision || sourceRevision->size!=targetRevision->size)return {};
        const auto sourceHash=media::blake3FileNoBlock(source), targetHash=media::blake3FileNoBlock(target);
        if(!sourceHash || !targetHash || sourceHash.hex!=targetHash.hex ||
           media::readFileRevision(source,error)!=sourceRevision ||
           media::readFileRevision(target,error)!=targetRevision)return {};
        return Reuse{*sourceRevision,*targetRevision,sourceHash.hex};
    }
    Move& reserveDestination(const fs::path& relative,const fs::path& source,const SourceKey& sourceKey) {
        if(const auto found=sources.find(sourceKey);found!=sources.end())return found->second;
        auto candidate=relative;
        std::optional<Reuse> reused;
        if(collision!=StoreFileCollision::Fail){
            const auto exists=[](const fs::path& path){return fs::symlink_status(path).type()!=fs::file_type::not_found;};
            for(unsigned suffix=2;;++suffix){
                auto key=collectionNameKey(candidate);
                if(!destinations.contains(key) && !exists(staged/candidate)){
                    reused=reusable(source,targetFolder/candidate);
                    if(reused || !exists(targetFolder/candidate)){
                        destinations.insert(std::move(key));
                        break;
                    }
                }
                auto name=relative.stem();
                name+=fs::path(" ("+std::to_string(suffix)+")");
                name+=relative.extension();
                candidate=relative.parent_path()/name;
            }
        }
        return sources.emplace(sourceKey,Move{std::nullopt,std::move(candidate),std::move(reused),{}}).first->second;
    }
    void stage(const fs::path& source,Move& move) {
        if(move.identity)return;
        std::error_code identityError;
        const auto identity=media::readFileIdentity(source,identityError);
        if(!identity)throw fs::filesystem_error("identify project media",source,identityError);
        if(move.reused){
            if(media::readFileRevision(source,identityError)!=move.reused->source)
                throw std::runtime_error("project media changed during first-save retry");
            move.identity=move.reused->source.identity;
            move.hash=move.reused->hash;
            return;
        }
        const auto copy=staged/move.destination;
        fs::create_directories(copy.parent_path());
        fs::copy_file(source,copy);
        const auto originalHash=media::blake3FileNoBlock(source),copiedHash=media::blake3FileNoBlock(copy);
        if(!originalHash || !copiedHash || originalHash.hex!=copiedHash.hex ||
           media::readFileIdentity(source,identityError)!=identity)
            throw std::runtime_error("project media changed during first save: "+media::pathUtf8(source));
        move.identity=identity;
        move.hash=originalHash.hex;
    }
    bool relocate(Payload& paths,const fs::path& oldFolder,const fs::path& primary) {
        const auto relative=primary.lexically_relative(oldFolder);
        if(!localPath(relative))return false;
        if(!privateFolder && *relative.begin()!="audio" && *relative.begin()!="Samples")return false;
        // Compare with the physical source folder so a Windows short or differently cased
        // parent name is not mistaken for a file or directory linked outside the project.
        const auto resolved=fs::weakly_canonical(primary);
        if(resolved!=(canonicalSource/relative).lexically_normal())return false;
        const auto status=fs::symlink_status(primary);
        if(!fs::is_regular_file(status) && status.type()!=fs::file_type::not_found)
            throw std::runtime_error("project media is not an ordinary file: "+media::pathUtf8(primary));
        auto& move=reserveDestination(relative,primary,relative);
        if(fs::is_regular_file(status))stage(primary,move);
        paths["rel_path"]=media::pathUtf8(move.destination);
        paths["abs_path_hint"]=nullptr;
        return true;
    }
    void publish() {
        for(const auto& [relative,move]:sources) {
            (void)relative;
            if(!move.identity)continue;
            const auto destination=targetFolder/move.destination;
            if(move.reused){
                std::error_code error;
                if(media::readFileRevision(destination,error)!=move.reused->target)
                    throw std::runtime_error("previously saved project media changed during retry");
                continue;
            }
            makeDirectory(destination.parent_path());
            published.push_back({destination,{},{}});
            media::PublishHooks hooks;
            hooks.digest=move.hash;
            const auto result=media::publishFile(staged/move.destination,destination,hooks);
            if(result.status!=media::PublishStatus::published){
                published.pop_back();
                throw std::runtime_error("publish project media: "+result.error);
            }
            published.back().identity=result.identity;
            published.back().digest=result.digest;
            durable=durable && result.durabilityConfirmed;
        }
        for (const auto &directory : createdDirectories)
            if (media::syncPublishedDirectory(directory.parent_path()))
                durable = false;
    }
    ~UntitledMedia(){
        // This save owns the paths it published and the directories it
        // created. Exclude a file that has been replaced in the meantime.
        if(keepPublished)return;
        for(const auto& file:published) {
#if defined(_WIN32)
            if(file.identity)(void)media::removePublishedFile(file.path,*file.identity);
#else
            if(file.identity && !file.digest.empty())
                (void)media::removePublishedFile(file.path,*file.identity,file.digest);
#endif
        }
        for(auto at=createdDirectories.rbegin();at!=createdDirectories.rend();++at){
            std::error_code ec;
            fs::remove(*at,ec);
        }
    }
};
struct BackupRecoveryContext {
    std::string sourceFolder;
    fs::path projectFolder;
};
// Relocation changes path representation, not the media's hash/identity. Apply
// the same transform to captured import/relink payloads on every history branch.
// A file that is there with other content (another program changed it) keeps its
// place and its stored hash, and goes into `changed`; the save names it (SC-678).
using HashCache = std::map<fs::path, media::HashResult>;
bool rebasePaths(Payload& paths,const fs::path& oldFolder,const fs::path& newFolder,
                 const std::string& original,const std::string& expectedHash,
                 UntitledMedia* untitled,std::set<std::string>* changed,
                 const BackupRecoveryContext* recovery,HashCache& hashCache,
                 bool verifyLocalHash, std::stop_token stop) {
    auto before=paths;
    // A copy beside the song moves nothing. It keeps its paths verbatim, and only gathers changed files.
    const bool sameFolder = oldFolder==newFolder;
    const bool oldIsNetwork = media::isProjectNetworkLocation(oldFolder);
    fs::path primary;
    bool relIsExternal = false;
    bool mismatched = false;
    fs::path changedFile;
    std::error_code ec;
    const auto matchesHash = [&](const fs::path& file) {
        auto [it, inserted] = hashCache.try_emplace(file);
        if (inserted) it->second = media::blake3File(file, stop);
        checkSaveCancellation(stop);
        return it->second && it->second.hex == expectedHash;
    };
    // A path the song may not follow is never touched. It stops a move, and is passed over where nothing moves.
    const auto mayFollow = [&](const fs::path& file, const std::string& raw, bool valid, const char* invalid) {
        std::string pathErr = invalid;
        if(valid && media::pathAllowedFromProject(oldFolder, file, raw, pathErr)) return true;
        if(!sameFolder) throw std::runtime_error(pathErr);
        return false;
    };
    if(!paths.at("rel_path").is_null()) {
        const auto relRaw=paths.at("rel_path").get<std::string>();
        const auto relative=media::pathFromUtf8(relRaw);
        const bool valid = !media::isDevicePath(relRaw) && !media::isDriveRelativePath(relRaw) &&
                           (relRaw.empty() || relRaw[0] != '\\' || media::isUncPath(relRaw));
        relIsExternal = media::isUncPath(relRaw) ||
                        media::isAbsolutePathText(relRaw, relative) ||
                        media::hasParentComponent(relRaw);
        const auto relCand = media::isAbsolutePathText(relRaw, relative)
                                 ? relative
                                 : (oldFolder / relative).lexically_normal();
        if(!mayFollow(relCand, relRaw, valid, "media rel_path is invalid")) {
            // Passed over: only a save beside the song comes here.
        } else if(!relIsExternal && !oldIsNetwork) {
            primary = relCand;
            if (verifyLocalHash && changed && fs::is_regular_file(relCand, ec) && !matchesHash(relCand))
                changed->insert(media::pathUtf8(relCand));
        } else if(fs::exists(relCand, ec) && !ec) {
            if(matchesHash(relCand)) primary = relCand;
            else { mismatched = true; changedFile = relCand; }
        }
    }
    fs::path safeBasename;
    if(!original.empty()) {
        const auto base = media::pathFromUtf8(original).filename();
        const auto baseRaw = base.empty() ? std::string{} : media::pathUtf8(base);
        if(!base.empty() && base != "." && base != ".." &&
           baseRaw.find_first_of("/\\") == std::string::npos)
            safeBasename = base;
    }
    // Keep the old implicit audio/ fallback when it is the first existing
    // candidate. External, legacy "..", and network paths require hash verification.
    if(primary.empty() || !fs::exists(primary,ec)) {
        if(!safeBasename.empty()) {
            const auto fallback=oldFolder/"audio"/safeBasename;
            if(fs::exists(fallback,ec) && !ec) {
                if(!verifyLocalHash && !relIsExternal && !oldIsNetwork && !mismatched) primary=fallback;
                else if(matchesHash(fallback)) primary=fallback;
                else { mismatched = true; if(changedFile.empty()) changedFile = fallback; }
            }
        }
        if(!paths.at("abs_path_hint").is_null()) {
            const auto hintRaw=paths.at("abs_path_hint").get<std::string>();
            if(recovery && !recovery->sourceFolder.empty() && (primary.empty() || !fs::exists(primary,ec))) {
                std::string prefix = recovery->sourceFolder;
                if(!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
                if(hintRaw.size() > prefix.size() && hintRaw.compare(0, prefix.size(), prefix) == 0) {
                    const auto relText = hintRaw.substr(prefix.size());
                    const auto relPath = media::pathFromUtf8(relText);
                    if(localPath(relPath) && !media::isDevicePath(relText) &&
                       !media::isDriveRelativePath(relText) && !media::isUncPath(relText) &&
                       !media::hasParentComponent(relText)) {
                        const auto relocated = (recovery->projectFolder / relPath).lexically_normal();
                        std::string relocatedErr;
                        if(media::pathAllowedFromProject(recovery->projectFolder, relocated, relText, relocatedErr) &&
                           fs::is_regular_file(relocated, ec) && !ec) {
                            if(matchesHash(relocated)) primary = relocated;
                            else { mismatched = true; if(changedFile.empty()) changedFile = relocated; }
                        }
                    }
                }
            }
            if(primary.empty() || !fs::exists(primary,ec)) {
                const auto hint=media::pathFromUtf8(hintRaw);
                const bool valid = !media::isDevicePath(hintRaw) && !media::isDriveRelativePath(hintRaw) &&
                                   media::isAbsolutePathText(hintRaw, hint);
                if(mayFollow(hint, hintRaw, valid, "media abs_path_hint is invalid")) {
                    if(fs::exists(hint,ec) && !ec) {
                        if(matchesHash(hint)) primary=hint;
                        else { mismatched = true; if(changedFile.empty()) changedFile = hint; }
                    } else if(!ec && primary.empty() && !mismatched) {
                        primary=hint;
                    }
                }
            }
        }
        if(primary.empty() && mismatched) {
            primary = changedFile;
            if(changed) changed->insert(media::pathUtf8(changedFile));
        }
        if(primary.empty() && !safeBasename.empty())primary=oldFolder/"audio"/safeBasename;
    }
    if(sameFolder)return false;
    if(!primary.empty()) {
        const auto primaryRaw = media::pathUtf8(primary);
        if(!media::isAbsolutePathText(primaryRaw, primary))throw std::runtime_error("media path hint is not absolute");
        // The destination must not gain access to a share merely by opening
        // the copy. Capture the bytes while the source still authorizes them.
        std::string pathError;
        if(untitled && oldIsNetwork && !media::pathAllowedFromProject(newFolder,primary,primaryRaw,pathError) &&
           fs::is_regular_file(primary, ec) && !ec && matchesHash(primary)) {
            const auto physicalSource = fs::canonical(primary);
            const auto action = media::networkMediaAction(oldFolder, untitled->canonicalSource, physicalSource, newFolder);
            if (action == media::NetworkMediaAction::Refuse)
                throw std::runtime_error("network media path is outside the project share");
            if (action == media::NetworkMediaAction::Copy) {
                if(!fs::is_regular_file(fs::symlink_status(physicalSource)))
                    throw std::runtime_error("project media is not a regular file");
                const auto leaf = media::detail::portableFilename(original, "Sample-" + expectedHash.substr(0,8) + ".bin");
                auto& move = untitled->reserveDestination(fs::path("audio") / media::pathFromUtf8(leaf),
                                                           physicalSource, expectedHash);
                untitled->stage(physicalSource,move);
                if(move.hash != expectedHash) throw std::runtime_error("project media changed while saving: " + original);
                paths["rel_path"] = media::pathUtf8(move.destination);
                paths["abs_path_hint"] = nullptr;
                return paths != before;
            }
        }
        if(untitled && !untitled->networkOnly && untitled->relocate(paths,oldFolder,primary))return paths!=before;
#ifdef _WIN32
        // On Windows one folder has several spellings: a short (8.3) name, another case. primary is built
        // from the old folder as it was given and newFolder comes from the staged copy, and the two may
        // spell a shared parent differently, as under a runner's temporary folder. Compared as text they
        // then share no parent and the stored path climbs out through the alias. Compare physical paths.
        std::error_code aliasError,folderError;
        const auto physical=fs::weakly_canonical(primary,aliasError);
        const auto physicalFolder=fs::weakly_canonical(newFolder,folderError);
        const auto canonicalPrimary=aliasError?primary:physical;
        const auto relative=canonicalPrimary.lexically_relative(folderError?newFolder:physicalFolder);
#else
        std::error_code aliasError;
        const auto physical=fs::weakly_canonical(primary,aliasError);
        const auto canonicalPrimary=aliasError?primary:physical;
        const auto relative=primary.lexically_relative(newFolder);
#endif
        const auto relText=relative.empty()?std::string{}:media::pathUtf8(relative);
        if(!relText.empty() && !relative.is_absolute() && !media::hasParentComponent(relText)) {
            paths["rel_path"]=relText;
            if(recovery) paths["abs_path_hint"]=nullptr;
        } else {
            paths["rel_path"]=nullptr;
            paths["abs_path_hint"]=media::pathUtf8(canonicalPrimary);
        }
    }
    return paths!=before;
}
using PathTransform=std::function<bool(Payload&,const std::string&,const std::string&)>;
// Visit both sides of every captured media op, even on inactive branches.
// Callers own the SQL transaction when writing; a read-only pass gathers files.
// With skipUnreadable, a captured entry that cannot be read is passed over.
void visitPaths(SQLite::Database& db,const PathTransform& transform,bool write,std::stop_token stop = {},
                bool skipUnreadable = false, bool includeHistory = true) {
    const auto attempt=[skipUnreadable](const auto& step) {
        try { step(); }
        catch(const std::exception&) { if(!skipUnreadable)throw; }
    };
    {
        SQLite::Statement rows(db,"SELECT id,rel_path,abs_path_hint,orig_name,hash_blake3,missing FROM media_files WHERE embedded=0");
        SQLite::Statement update(db,"UPDATE media_files SET rel_path=?,abs_path_hint=?,missing=? WHERE id=?");
        while(rows.executeStep()) {
            checkSaveCancellation(stop);
            Payload paths={{"rel_path",rows.getColumn(1).isNull()?Payload(nullptr):Payload(rows.getColumn(1).getString())},
                {"abs_path_hint",rows.getColumn(2).isNull()?Payload(nullptr):Payload(rows.getColumn(2).getString())},
                {"missing",rows.getColumn(5).getInt64()}};
            if(!transform(paths,rows.getColumn(3).getString(),rows.getColumn(4).getString()) || !write)continue;
            update.reset();
            if(paths["rel_path"].is_null())update.bind(1);else update.bind(1,paths["rel_path"].get<std::string>());
            if(paths["abs_path_hint"].is_null())update.bind(2);else update.bind(2,paths["abs_path_hint"].get<std::string>());
            update.bind(3,paths["missing"].get<std::int64_t>());
            update.bind(4,rows.getColumn(0).getInt64());update.exec();
        }
    }
    if (!includeHistory) return;
    attempt([&]{history_detail::visitCheckpointState(db,[&](Payload& state){
        checkSaveCancellation(stop);
        bool changed=false;
        for(auto& table:state.at("tables")){
            if(table.at("name")!="media_files")continue;
            const auto names=table.at("columns").get<std::vector<std::string>>();
            std::map<std::string,std::size_t> columns;for(std::size_t i=0;i<names.size();++i)columns.emplace(names[i],i);
            for(auto& row:table.at("rows")){
                checkSaveCancellation(stop);
                const auto value=[&](const char* name)->Payload&{return row.at(columns.at(name)).at(1);};
                if(value("embedded")!=0)continue;
                Payload paths={{"rel_path",value("rel_path")},{"abs_path_hint",value("abs_path_hint")},{"missing",value("missing")}};
                if(!transform(paths,value("orig_name").get<std::string>(),value("hash_blake3").get<std::string>()))continue;
                changed=true;
                if(write)for(const auto* field:{"rel_path","abs_path_hint","missing"}){
                    const auto& cell=paths.at(field);const char* type=cell.is_null()?"null":cell.is_string()?"text":"int";
                    row.at(columns.at(field))=Payload::array({type,cell});
                }
            }
        }
        return changed;
    },write);});
    SQLite::Statement rows(db,"SELECT seq,payload,inverse FROM ops WHERE op_type IN ('media.import','media.unlink','media.relink')");
    while(rows.executeStep()) {
        checkSaveCancellation(stop);
        for(int column=1;column<=2;++column)attempt([&]{
            const auto bytes=rows.getColumn(column);
            if(bytes.isNull())return;
            std::string error;
            auto captured=decodeFromLog({static_cast<const std::byte*>(bytes.getBlob()),static_cast<std::size_t>(bytes.getBytes())},error);
            if(!captured)throw std::runtime_error("cannot relocate captured media history: "+error);
            bool changed=false;
            if(captured->is_object() && captured->contains("row")) {
                auto& row=captured->at("row");
                changed=transform(row,row.at("orig_name").get<std::string>(),row.at("hash_blake3").get<std::string>());
            }else if(captured->is_object() && captured->contains("paths"))
                changed=transform(captured->at("paths"),{},captured->at("hash").get<std::string>());
            if(!changed || !write)return;
            const auto encoded=encodePayload(*captured);
            SQLite::Statement update(db,column==1?"UPDATE ops SET payload=? WHERE seq=?":"UPDATE ops SET inverse=? WHERE seq=?");
            if(encoded.size()>static_cast<std::size_t>(std::numeric_limits<int>::max()))throw std::runtime_error("captured media history too large");
            update.bind(1,encoded.data(),static_cast<int>(encoded.size()));update.bind(2,rows.getColumn(0).getInt64());update.exec();
        });
    }
}
// With two recorded locations, use playback's checked search order. A
// missing or stale relative file can leave the song using the outside hint.
void noteInPlace(std::set<std::string>& files, const fs::path& folder, const Payload& paths,
                 const std::string& original, const std::string& hash) {
    const auto& relative = paths.at("rel_path");
    const auto& hint = paths.at("abs_path_hint");
    const bool hasRelative = relative.is_string() && !relative.get_ref<const std::string&>().empty();
    const bool hasHint = hint.is_string() && !hint.get_ref<const std::string&>().empty();
    if (!hasRelative && !hasHint) return;
    const auto& raw = (hasRelative ? relative : hint).get_ref<const std::string&>();
    const auto path = media::pathFromUtf8(raw);
    if (media::isAbsolutePathText(raw, path) || media::hasParentComponent(raw) || media::isDevicePath(raw) ||
        media::isDriveRelativePath(raw) || media::isUncPath(raw)) {
        files.insert(raw);
        return;
    }
    std::error_code folderEc;
    const auto base = fs::weakly_canonical(folder, folderEc);
    const auto& canonicalFolder = folderEc ? folder : base;
    std::string error;
    if (hasRelative && hasHint) {
        const auto fallback = media::pathFromUtf8(hint.get_ref<const std::string&>());
        const auto resolved = media::resolveMedia(folder, path, fallback, original, hash, error, {});
        std::error_code resolvedEc;
        const auto physicalResolved = resolved.empty() ? fs::path{} : fs::weakly_canonical(resolved, resolvedEc);
        const auto& checkedResolved = (resolved.empty() || resolvedEc) ? resolved : physicalResolved;
        if (checkedResolved.empty() || !localPath(checkedResolved.lexically_relative(canonicalFolder))) {
            files.insert(media::pathUtf8(fallback));
            return;
        }
    }
    if (!media::pathAllowedFromProject(folder, folder / path, raw, error)) {
        files.insert(raw);
        return;
    }
    std::error_code ec;
    const auto physical = fs::weakly_canonical(folder / path, ec);
    if (!ec && !localPath(physical.lexically_relative(canonicalFolder))) files.insert(raw);
}
// The changed files it kept, by path.
std::set<std::string> rebaseHistory(SQLite::Database& db,const fs::path& oldFolder,const fs::path& newFolder,
                                    UntitledMedia* untitled, std::stop_token stop, std::set<std::string>& outside,
                                    const BackupRecoveryContext* recovery=nullptr, bool verifyLocalHash=true) {
    std::set<std::string> changed;
    HashCache hashCache;
    // One folder can have two spellings (another case, a short name). It is still the song's own.
    std::error_code ignored;
    const bool write = oldFolder != newFolder && !fs::equivalent(oldFolder,newFolder,ignored);
    std::optional<SQLite::Transaction> transaction;
    if (write) transaction.emplace(db);
    visitPaths(db,[&](Payload& paths,const std::string& original,const std::string& hash){
        if (write) {
            const bool rebased = rebasePaths(paths,oldFolder,newFolder,original,hash,untitled,&changed,
                                             recovery,hashCache,verifyLocalHash,stop);
            noteInPlace(outside, newFolder, paths, original, hash);
            return rebased;
        }
        // Nothing moves here, so a row that cannot be looked at must not stop the save.
        try {
            noteInPlace(outside, oldFolder, paths, original, hash);
            (void)rebasePaths(paths,oldFolder,oldFolder,original,hash,nullptr,&changed,
                              nullptr,hashCache,verifyLocalHash,stop);
        }
        catch(const std::exception&) {}
        return false;
    },write,stop,!write);
    if (transaction) transaction->commit();
    return changed;
}
// Only the private stage is writable here. A shared project is a new identity
// so it cannot pick up this computer's existing project/server authorization.
Payload prepareSharedCopy(SQLite::Database& db, StoreCopyPolicy policy, std::stop_token stop) {
    const auto version = db.execAndGet("PRAGMA user_version").getInt();
    if (version / 1000 != kSchemaMajor || version > kUserVersion)
        throw std::runtime_error("this project format is too new to share safely");
    if (version < kUserVersion) {
        std::string error;
        if (!migrateToCurrent(db, version % 1000, error))
            throw std::runtime_error("cannot upgrade the shared copy: " + error);
    }
    db.exec("PRAGMA foreign_keys=ON; PRAGMA secure_delete=ON");
    SQLite::Transaction transaction(db);
    db.exec("INSERT INTO adi_meta(key,value) VALUES('project_uuid',lower(hex(randomblob(16)))) "
            "ON CONFLICT(key) DO UPDATE SET value=excluded.value;"
            "DELETE FROM session_lock;"
            "DELETE FROM adi_meta WHERE key IN ('history.undo.collaboration','history.undo.uploaded_through','untitled.saved_in_place');"
            "UPDATE remote_hosts SET enabled=0 WHERE enabled<>0;");
    Payload reportedLatency;
    if (policy == StoreCopyPolicy::projectTemplate) {
        if (!db.execAndGet("SELECT EXISTS(SELECT 1 FROM project WHERE id=1)").getInt())
            throw std::runtime_error("template requires project state");
        db.exec("INSERT INTO adi_meta(key,value) VALUES('project_template','1') "
                "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    }
    if (policy == StoreCopyPolicy::share || policy == StoreCopyPolicy::projectTemplate) {
        plugin_editor_save::materializeShared(db);
        // A measurement tied to the exact captured state still describes the
        // shared project. The fresh Undo baseline gives that state a new head.
        {
            SQLite::Statement measured(db,
                "SELECT s.value,b.head_seq FROM session_state s,op_branches b "
                "WHERE s.key='devices.reported_latency' AND b.is_current=1");
            if (measured.executeStep()) {
                auto report = json_reader::parseOrDiscard(measured.getColumn(0).getString());
                const auto head = measured.getColumn(1);
                const auto sourceHead = head.isNull() ? Payload(nullptr) : Payload(head.getInt64());
                if (report.contains("version") && report["version"] == 1 &&
                    report.contains("history_head") && report["history_head"] == sourceHead)
                    reportedLatency = std::move(report);
            }
        }
        db.exec("DELETE FROM session_state WHERE key='devices.reported_latency';"
                "DELETE FROM adi_meta WHERE key GLOB 'history.daily.*';"
                "DELETE FROM adi_meta WHERE key GLOB 'history.kept_redo.*';"
                "DELETE FROM adi_meta WHERE key GLOB 'history.pending_redo.*';"
                "DELETE FROM adi_meta WHERE key GLOB 'history.dropped_branch.*' OR key GLOB 'history.undo.boundary.*';"
                "DELETE FROM history_origin_root; DELETE FROM history_roots;"
                "DELETE FROM history_checkpoint_content; DELETE FROM history_checkpoint;"
                "DELETE FROM history_state_manifests; DELETE FROM history_state_rows;"
                "DELETE FROM history_snapshots; DELETE FROM op_branches;"
                "DELETE FROM ops; DELETE FROM op_clients;"
                "DELETE FROM sqlite_sequence WHERE name='ops';"
                "INSERT INTO op_branches VALUES(1,'main',NULL,0,1,'system');"
                "DELETE FROM state_blobs WHERE NOT EXISTS "
                "(SELECT 1 FROM plugin_state WHERE state_hash=state_blobs.hash_blake3);");
    } else {
        // An agent's supplied operation label can repeat the request. Keep the
        // operation and semantic tags, and give the entry a generic Undo label.
        db.exec("UPDATE ops SET label='Agent edit', actor_detail='' WHERE actor='agent' "
                "OR txn_id IN(SELECT txn_id FROM agent_requests);");
        history_detail::visitCheckpointState(db, [stop](Payload& state) {
            checkSaveCancellation(stop);
            for (auto& table : state.at("tables")) {
                if (table.at("name") != "remote_hosts") continue;
                const auto& columns = table.at("columns");
                const auto enabled = std::find(columns.begin(), columns.end(), "enabled");
                if (enabled == columns.end()) break;
                const auto index = static_cast<std::size_t>(std::distance(columns.begin(), enabled));
                bool edited = false;
                for (auto& row : table.at("rows")) {
                    checkSaveCancellation(stop);
                    auto& value = row.at(index).at(1);
                    if (value == 0) continue;
                    value = 0;
                    edited = true;
                }
                return edited;
            }
            return false;
        }, true);
        history_detail::pruneCheckpointContent(db, [stop] { checkSaveCancellation(stop); });
    }
    db.exec("DELETE FROM agent_requests");
    transaction.commit();
    return reportedLatency;
}
std::error_code projectDestinationReady(const fs::path& target) {
    // A closed backup must never inherit another database's WAL or rollback
    // journal. Do not checkpoint/delete someone else's recovery material.
    for(const auto* suffix:{"-wal","-shm","-journal"}){
        auto sidecar=target;sidecar+=suffix;std::error_code error;
        const auto status=fs::symlink_status(sidecar,error);
        if(error==std::errc::no_such_file_or_directory)continue;
        if(error)return error;
        if(status.type()!=fs::file_type::not_found)return std::make_error_code(std::errc::device_or_resource_busy);
    }
    return {};
}
bool validCollision(StoreFileCollision collision) noexcept {
    return collision==StoreFileCollision::Fail || collision==StoreFileCollision::ReplaceConfirmed ||
           collision==StoreFileCollision::ShareLibraryMedia;
}
fs::path saveDestination(const fs::path& output, const std::shared_ptr<media::ProjectFileLease>& source,
                         StoreFileCollision collision) {
    if (!validCollision(collision)) throw std::runtime_error("unknown save collision mode");
    const auto target = fs::absolute(output).lexically_normal();
    if (!fs::is_directory(target.parent_path())) throw std::runtime_error("output directory does not exist");
    if (source) {
        std::error_code error;
        if (fs::equivalent(source->path(), target, error) || fs::weakly_canonical(source->path()) == fs::weakly_canonical(target))
            throw std::runtime_error("destination is the active project");
    }
    const auto status = fs::symlink_status(target);
    if (collision != StoreFileCollision::ReplaceConfirmed && status.type() != fs::file_type::not_found)
        throw std::runtime_error("output already exists");
    if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status))
        throw std::runtime_error("destination is not a regular file");
    if (projectDestinationReady(target)) throw std::runtime_error("destination is open or has unrecovered SQLite sidecars");
    return target;
}

bool pathHasIdentity(const fs::path& path, const media::FileIdentity& expected) noexcept {
    std::error_code error;
    return media::readFileIdentity(path, error) == expected;
}
std::string joinedWarning(std::string first,const std::string& next) {
    if(next.empty())return first;
    if(!first.empty())first+="; ";
    first+=next;return first;
}
std::string collectionNameKey(const fs::path& filename) {
    const auto name = media::pathUtf8(filename);
    // Reserve aliases too, so a collected ZIP can be unpacked on a platform
    // that folds case or normalizes filenames. Keep the original spelling.
    utf8proc_uint8_t* data = nullptr;
    const auto flags = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD);
    const auto size = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(name.data()),
                                  static_cast<utf8proc_ssize_t>(name.size()), &data, flags);
    const std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> owned(data, &std::free);
    return size < 0 ? name : std::string(reinterpret_cast<const char*>(data), static_cast<std::size_t>(size));
}
using CollectionNames = std::map<std::string, fs::path>;
fs::path publishCollectedMedia(const fs::path& directory, const fs::path& stage, const fs::path& source,
                               const std::string& original, const std::string& hash,
                               CollectionNames& names, media::detail::PublishedRollback& owned) {
    auto fallbackExtension = media::pathUtf8(source.extension());
    if (fallbackExtension.empty() || fallbackExtension.size() > 16 ||
        fallbackExtension.find_first_not_of(".abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos)
        fallbackExtension = ".bin";
    const auto name = media::detail::portableFilename(original, "Sample-" + hash.substr(0, 8) + fallbackExtension);
    const auto filename = media::pathFromUtf8(name);
    const auto stem = media::pathUtf8(filename.stem());
    const auto extension = media::pathUtf8(filename.extension());
    const auto matches = [&](const fs::path& target) {
        if (!fs::is_regular_file(fs::symlink_status(target))) return false;
        const auto actual = media::blake3File(target);
        return actual && actual.hex == hash;
    };
    const auto staged = stage / hash;
    for (unsigned number = 1; number <= 10000; ++number) {
        const auto leaf = number == 1 ? filename
            : media::pathFromUtf8(stem + " (" + std::to_string(number) + ")" + extension);
        const auto key = collectionNameKey(leaf);
        if (const auto occupied = names.find(key); occupied != names.end()) {
            if (!occupied->second.empty() && matches(occupied->second))
                return occupied->second;
            continue;
        }
        const auto target = directory / leaf;
        if (fs::symlink_status(target).type() != fs::file_type::not_found) {
            names.emplace(key, target);
            if (matches(target)) return target;
            continue;
        }
        if (!fs::exists(staged)) {
            fs::copy_file(source, staged);
            if (!matches(staged)) throw std::runtime_error("hash mismatch or unreadable media: " + media::pathUtf8(source));
        }
        owned.files.push_back({target, {}, {}});
        media::PublishHooks hooks;
        hooks.digest = hash;
        const auto result = media::publishFile(staged, target, hooks, media::PublishPolicy::VerifiedCopyFallback);
        if (result.status == media::PublishStatus::published) {
            owned.files.back().identity = result.identity;
            owned.files.back().digest = result.digest;
            names.emplace(key, target);
            return target;
        }
        owned.files.pop_back();
        if (result.status != media::PublishStatus::exists) throw std::runtime_error("publish media: " + result.error);
        names.emplace(key, target);
        if (matches(target)) {
            fs::remove(staged);
            return target;
        }
    }
    throw std::runtime_error("too many filename collisions for " + original);
}
}
std::vector<std::string> mediaUsedInPlace(const Store& store, bool includeHistory) {
    const auto folder = media::projectFolder(store);
    std::set<std::string> names;
    visitPaths(const_cast<SQLite::Database&>(store.db()), [&](Payload& paths, const std::string& original, const std::string& hash) {
        noteInPlace(names, folder, paths, original, hash);
        return false;
    }, false, {}, false, includeHistory);
    return {names.begin(), names.end()};
}
struct Store::CopyState : StoreFileResult {
    struct OriginalMedia {
        media::FileIdentity identity;
        std::string digest;
    };
    std::optional<media::FileIdentity> identity;
    std::string digest;
    std::map<fs::path,OriginalMedia> originalMedia;
    // Owned media that a later attempt can reuse while this copy remains playable.
    std::map<fs::path,media::FileIdentity> publishedMedia;
    bool durable=false;
    bool flushUnsupported=false; // not durable only because the volume cannot flush
    bool diskFull=false; // failed, or not durable, because the disk or the quota is full
    CopyState(bool value,std::string why={},std::string note={},std::optional<media::FileIdentity> file={})
        :StoreFileResult{value,std::move(why),std::move(note)},identity(file){}
};

namespace {
using ProjectRevision = std::pair<std::int64_t, std::int64_t>;
ProjectRevision readRevision(SQLite::Database &db) {
    return {db.execAndGet("SELECT COALESCE(MAX(seq),0) FROM ops").getInt64(),
            db.execAndGet("SELECT COALESCE(head_seq,0) FROM op_branches WHERE is_current=1").getInt64()};
}
}

bool discardUntouchedProject(const fs::path& path, const media::FileIdentity& expected) {
    std::error_code error;
    const auto lease = media::ProjectFileLease::openExclusive(path, error);
    if (!lease || lease->identity() != expected)
        return false;
    try {
        // A clean Store close folds its owned WAL. Any surviving sidecar may contain someone
        // else's recovery data, so keep the entire set without even opening SQLite on it.
        if (projectDestinationReady(lease->path()))
            return false;
        const auto revision = media::readFileRevision(lease->path(), error);
        if (!revision || revision->identity != expected)
            return false;
        {
            // An edit followed by Undo still leaves an op. Performance-only gestures do not count.
            SQLite::Database db(media::pathUtf8(lease->path()), SQLite::OPEN_READONLY);
            detail::hardenProjectDatabase(db);
            // A template starts with a synthetic history origin to hold its captured state.
            std::string predicate = "o.tags <> 'ephemeral'";
            if (db.tableExists("history_origin_root"))
                predicate += " AND NOT (o.tags='history-root' AND o.op_type='history.root' AND o.ts_utc=0 AND "
                             "o.actor_detail='stored baseline' AND "
                             "EXISTS(SELECT 1 FROM history_origin_root r WHERE r.root_seq=o.seq))";
            if (db.execAndGet("SELECT EXISTS(SELECT 1 FROM ops o WHERE " + predicate + ") OR "
                              "EXISTS(SELECT 1 FROM history_snapshots WHERE auto = 0) OR "
                              "EXISTS(SELECT 1 FROM adi_meta WHERE key = 'untitled.saved_in_place')").getInt() != 0)
                return false;
        }
        return lease->removeExclusive(*revision, error, [&] { return projectDestinationReady(lease->path()); });
    } catch (const SQLite::Exception&) {
        return false;
    }
}

namespace {
struct BackupImageStamp {
    std::string sourceName;
    std::int64_t utcMicros = 0;
    std::optional<unsigned> collisionIndex;
    std::optional<std::int64_t> editSequence{};
    std::string sourceFolder;
};
}

struct StoreFileSave::Data {
    StoreSaveKind kind = StoreSaveKind::copy;
    StoreFileCollision collision = StoreFileCollision::Fail;
    StoreCopyPolicy copyPolicy = StoreCopyPolicy::share;
    fs::path sourcePath, sourceFolder, target;
    std::shared_ptr<media::ProjectFileLease> sourceLease;
    media::FileIdentity sourceIdentity;
    std::optional<media::FileIdentity> expectedTarget;
    int major = 0;
    AppliedSource owner;
    std::uint64_t sequence = 0;
    ProjectRevision sourceRevision;
    gesture::detail::StoreWriteStamp stamp{};
    std::unique_ptr<SQLite::Database> reader;
    std::optional<BackupImageStamp> backup;
    std::optional<Store::CopyState> copy;
    std::shared_ptr<const plugin_editor_save::Image> openEditors;
    std::shared_ptr<const RackAutoSelect> rackAutoSelect;
    bool recoveringBackup = false;
    bool upgradeCopy = false; // Save As of a song that opened without its upgrade
    std::unique_ptr<Store> retired;
    bool cancelled = false;
    bool sourceChanged = false;
    bool retryClaimed = false;
    std::optional<Store::CopyState> previousCopy;
    std::optional<media::FileRevision> retryTargetRevision;
};

StoreFileSave::StoreFileSave() = default;
StoreFileSave::~StoreFileSave() = default;
StoreFileSave::StoreFileSave(StoreFileSave&&) noexcept = default;
StoreFileSave& StoreFileSave::operator=(StoreFileSave&&) noexcept = default;

bool Store::beginFileExport() {
    if (!fileLease_ || exportInProgress_) return false;
    auto& activity = projectFileActivity();
    std::lock_guard lock(activity.mutex);
    const bool inserted = activity.byFile.try_emplace(fileLease_->identity(), ProjectFileActivity::Entry{0, true}).second;
    exportInProgress_ = inserted;
    return inserted;
}

void Store::endFileExport() noexcept {
    if (!exportInProgress_) return;
    auto& activity = projectFileActivity();
    std::lock_guard lock(activity.mutex);
    activity.byFile.erase(fileLease_->identity());
    exportInProgress_ = false;
}

StoreFileResult Store::prepareFileSave(const fs::path& output, StoreSaveKind kind, StoreFileSave& job,
                                       StoreFileCollision collision, const media::FileIdentity* expectedTarget,
                                       StoreCopyPolicy copyPolicy,
                                       std::shared_ptr<const plugin_editor_save::Image> openEditors,
                                       const StoreFileSave* previousAttempt,
                                       std::shared_ptr<const RackAutoSelect> rackAutoSelect) {
    if (audio::onAudioThread) return {false, {}, {}};
    if (job.data_) return {false, "save job was already prepared", {}};
    if (closed_ || !db_) return {false, "project is closed", {}};
    try {
        const FileSaveAdmission admission(fileLease_);
        if (!admission) return {false, kExportFileSaveRefusal, {}};
        if (kind != StoreSaveKind::copy && kind != StoreSaveKind::saveAs &&
            kind != StoreSaveKind::firstSave && kind != StoreSaveKind::sessionCopy)
            throw std::runtime_error("unknown save kind");
        if (collision == StoreFileCollision::ShareLibraryMedia && kind != StoreSaveKind::firstSave)
            throw std::runtime_error("only a new library item can share collected media");
        if (kind == StoreSaveKind::sessionCopy) {
            if (major_ != kSchemaMajor) throw std::runtime_error("session copies need a supported schema major");
            if (collision != StoreFileCollision::Fail)
                throw std::runtime_error("session copies cannot replace an existing project");
        }
        const auto owner = appliedSource(*this);
        if (detail::appliedSourceStore(owner) != this || detail::appliedDispatchActive(*this))
            throw std::runtime_error("saving requires the idle project owner");
        if (!fileLease_ || !sqlite3_get_autocommit(db_->getHandle()))
            throw std::runtime_error("save needs a project file with no open transaction");
        if (kind != StoreSaveKind::copy) {
            if (major_ != kSchemaMajor) throw std::runtime_error("use a newer ADI version to save this project");
            if (sqlite3_next_stmt(db_->getHandle(), nullptr))
                throw std::runtime_error("finish database statements before Save As");
            const auto change = gesture::detail::beginSourceChange(*this);
            if (!change.status.ok()) throw std::runtime_error(change.status.message);
        }
        auto state = std::make_unique<StoreFileSave::Data>();
        state->kind = kind;
        state->upgradeCopy = kind == StoreSaveKind::saveAs && major_ == kSchemaMajor &&
                             minor_ < kSchemaMinor && essentialExtensionProblem(kUserVersion).empty();
        state->collision = collision;
        state->copyPolicy = kind == StoreSaveKind::copy ? copyPolicy : StoreCopyPolicy::preserve;
        state->openEditors = std::move(openEditors);
        state->rackAutoSelect = std::move(rackAutoSelect);
        state->target = saveDestination(output, fileLease_, collision);
        if (collision == StoreFileCollision::ReplaceConfirmed) {
            if (fs::is_regular_file(fs::symlink_status(state->target))) {
                std::error_code error;
                state->expectedTarget = media::readFileIdentity(state->target, error);
                if (!state->expectedTarget) throw std::runtime_error("cannot identify save destination: " + error.message());
                if (expectedTarget && state->expectedTarget != *expectedTarget)
                    throw std::runtime_error("save destination changed after replacement confirmation");
            } else {
                if (expectedTarget) throw std::runtime_error("save destination disappeared after replacement confirmation");
                // Confirmation on an empty path never covers a later arrival.
                state->collision = StoreFileCollision::Fail;
            }
        }
        if(previousAttempt){
            const auto* previous=previousAttempt->data_.get();
            if(!previous || !previous->retryClaimed || !previous->copy || !previous->copy->ok ||
               !state->expectedTarget || previous->copy->identity!=state->expectedTarget ||
               !previous->retryTargetRevision || previous->target!=state->target ||
               previous->kind!=kind || !previous->owner.sameConnection(owner))
                throw std::runtime_error("the previous save cannot be retried here");
#if !defined(_WIN32)
            if(previous->copy->digest.empty())
                throw std::runtime_error("the previous save cannot be retried here");
#endif
            state->previousCopy=previous->copy;
            state->retryTargetRevision=previous->retryTargetRevision;
        }
        const auto* path = sqlite3_db_filename(db_->getHandle(), "main");
        if (!path || !*path) throw std::runtime_error("cannot locate the project database");
        state->sourcePath = media::pathFromUtf8(path);
        state->sourceFolder = state->sourcePath.parent_path();
        state->sourceLease = fileLease_;
        state->sourceIdentity = fileLease_->identity();
        state->major = major_;
        state->owner = owner;
        state->sequence = owner.sequence();
        const auto before = gesture::detail::storeWriteStamp(*this);
        if (!before || !pathHasIdentity(state->sourcePath, state->sourceIdentity))
            throw std::runtime_error("could not verify the open project's source");

        // Use a private, serialized handle. Only this new handle crosses to
        // the worker; the Store's writer and owner statements stay here.
        state->reader = openSaveReader(state->sourcePath);
        detail::hardenProjectDatabase(*state->reader);
        state->reader->exec("BEGIN DEFERRED");
        {
            // BEGIN alone does not choose a WAL snapshot. Read the schema so
            // a later writer cannot move the image between backup steps.
            SQLite::Statement pin(*state->reader, "SELECT rootpage FROM main.sqlite_schema LIMIT 1");
            (void)pin.executeStep();
        }
        if (!pathHasIdentity(state->sourcePath, state->sourceIdentity) || before != gesture::detail::storeWriteStamp(*this) ||
            owner.sequence() != state->sequence)
            throw std::runtime_error("project changed while pinning the save snapshot; try again");
        if (kind == StoreSaveKind::firstSave) state->sourceRevision = readRevision(*state->reader);
        state->stamp = *before;
        job.data_ = std::move(state);
        return {true, {}, {}};
    } catch (const std::exception& error) {
        return {false, error.what(), {}};
    }
}

StoreFileResult StoreFileSave::write(std::stop_token stop, const Progress& progress, ReplacementRename rename) {
    if (audio::onAudioThread || !data_ || !data_->reader) return {false, "save job has no pinned source", {}};
    auto& state = *data_;
    try {
        const FileSaveAdmission admission(state.sourceLease);
        if (!admission) return {false, kExportFileSaveRefusal, {}};
        auto reader = std::move(state.reader);
        int totalPages = 0, copiedPages = 0;
        const Progress phaseProgress = progress ? Progress{[&](StoreSaveProgress step) {
            progress({step.phase, copiedPages, totalPages});
        }} : Progress{};
        const auto snapshot = [&](SQLite::Database& destination) {
            {
                SQLite::Backup backup(destination, *reader);
                constexpr int pagesPerStep = 128;
                int result = SQLITE_OK;
                while (result == SQLITE_OK) {
                    checkSaveCancellation(stop);
                    result = backup.executeStep(pagesPerStep);
                    if (result != SQLITE_OK && result != SQLITE_DONE)
                        throw std::runtime_error("database snapshot busy or incomplete");
                    if (progress) {
                        totalPages = backup.getTotalPageCount();
                        copiedPages = totalPages - backup.getRemainingPageCount();
                        progress({StoreSavePhase::copying, copiedPages, totalPages});
                    }
                }
            }
            // Release the pinned WAL before relocation and publication.
            reader.reset();
        };
        state.copy = Store::writeFileCopy(state.target, state.sourceFolder, state.sourceLease, state.major,
                                          state.collision, state.kind, snapshot, stop, phaseProgress, this,
                                          state.copyPolicy, false, rename);
        return *state.copy;
    } catch (const SaveCancelled&) {
        state.cancelled = true;
        return {false, "save cancelled", {}};
    } catch (const std::exception& error) {
        return {false, error.what(), {}};
    }
}

bool StoreFileSave::cancelled() const noexcept { return data_ && data_->cancelled; }

std::optional<media::FileIdentity> StoreFileSave::takeStaleCopy() {
    if (audio::onAudioThread || !data_ || !data_->sourceChanged || !data_->copy || !data_->copy->ok ||
        !data_->copy->identity)
        return {};
    data_->sourceChanged = false;
    std::error_code error;
    data_->retryTargetRevision=media::readFileRevision(data_->target,error);
    if(!data_->retryTargetRevision || data_->retryTargetRevision->identity!=*data_->copy->identity)
        return {};
    data_->retryClaimed = true;
    return data_->copy->identity;
}

std::string StoreFileSave::closeReplacedProject() {
    if (audio::onAudioThread || !data_ || !data_->retired) return {};
    auto retired = std::move(data_->retired);
    const bool folded = retired->closeFinalized();
    data_->sourceLease.reset();
    return folded ? std::string{} : "old project is still in use; its WAL could not be folded";
}

namespace {
media::PublishHooks& safetyCopyVolume() {
    thread_local media::PublishHooks hooks;
    return hooks;
}
}

void Store::setSafetyCopyVolumeForTest(const media::PublishHooks& hooks) { safetyCopyVolume() = hooks; }

void Store::SafetyCopy::remove() noexcept {
    if (!identity) return;
    try {
        const auto error = media::removePublishedFile(path, *identity);
        // Without exclusive rename a POSIX volume refuses that way too: check the file once more, then unlink it.
        if (error && media::syncUnsupported(error)) {
            std::error_code ignored;
            const auto current = media::readFileRevision(path, ignored);
            if (current && current->identity == *identity) fs::remove(path, ignored);
        }
    } catch (...) {
    }
    identity.reset();
    path.clear();
}

void Store::copyBeforeMigration(SQLite::Database& source, int fromMinor, std::int64_t now,
                                const std::shared_ptr<media::ProjectFileLease>& sourceLease, SafetyCopy& safety) {
    // The migration connection holds the writer lock. Read the committed
    // image, including pages in a WAL, without using the writer as backup source.
    const auto* filename = sqlite3_db_filename(source.getHandle(), "main");
    if (!sourceLease || !filename || !*filename)
        throw std::runtime_error("the project has no leased file to copy before upgrade");
    const auto sourcePath = media::pathFromUtf8(filename);
    const auto hasMoved = [](SQLite::Database& db) {
        int moved = 0;
        return sqlite3_file_control(db.getHandle(), "main", SQLITE_FCNTL_HAS_MOVED, &moved) == SQLITE_OK && moved != 0;
    };
    const auto checkSource = [&](SQLite::Database* reader = nullptr) {
        if (!pathHasIdentity(sourcePath, sourceLease->identity()) ||
            !pathHasIdentity(sourceLease->path(), sourceLease->identity()) ||
            hasMoved(source) || (reader && hasMoved(*reader))) {
            safety.sourceChanged = true;
            throw std::runtime_error("the project file changed while preparing its pre-upgrade copy");
        }
    };
    const auto folder = media::projectFolder(source);
    const auto backupPath = folder / ("Before upgrade from 1." + std::to_string(fromMinor) + "-" +
                                      std::to_string(now) + ".adi");
    checkSource();
    SQLite::Database reader(filename, SQLite::OPEN_READONLY);
    detail::hardenProjectDatabase(reader);
    checkSource(&reader);
    SQLite::Transaction read(reader, SQLite::TransactionBehavior::DEFERRED);
    if (reader.execAndGet("PRAGMA application_id").getInt() != kApplicationId ||
        reader.execAndGet("PRAGMA user_version").getInt() != kSchemaMajor * 1000 + fromMinor) {
        safety.sourceChanged = true;
        throw std::runtime_error("the pre-upgrade reader does not match the project's application and version");
    }
    // Preserve the pre-upgrade image verbatim without rebasing or hashing external audio.
    const auto copied = writeFileCopy(backupPath, folder, sourceLease,
        0, StoreFileCollision::Fail, StoreSaveKind::copy, [&](SQLite::Database& destination) {
            checkSource(&reader);
            try {
                SQLite::Backup backup(destination, reader);
                if (backup.executeStep() != SQLITE_DONE)
                    throw std::runtime_error("pre-upgrade database snapshot was incomplete");
            } catch (const SQLite::Exception&) {
                // SQLite calls a used-up quota an I/O error; the system's own code tells them apart.
                safety.diskFull = media::outOfDiskSpace({sqlite3_system_errno(destination.getHandle()), std::system_category()});
                throw;
            }
            checkSource(&reader);
        }, {}, [&](StoreSaveProgress stage) {
            if (stage.phase == StoreSavePhase::publishing)
                checkSource(&reader);
        }, nullptr, StoreCopyPolicy::preserve, false, nullptr, true);
    safety.diskFull = safety.diskFull || copied.diskFull;
    if (!copied.ok) throw std::runtime_error("could not publish a safety copy: " + copied.error);
    safety.path = backupPath;
    safety.identity = copied.identity;
    // A volume that cannot flush at all is as good as it gets. A flush that failed is no safety copy.
    if (!copied.durable && !copied.flushUnsupported) {
        safety.remove();
        throw std::runtime_error("could not confirm the safety copy");
    }
}

StoreFileResult Store::saveCopy(const std::filesystem::path& output, StoreFileCollision collision,
                               StoreCopyPolicy copyPolicy, std::stop_token stop) const {
    auto result=saveCopyImpl(output,collision,copyPolicy,stop);
    return {result.ok,std::move(result.error),std::move(result.warning)};
}

StoreFileResult Store::saveSessionCopy(const std::filesystem::path& output) const {
    auto result = saveCopyImpl(output, StoreFileCollision::Fail, StoreCopyPolicy::preserve, {},
                               StoreSaveKind::sessionCopy);
    return {result.ok, std::move(result.error), std::move(result.warning)};
}

StoreFileResult Store::createFromTemplate(const std::filesystem::path& output,
                                          std::unique_ptr<Store>& instance) const {
    auto result = saveCopyImpl(output, StoreFileCollision::Fail, StoreCopyPolicy::share, {},
                               StoreSaveKind::templateInstance);
    if (!result.ok)
        return {false, std::move(result.error), std::move(result.warning)};
    if (!result.identity)
        return {false, "could not verify the published project", std::move(result.warning)};
    StoreError status{};
    auto opened = openWithLease(output, status, false, false, &*result.identity);
    if (!opened || opened->readOnly()) {
        const auto* problem = opened ? "the published project could only open read-only" : toString(status);
        opened.reset();
        (void)discardUntouchedProject(output, *result.identity);
        return {false, problem, std::move(result.warning)};
    }
    instance = std::move(opened);
    return {true, {}, std::move(result.warning)};
}

namespace {
constexpr auto backupOrigin = "backup_origin";
constexpr auto backupCreated = "backup_created_utc";
constexpr auto backupEditCount = "backup_edit_count";
constexpr auto backupSourceFolder = "backup_source_folder";

std::string canonicalFolderUtf8(const fs::path& folder) {
    std::error_code ec;
    const auto physical = fs::weakly_canonical(folder, ec);
    return media::pathUtf8(ec ? folder : physical);
}

std::string backupBaseName(const fs::path& project) {
    return media::detail::portableFilename(media::pathUtf8(project.stem()), "Project");
}

std::string backupTimestamp(std::int64_t createdUtc) {
    using namespace std::chrono;
    const sys_time<microseconds> instant{microseconds{createdUtc}};
    const auto midnight = floor<days>(instant);
    if (midnight < sys_days{year{1}/January/1} || midnight > sys_days{year{9999}/December/31})
        throw std::runtime_error("backup time is outside the supported range");
    const year_month_day date{midnight};
    const hh_mm_ss clock{instant - midnight};
    char name[48];
    std::snprintf(name, sizeof(name), "%04d-%02u-%02u_%02d-%02d-%02d.%06dZ",
                  static_cast<int>(date.year()), static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                  static_cast<int>(clock.hours().count()), static_cast<int>(clock.minutes().count()),
                  static_cast<int>(clock.seconds().count()), static_cast<int>(clock.subseconds().count()));
    return name;
}

struct BackupGeneration {
    std::string uuid, created;
    [[nodiscard]] bool known() const { return !uuid.empty() || !created.empty(); }
    [[nodiscard]] bool matches(const BackupGeneration& other) const {
        return !uuid.empty() && !other.uuid.empty() ? uuid == other.uuid :
            !created.empty() && created == other.created;
    }
};

BackupGeneration backupGeneration(SQLite::Database& database) {
    SQLite::Statement values(database,
        "SELECT COALESCE((SELECT value FROM main.adi_meta WHERE key='project_uuid'),''),"
        "COALESCE((SELECT value FROM main.adi_meta WHERE key='created_utc'),'')");
    if (!values.executeStep()) return {};
    return {values.getColumn(0).getString(), values.getColumn(1).getString()};
}

BackupGeneration sourceBackupGeneration(const fs::path& project) {
    try {
        SQLite::Database reader(media::pathUtf8(project), SQLite::OPEN_READONLY);
        detail::hardenProjectDatabase(reader);
        if (reader.execAndGet("PRAGMA application_id").getInt() == kApplicationId)
            return backupGeneration(reader);
    } catch (const SQLite::Exception&) {
        // A corrupt original still needs the backups identified by its filename.
    }
    return {};
}

void clearBackupMarkers(SQLite::Database& database) {
    database.exec("DELETE FROM main.adi_meta WHERE key IN "
                  "('backup_origin','backup_created_utc','backup_source','backup_utc','backup_collision',"
                  "'backup_edit_count','backup_source_folder')");
}

std::int64_t backupEditSequence(SQLite::Database& database) {
    // The latest committed edit, including edits still available for Redo. Counting retained rows
    // would move backward when Undo history compacts. Session gestures and synthetic roots are not edits.
    return database.execAndGet("SELECT COALESCE(MAX(seq),0) FROM main.ops WHERE tags<>'ephemeral' "
                               "AND op_type<>'history.root'").getInt64();
}

void verifyBackupImage(const fs::path& staged, std::stop_token stop, bool recovery) {
    SQLite::Database database(media::pathUtf8(staged), SQLite::OPEN_READONLY);
    detail::hardenProjectDatabase(database);
    sqlite3_progress_handler(database.getHandle(), 10000, [](void* token) {
        return static_cast<const std::stop_token*>(token)->stop_requested() ? 1 : 0;
    }, &stop);
    // Full checks also compare secondary index entries with their tables.
    // Stay below the measured scan cost on dense journals and locator tables.
    constexpr std::int64_t kFullBackupCheckBytes = 4 * 1024 * 1024;
    const auto pageSize = database.execAndGet("PRAGMA page_size").getInt64();
    const auto pageCount = database.execAndGet("PRAGMA page_count").getInt64();
    const bool checkIndices = recovery || (pageSize > 0 && pageCount <= kFullBackupCheckBytes / pageSize);
    SQLite::Statement check(database, checkIndices ? "PRAGMA integrity_check(1)" : "PRAGMA quick_check(1)");
    if (!check.executeStep() || check.getColumn(0).getString() != "ok" || check.executeStep())
        throw std::runtime_error("the project copy failed its SQLite integrity check");
}

void stampBackupImage(SQLite::Database& database, const BackupImageStamp& metadata) {
    SQLite::Transaction finish(database);
    database.exec("DELETE FROM main.session_lock");
    clearBackupMarkers(database);
    SQLite::Statement stamp(database, "INSERT OR REPLACE INTO main.adi_meta(key,value) "
                                     "VALUES(?,?),(?,?),('backup_collision',?),(?,?)");
    stamp.bind(1, backupOrigin);
    stamp.bind(2, metadata.sourceName);
    stamp.bind(3, backupCreated);
    stamp.bind(4, std::to_string(metadata.utcMicros));
    stamp.bind(5, std::to_string(metadata.collisionIndex.value_or(0)));
    stamp.bind(6, backupEditCount);
    stamp.bind(7, std::to_string(backupEditSequence(database)));
    stamp.exec();
    if (!metadata.sourceFolder.empty()) {
        SQLite::Statement origin(database, "INSERT OR REPLACE INTO main.adi_meta(key,value) VALUES(?,?)");
        origin.bind(1, backupSourceFolder);
        origin.bind(2, metadata.sourceFolder);
        origin.exec();
    }
    finish.commit();
}

// A backup is a database only: it refers to the song's audio files. Each one the project reaches must be
// reached from the backup's folder too, or the backup would restore to silence.
struct MediaLink {
    std::string name, hash;
    fs::path relative, hint;
};

std::map<std::int64_t, MediaLink> mediaLinks(SQLite::Database& database) {
    std::map<std::int64_t, MediaLink> links;
    SQLite::Statement rows(database, "SELECT id,orig_name,rel_path,abs_path_hint,hash_blake3 FROM main.media_files WHERE embedded=0");
    while (rows.executeStep()) {
        MediaLink link{rows.getColumn(1).getString(), rows.getColumn(4).getString(), {}, {}};
        if (!rows.getColumn(2).isNull()) link.relative = media::pathFromUtf8(rows.getColumn(2).getString());
        if (!rows.getColumn(3).isNull()) link.hint = media::pathFromUtf8(rows.getColumn(3).getString());
        links.emplace(rows.getColumn(0).getInt64(), std::move(link));
    }
    return links;
}

// The places rebasePaths accepts: project-local relative paths, audio/ fallback,
// or hash-verified legacy "..", absolute, and same-share network paths.
// `byHash`: only a file with the content the song took in counts.
bool mediaLinkReaches(const fs::path& folder, const MediaLink& link, bool byHash = false) {
    std::error_code error;
    const bool checkHash = byHash || media::isProjectNetworkLocation(folder);
    const auto matchesHash = [&](const fs::path& file) {
        const auto h = media::blake3File(file);
        return h && h.hex == link.hash;
    };
    if (!link.relative.empty()) {
        const auto relRaw = media::pathUtf8(link.relative);
        const bool isExternal = media::isUncPath(relRaw) ||
                                media::isAbsolutePathText(relRaw, link.relative) ||
                                media::hasParentComponent(relRaw);
        const auto cand = media::isAbsolutePathText(relRaw, link.relative)
                              ? link.relative
                              : (folder / link.relative);
        std::string pathErr;
        if (media::pathAllowedFromProject(folder, cand, relRaw, pathErr) &&
            fs::is_regular_file(cand, error) && !error &&
            ((!isExternal && !checkHash) || matchesHash(cand)))
            return true;
    }
    if (!link.name.empty()) {
        const auto base = media::pathFromUtf8(link.name).filename();
        const auto baseRaw = base.empty() ? std::string{} : media::pathUtf8(base);
        if (!base.empty() && base != "." && base != ".." &&
            baseRaw.find_first_of("/\\") == std::string::npos) {
            const auto cand = folder / "audio" / base;
            std::string pathErr;
            if (media::pathAllowedFromProject(folder, cand, media::pathUtf8(cand), pathErr) &&
                fs::is_regular_file(cand, error) && !error &&
                (!checkHash || matchesHash(cand)))
                return true;
        }
    }
    if (!link.hint.empty()) {
        const auto hintRaw = media::pathUtf8(link.hint);
        std::string pathErr;
        if (media::isAbsolutePathText(hintRaw, link.hint) &&
            media::pathAllowedFromProject(folder, link.hint, hintRaw, pathErr) &&
            fs::is_regular_file(link.hint, error) && !error &&
            matchesHash(link.hint))
            return true;
    }
    return false;
}

// Check that a backup or recovery still reaches every file its source could reach.
void verifyBackupMedia(SQLite::Database& copy, const fs::path& sourceFolder, const fs::path& copyFolder,
                       const std::map<std::int64_t, MediaLink>& atSnapshot, const std::string& what,
                       std::stop_token stop, const UntitledMedia* stagedMedia) {
    const auto copied = mediaLinks(copy);
    for (const auto& [id, link] : atSnapshot) {
        checkSaveCancellation(stop);
        if (!mediaLinkReaches(sourceFolder, link)) continue;
        const auto found = copied.find(id);
        if (found != copied.end() && mediaLinkReaches(copyFolder, found->second)) continue;
        if (stagedMedia && found != copied.end() && localPath(found->second.relative) &&
            mediaLinkReaches(stagedMedia->staged, found->second, true)) continue;
        // A sample another program changed is reached by the song only by its place; the copy
        // finds files by their hash, so it cannot. That is not the copy's fault (SC-678).
        if (found != copied.end() && !mediaLinkReaches(sourceFolder, link, true)) continue;
        throw std::runtime_error(what + " cannot reach the audio file " + link.name);
    }
}

std::optional<BackupImageStamp> readBackupStamp(SQLite::Database& database) {
    if (database.execAndGet("PRAGMA application_id").getInt() != kApplicationId) return {};
    SQLite::Statement marker(database,
        "SELECT COALESCE((SELECT value FROM main.adi_meta WHERE key=?),"
        "(SELECT value FROM main.adi_meta WHERE key='backup_source')),"
        "COALESCE((SELECT value FROM main.adi_meta WHERE key=?),"
        "(SELECT value FROM main.adi_meta WHERE key='backup_utc')),"
        "(SELECT value FROM main.adi_meta WHERE key='backup_collision'),"
        "(SELECT value FROM main.adi_meta WHERE key=?)");
    marker.bind(1, backupOrigin);
    marker.bind(2, backupCreated);
    marker.bind(3, backupEditCount);
    if (!marker.executeStep()) return {};
    BackupImageStamp result;
    result.sourceName = marker.getColumn(0).getString();
    const auto sourceName = media::pathFromUtf8(result.sourceName);
    if (sourceName.empty() || sourceName.filename() != sourceName || sourceName == "." || sourceName == "..") return {};
    const auto stamp = marker.getColumn(1).getString();
    const auto parsed = std::from_chars(stamp.data(), stamp.data() + stamp.size(), result.utcMicros);
    if (parsed.ec != std::errc{} || parsed.ptr != stamp.data() + stamp.size()) return {};
    if (!marker.getColumn(2).isNull()) {
        const auto collision = marker.getColumn(2).getString();
        unsigned ordinal = 0;
        const auto parsedCollision = std::from_chars(collision.data(), collision.data() + collision.size(), ordinal);
        if (parsedCollision.ec != std::errc{} || parsedCollision.ptr != collision.data() + collision.size() || ordinal >= 1000)
            return {};
        result.collisionIndex = ordinal;
    }
    if (!marker.getColumn(3).isNull()) {
        const auto sequence = marker.getColumn(3).getString();
        std::int64_t editSequence = 0;
        const auto parsedSequence = std::from_chars(sequence.data(), sequence.data() + sequence.size(), editSequence);
        if (parsedSequence.ec == std::errc{} && parsedSequence.ptr == sequence.data() + sequence.size() && editSequence >= 0)
            result.editSequence = editSequence;
    }
    return result;
}

std::optional<BackupImageStamp> readOwnedBackup(SQLite::Database& database, const fs::path& project,
                                               const BackupGeneration& generation) {
    auto stamp = readBackupStamp(database);
    if (!stamp || stamp->sourceName != media::pathUtf8(project.filename()) ||
        (generation.known() && !generation.matches(backupGeneration(database)))) return {};
    return stamp;
}

void backUpDatabase(SQLite::Database& destination, SQLite::Database& source, std::stop_token stop) {
    using namespace std::chrono_literals;
    // Each step takes its own short source read lock. SQLite restarts from the
    // latest committed image when another connection writes between steps.
    SQLite::Backup backup(destination, source);
    auto deadline = std::chrono::steady_clock::now() + 30s;
    int fewestRemaining = std::numeric_limits<int>::max();
    while (true) {
        checkSaveCancellation(stop);
        const auto state = backup.executeStep(128);
        if (state == SQLITE_DONE) return;
        const auto now = std::chrono::steady_clock::now();
        const auto remaining = backup.getRemainingPageCount();
        if (state == SQLITE_OK && remaining < fewestRemaining) {
            fewestRemaining = remaining;
            deadline = now + 30s;
        }
        if (now >= deadline)
            throw std::runtime_error("the project stayed too busy to make a backup");
        if (state == SQLITE_BUSY || state == SQLITE_LOCKED) std::this_thread::sleep_for(10ms);
    }
}

fs::path numberedAdiFile(const fs::path& folder, const std::string& stem, unsigned number) {
    const auto suffix = number == 1 ? std::string{} : " (" + std::to_string(number) + ")";
    return folder / media::pathFromUtf8(stem + suffix + ".adi");
}
std::optional<unsigned> ownedBackupCollision(const fs::path& file, const BackupImageStamp& metadata) {
    const auto origin = media::pathFromUtf8(metadata.sourceName);
    auto utc = backupTimestamp(metadata.utcMicros);
    const auto stem = backupBaseName(origin) + " - " + utc;
    const auto actual = media::pathUtf8(file.stem());
    std::optional<unsigned> ordinal;
    if (actual == stem) ordinal = 0;
    if (const auto prefixed = stem + " ("; actual.starts_with(prefixed) && actual.ends_with(')')) {
        const std::string_view number(actual.data() + prefixed.size(), actual.size() - prefixed.size() - 1);
        unsigned selected = 0;
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), selected);
        if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() && selected >= 2 && selected <= 1000)
            ordinal = selected - 1;
    }
    if (ordinal && (!metadata.collisionIndex || metadata.collisionIndex == ordinal)) return ordinal;
    // The original queue put bracketed UTC and its collision ordinal in names.
    if (!metadata.collisionIndex) return {};
    utc[10] = ' ';
    utc.erase(16, 1);
    utc.erase(13, 1);
    auto legacy = media::pathUtf8(origin.stem()) + " [" + utc + "]";
    if (*metadata.collisionIndex != 0) legacy += "-" + std::to_string(*metadata.collisionIndex + 1);
    return actual == legacy ? metadata.collisionIndex : std::nullopt;
}
} // namespace

StoreFileResult Store::writeProjectBackup(const fs::path& project, std::int64_t createdUtc, std::stop_token stop,
                                          fs::path* writtenPath) {
    if (audio::onAudioThread) return {false, {}, {}};
    if (writtenPath) writtenPath->clear();
    try {
        checkSaveCancellation(stop);
        std::error_code identityError;
        const auto identity = media::readFileIdentity(project, identityError);
        if (!identity) return {false, toString(StoreError::CannotOpen), {}};
        const FileSaveAdmission admission(identity);
        if (!admission) return {false, kExportFileSaveRefusal, {}};
        StoreError error{};
        auto source = open(project, error, true);
        if (!source) return {false, toString(error), {}};
        if (!source->fileLease_ || source->fileLease_->identity() != *identity)
            return {false, "the project file changed before its backup could open", {}};
        if (source->major_ != kSchemaMajor) return {false, "this project version cannot be backed up", {}};
        if (source->db().execAndGet("SELECT EXISTS(SELECT 1 FROM main.adi_meta "
                                    "WHERE key IN ('backup_origin','backup_source'))").getInt() != 0)
            return {false, "this file is already a project backup", {}};
        const auto base = media::projectFolder(*source);
        auto folder = base / "Backup";
#ifdef _WIN32
        // Media hints in the copy use the physical share name. Write under that
        // same name, as projectBackups does when listing the files for Restore.
        // Resolve only the parent so a substituted Backup link is still refused.
        if (base.root_name().native().size() == 2 && media::isProjectNetworkLocation(base))
            folder = fs::canonical(base) / "Backup";
#endif
        if (!fs::create_directory(folder) && !fs::is_directory(fs::symlink_status(folder)))
            return {false, "Backup must be a regular directory in the project folder", {}};
        const auto stem = backupBaseName(project) + " - " + backupTimestamp(createdUtc);
        for (unsigned number = 1; number <= 1000; ++number) {
            checkSaveCancellation(stop);
            auto target = numberedAdiFile(folder, stem, number);
            if (fs::symlink_status(target).type() != fs::file_type::not_found) continue;
            auto copied = writeFileCopy(target, base, source->fileLease_, source->major_, StoreFileCollision::Fail,
                StoreSaveKind::copy,
                [&](SQLite::Database& destination) {
                    backUpDatabase(destination, source->db(), stop);
                    stampBackupImage(destination, {media::pathUtf8(project.filename()), createdUtc, number - 1,
                                                   std::nullopt, canonicalFolderUtf8(base)});
                }, stop, {}, nullptr, StoreCopyPolicy::preserve, true);
            if (copied.ok) {
                if (writtenPath) *writtenPath = std::move(target);
                return copied;
            }
            if (fs::symlink_status(target).type() == fs::file_type::not_found) return copied;
        }
        return {false, "could not reserve a name for the project backup", {}};
    } catch (const SaveCancelled&) {
        return {false, "project backup cancelled", {}};
    } catch (const std::exception& error) {
        return {false, error.what(), {}};
    }
}

std::vector<ProjectBackup> Store::projectBackups(const fs::path& project, bool requireSourceIdentity) {
    std::vector<ProjectBackup> files;
    const auto generation = sourceBackupGeneration(project);
    if (requireSourceIdentity && !generation.known()) return files;
    std::error_code error;
    const auto folder = fs::weakly_canonical(project, error).parent_path() / "Backup";
    if (error || !fs::is_directory(fs::symlink_status(folder, error))) return files;
    const auto prefix = backupBaseName(project) + " - ";
    const auto earlierPrefix = media::pathUtf8(project.stem()) + " [";
    for (fs::directory_iterator file(folder, error), end; !error && file != end; file.increment(error)) {
        std::error_code entryError;
        const auto& path = file->path();
        const auto name = media::pathUtf8(path.filename());
        if (path.extension() != ".adi" || (!name.starts_with(prefix) && !name.starts_with(earlierPrefix)) ||
            !fs::is_regular_file(file->symlink_status(entryError))) continue;
        if (projectDestinationReady(path)) continue;
        const auto revision = media::readFileRevision(path, entryError);
        if (!revision) continue;
        try {
            std::optional<BackupImageStamp> stamp;
            {
                SQLite::Database reader(media::pathUtf8(path), SQLite::OPEN_READONLY);
                detail::hardenProjectDatabase(reader);
                stamp = readOwnedBackup(reader, project, generation);
                // Legacy backups already contain the journal from which the new stamp is derived.
                if (stamp && !stamp->editSequence) stamp->editSequence = backupEditSequence(reader);
            }
            const auto collision = stamp ? ownedBackupCollision(path, *stamp) : std::nullopt;
            if (collision && media::readFileRevision(path, entryError) == revision)
                files.push_back({path, stamp->utcMicros, *revision, *collision, *stamp->editSequence});
        } catch (const std::exception&) {
            // An incomplete or unreadable file is not offered or rotated.
        }
    }
    std::ranges::sort(files, [](const auto& left, const auto& right) {
        return std::tie(left.editSequence, left.createdUtc, left.collisionIndex, left.path) >
               std::tie(right.editSequence, right.createdUtc, right.collisionIndex, right.path);
    });
    return files;
}

std::shared_ptr<media::ProjectFileLease> ProjectBackup::leaseForTrash() const {
    std::error_code error;
    const auto lease = media::ProjectFileLease::openExclusive(path, error);
    if (!lease || lease->identity() != revision.identity || projectDestinationReady(path) ||
        media::readFileRevision(path, error) != revision)
        return {};
    return lease;
}

StoreFileResult Store::restoreProjectBackup(const fs::path& project, const fs::path& backup,
                                           fs::path& restored, std::stop_token stop,
                                           const fs::path& recoveryFolder) {
    restored.clear();
    try {
        checkSaveCancellation(stop);
        const auto folder = fs::weakly_canonical(project).parent_path();
        const auto backupFolder = folder / "Backup";
        std::error_code folderError;
        // Write and listing use this directory even when the volume resolves a different spelling.
        // A link substituted for the project's Backup directory is still refused.
        if (!fs::is_directory(fs::symlink_status(backupFolder, folderError)) ||
            !fs::equivalent(backup.parent_path(), backupFolder, folderError) ||
            !fs::is_regular_file(fs::symlink_status(backup)))
            return {false, "choose a backup from this project's Backup folder", {}};
        StoreError error{};
        auto source = open(backup, error, true);
        if (!source) return {false, toString(error), {}};
        if (source->major_ != kSchemaMajor || !readOwnedBackup(source->db(), project, sourceBackupGeneration(project)))
            return {false, "this file is not a backup of the project", {}};
        const auto stem = backupBaseName(project) + " - Recovered";
        const auto destinationFolder = recoveryFolder.empty() ? folder : fs::canonical(recoveryFolder);
        for (unsigned number = 1; number <= 1000; ++number) {
            checkSaveCancellation(stop);
            const auto target = numberedAdiFile(destinationFolder, stem, number);
            if (fs::symlink_status(target).type() != fs::file_type::not_found) continue;
            // As backup::recover: a prepared copy marked as a recovery, so writeFileCopy clears the backup's
            // marks after the rebase and checks the result whole (integrity, and every audio file it reaches).
            StoreFileSave file;
            auto copied = source->prepareFileSave(target, StoreSaveKind::copy, file, StoreFileCollision::Fail,
                                                  nullptr, StoreCopyPolicy::preserve);
            if (copied.ok) {
                file.data_->recoveringBackup = true;
                copied = file.write(stop);
                if (!copied.ok && file.cancelled()) return {false, "project recovery cancelled", {}};
            }
            if (copied.ok) restored = target;
            if (copied.ok || fs::symlink_status(target).type() == fs::file_type::not_found) return copied;
        }
        return {false, "could not reserve a name for the recovered project", {}};
    } catch (const SaveCancelled&) {
        return {false, "project recovery cancelled", {}};
    } catch (const std::exception& error) {
        return {false, error.what(), {}};
    }
}

namespace backup {

fs::path directoryFor(const fs::path& project) {
    if (project.empty()) return {};
    std::error_code error;
    const auto canonical = fs::weakly_canonical(project, error);
    return (error ? project : canonical).parent_path() / "Backup";
}

bool isBackup(Store& store) {
    if (store.schemaMajor() != kSchemaMajor || !appliedSource(store).alive()) return false;
    try {
        return readBackupStamp(store.db()).has_value();
    } catch (const SQLite::Exception&) {
        return false;
    }
}

StoreFileResult prepare(Store& store, std::int64_t utcMicros, Job& job) {
    if (audio::onAudioThread || !appliedSource(store).alive() || store.schemaMajor() != kSchemaMajor)
        return {false, "backups need an open supported project", {}};
    if (job.file.data_) return {false, "backup was already prepared", {}};
    try {
        const FileSaveAdmission admission(store.fileLease_);
        if (!admission) return {false, kExportFileSaveRefusal, {}};
        if (isBackup(store)) return {false, "this file is already a backup", {}};
        if (store.synchronizedLocation()) return {false, "synced projects use the incremental file backup", {}};
        if (store.projectFileMoved()) return {false, kProjectMoved, {}};
        const auto source = fs::canonical(store.path());
        if (!fs::is_regular_file(source)) return {false, "backups need a saved project file", {}};
        const auto directory = directoryFor(source);
        fs::create_directory(directory);
        if (!fs::is_directory(fs::symlink_status(directory)))
            return {false, "the project's Backup folder is not a directory", {}};
        const auto stem = backupBaseName(source) + " - " + backupTimestamp(utcMicros);
        for (unsigned number = 1; number <= 1000; ++number) {
            auto target = numberedAdiFile(directory, stem, number);
            if (fs::symlink_status(target).type() != fs::file_type::not_found || projectDestinationReady(target))
                continue;
            auto result = store.prepareFileSave(target, StoreSaveKind::copy, job.file, StoreFileCollision::Fail,
                                                nullptr, StoreCopyPolicy::preserve);
            if (!result.ok) return result;
            job.file.data_->backup = BackupImageStamp{media::pathUtf8(source.filename()), utcMicros, number - 1,
                                                      std::nullopt, canonicalFolderUtf8(source.parent_path())};
            job.path = std::move(target);
            job.project = source;
            return result;
        }
        return {false, "could not reserve a name for the project backup", {}};
    } catch (const std::exception& error) {
        return {false, error.what(), {}};
    }
}

std::vector<ProjectBackup> expiredBackups(const fs::path& project, const fs::path& writtenPath) {
    const auto backups = Store::projectBackups(project, true);
    constexpr std::size_t keep = 10;
    if (backups.size() <= keep) return {};
    const auto justWritten = std::ranges::find_if(backups, [&](const ProjectBackup& item) {
        return item.path == writtenPath || (item.path.filename() == writtenPath.filename() &&
            fs::weakly_canonical(item.path.parent_path()) == fs::weakly_canonical(writtenPath.parent_path()));
    });
    std::size_t kept = justWritten == backups.end() ? 0 : 1;
    std::vector<ProjectBackup> expired;
    for (auto item = backups.begin(); item != backups.end(); ++item) {
        if (item == justWritten) continue;
        if (kept < keep) {
            ++kept;
            continue;
        }
        expired.push_back(*item);
    }
    return expired;
}

Result write(Job& job, std::stop_token stop) {
    if (job.path.empty()) return {{false, "backup was not prepared", {}}, {}, {}};
    Result result{job.file.write(stop), job.path, {}};
    job.file = {};
    if (result.file.ok && result.file.warning.empty() && !stop.stop_requested()) {
        try {
            result.expired = expiredBackups(job.project, result.path);
        } catch (const std::exception& error) {
            result.file.warning = joinedWarning(std::move(result.file.warning),
                "could not check backup retention: " + std::string(error.what()));
        }
    }
    return result;
}

StoreFileResult recover(const fs::path& path, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return {false, "recovery cancelled", {}};
    try {
        if (!fs::is_regular_file(fs::symlink_status(path)))
            return {false, "choose a regular ADI backup file", {}};
        StoreError error{};
        auto source = Store::open(path, error, true);
        if (!source) return {false, "could not open backup: " + std::string(toString(error)), {}};
        if (!isBackup(*source)) return {false, "the selected file is not an ADI backup", {}};
        StoreFileSave file;
        auto result = source->prepareFileSave(destination, StoreSaveKind::copy, file, StoreFileCollision::Fail,
                                              nullptr, StoreCopyPolicy::preserve);
        if (!result.ok) return result;
        file.data_->recoveringBackup = true;
        return file.write(stop);
    } catch (const std::exception& error) {
        return {false, error.what(), {}};
    }
}

} // namespace backup

Store::CopyState Store::saveCopyImpl(const std::filesystem::path& output, StoreFileCollision collision,
                                     StoreCopyPolicy copyPolicy, std::stop_token stop, StoreSaveKind kind) const {
    if(audio::onAudioThread)return {false,{},{}};
    try {
        if(closed_ || !db_)return {false,"project is closed",{}};
        if (kind == StoreSaveKind::sessionCopy && major_ != kSchemaMajor)
            return {false, "session copies need a supported schema major", {}};
        if(!sqlite3_get_autocommit(db_->getHandle()))return {false,"finish the current transaction before saving a copy",{}};
        const auto sourceFolder = major_ == kSchemaMajor ? media::projectFolder(*this) : fs::path{};
        return writeFileCopy(output, sourceFolder, fileLease_, major_, collision, kind,
            [&](SQLite::Database& destination) {
                backUpDatabase(destination, *db_, stop);
            }, stop, {}, nullptr, copyPolicy);
    } catch (const SaveCancelled&) { return {false, "save cancelled", {}}; }
    catch (const std::exception& e) { return {false, e.what(), {}}; }
}

Store::CopyState Store::writeFileCopy(const fs::path& output, const fs::path& sourceFolder,
    const std::shared_ptr<media::ProjectFileLease>& sourceLease, int major, StoreFileCollision collision, StoreSaveKind kind,
    const std::function<void(SQLite::Database&)>& snapshot, std::stop_token stop, const StoreFileSave::Progress& progress,
    const StoreFileSave* pending, StoreCopyPolicy copyPolicy, bool verifyBackup,
    StoreFileSave::ReplacementRename rename, bool safetyCopy) {
    try {
        const FileSaveAdmission admission(sourceLease);
        if (!admission) return {false, kExportFileSaveRefusal, {}};
        checkSaveCancellation(stop);
        const auto target = saveDestination(output, sourceLease, collision);
        const bool firstSave = pending && pending->data_->kind == StoreSaveKind::firstSave;
        // First Save can retire the entire temporary folder. A template must
        // own its local recordings and freeze files before that happens.
        const bool templateMedia = major == kSchemaMajor && copyPolicy == StoreCopyPolicy::projectTemplate;
        const bool privateFolder = firstSave && sourceFolder.filename() == pending->data_->sourcePath.stem();
        const auto targetFolder=fs::canonical(target.parent_path());
        const bool networkMedia = major == kSchemaMajor && media::isProjectNetworkLocation(sourceFolder);
        const bool stageMedia = firstSave || templateMedia || networkMedia;
        const auto canonicalSource=stageMedia?fs::weakly_canonical(sourceFolder):fs::path{};
        const auto* previous=pending && pending->data_->previousCopy ? &*pending->data_->previousCopy : nullptr;
        if(privateFolder && localPath(targetFolder.lexically_relative(canonicalSource)))
            return {false,"choose a location outside the temporary project folder",{}};
        Stage stage(target.parent_path());const auto staged=stage.path/"project.adi";
        std::optional<UntitledMedia> mediaToMove;
        if(stageMedia && canonicalSource!=targetFolder) {
            mediaToMove.emplace(stage.path/"media",canonicalSource,targetFolder,privateFolder || templateMedia,
                                templateMedia || networkMedia ? StoreFileCollision::ShareLibraryMedia : collision,
                                previous ? &previous->publishedMedia : nullptr);
            mediaToMove->networkOnly = !firstSave && !templateMedia;
        }
        const bool recovering = major == kSchemaMajor && pending && pending->data_->recoveringBackup;
        bool backupImage = false;
        std::set<std::string> changedMedia, outsideMedia;
        {
            auto database = std::make_unique<SQLite::Database>(media::pathUtf8(staged),
                SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
            auto& destination = *database;
            snapshot(destination);
            if (pending && (pending->data_->openEditors || pending->data_->rackAutoSelect)) {
                SQLite::Transaction transaction(destination);
                if (pending->data_->openEditors) plugin_editor_save::write(destination, *pending->data_->openEditors);
                if (pending->data_->rackAutoSelect) pending->data_->rackAutoSelect->write(destination);
                transaction.commit();
            }
            // A timed backup (stamped by backup::prepare, or by Store::writeProjectBackup's snapshot) is
            // checked whole before it takes its name: integrity, and every audio file it refers to.
            const auto stampedAsBackup = [&destination] {
                try {
                    return readBackupStamp(destination).has_value();
                } catch (const SQLite::Exception&) {
                    return false; // not an ADI image this check knows, as before a migration
                }
            };
            // Backups preserve the image; a sharing copy clears the marks and is no backup.
            backupImage = major == kSchemaMajor && copyPolicy == StoreCopyPolicy::preserve &&
                (pending ? pending->data_->backup.has_value() : stampedAsBackup());
            const auto linksAtSnapshot = backupImage || recovering ? mediaLinks(destination)
                                                                   : std::map<std::int64_t, MediaLink>{};
            if (kind == StoreSaveKind::sessionCopy) renewProjectUuid(destination);
            // The song could not be upgraded in its own folder. Save As upgrades the private copy, and the
            // song it leaves behind untouched is the safety copy.
            if (pending && pending->data_->upgradeCopy) {
                const auto version = destination.execAndGet("PRAGMA user_version").getInt();
                std::string error;
                if (version < kUserVersion && !migrateToCurrent(destination, version % 1000, error))
                    throw std::runtime_error("cannot upgrade the saved song: " + error);
            }
            checkSaveCancellation(stop);
            if (progress) progress({StoreSavePhase::relocating});
            const bool sharing = copyPolicy != StoreCopyPolicy::preserve;
            Payload reportedLatency;
            if (sharing) {
                sqlite3_progress_handler(destination.getHandle(), 10000, [](void* token) {
                    return static_cast<const std::stop_token*>(token)->stop_requested() ? 1 : 0;
                }, &stop);
                reportedLatency = prepareSharedCopy(destination, copyPolicy, stop);
            }
            if (kind == StoreSaveKind::templateInstance) {
                if (destination.exec("UPDATE project SET name='Untitled' WHERE id=1") != 1)
                    throw std::runtime_error("the template has no project state");
                destination.exec("DELETE FROM adi_meta WHERE key='project_template'");
            }
            // Rebase between the folders as SQLite names them, the bases that
            // resolveMedia() joins rel_path onto (the stage sits inside the
            // copy's folder). On unix SQLite resolves symlinks (macOS: /var is
            // /private/var) and ".." climbs physical parents, so a path made
            // relative to fs::absolute()'s spelling climbs the wrong distance.
            if (major == kSchemaMajor) {
                std::optional<BackupRecoveryContext> recoveryContext;
                if (recovering) {
                    SQLite::Statement originFolder(destination, "SELECT value FROM main.adi_meta WHERE key=?");
                    originFolder.bind(1, backupSourceFolder);
                    if (originFolder.executeStep() && !originFolder.getColumn(0).isNull()) {
                        const auto stored = originFolder.getColumn(0).getString();
                        if (!stored.empty())
                            recoveryContext = BackupRecoveryContext{stored, sourceFolder.parent_path()};
                    }
                }
                changedMedia = rebaseHistory(destination, sourceFolder, media::projectFolder(destination).parent_path(),
                                             mediaToMove ? &*mediaToMove : nullptr, stop, outsideMedia,
                                             recoveryContext ? &*recoveryContext : nullptr, !backupImage);
                // Save As, a sharing copy and a session fork yield ordinary projects.
                if (pending && pending->data_->backup)
                    stampBackupImage(destination, *pending->data_->backup);
                else if (pending || sharing || kind == StoreSaveKind::sessionCopy)
                    clearBackupMarkers(destination);
            }
            if (copyPolicy == StoreCopyPolicy::share || copyPolicy == StoreCopyPolicy::projectTemplate) {
                Store stagedStore(std::move(database), staged, false, {});
                {
                    SQLite::Transaction transaction(destination);
                    const auto baseline = history_detail::seedShareBaseline(stagedStore);
                    if (!reportedLatency.is_null()) {
                        reportedLatency["history_head"] = baseline;
                        SQLite::Statement measured(destination,
                            "INSERT INTO session_state(key,value) VALUES('devices.reported_latency',?)");
                        measured.bind(1, reportedLatency.dump());
                        measured.exec();
                    }
                    transaction.commit();
                }
                checkSaveCancellation(stop);
                destination.exec("VACUUM");
                if (!stagedStore.closeFinalized()) throw std::runtime_error(stagedStore.lastError());
            } else {
                if (sharing) destination.exec("VACUUM");
                destination.exec("PRAGMA wal_checkpoint(TRUNCATE)");
                destination.exec("PRAGMA journal_mode=DELETE");
                // On the file as it will be published: after the rebase, the checkpoint and the journal change.
                if (backupImage || recovering)
                    verifyBackupMedia(destination, sourceFolder, media::projectFolder(destination).parent_path(),
                                      linksAtSnapshot, recovering ? "the recovered project" : "the backup", stop,
                                      mediaToMove ? &*mediaToMove : nullptr);
            }
        }
        if (verifyBackup || backupImage || recovering) {
            checkSaveCancellation(stop);
            verifyBackupImage(staged, stop, recovering);
        }
        if (progress) progress({StoreSavePhase::publishing});
        checkSaveCancellation(stop);
        media::PublishResult result;
#if !defined(_WIN32)
        const bool captureCopyDigest = pending && (kind == StoreSaveKind::saveAs || kind == StoreSaveKind::firstSave);
#else
        constexpr bool captureCopyDigest = false;
#endif
        if(collision==StoreFileCollision::ReplaceConfirmed){
            bool mediaPublished=false;
            media::ReplaceHooks hooks;
            hooks.rename = rename;
            hooks.stop = stop;
            hooks.captureDigest = captureCopyDigest;
            if (previous) hooks.expectedDigest = previous->digest;
            hooks.validateTarget=[&](const fs::path& destination){
                auto error=projectDestinationReady(destination);
                if(!error && previous && media::readFileRevision(destination,error)!=pending->data_->retryTargetRevision)
                    return std::make_error_code(std::errc::state_not_recoverable);
                if(!error && mediaToMove && !mediaPublished){
                    mediaToMove->publish();
                    mediaPublished=true;
                }
                return error;
            };
            if (pending) hooks.expectedTarget = pending->data_->expectedTarget;
            result=media::replaceFile(staged,target,hooks,previous ? media::ReplacePolicy::RetryOwnCopy
                                                                 : media::ReplacePolicy::LeaseOnly);
        }else{
            if(projectDestinationReady(target))return {false,"destination acquired unrecovered SQLite sidecars",{}};
            if(mediaToMove)mediaToMove->publish();
            media::PublishHooks hooks = safetyCopy ? safetyCopyVolume() : media::PublishHooks{};
            hooks.stop = stop;
            hooks.captureDigest = captureCopyDigest;
            // Only ADI writes a safety copy's name, which holds the microsecond, so where the volume has no
            // exclusive rename a checked one is safe. A name the person chose keeps the exclusive rename.
            result=media::publishFile(staged,target,hooks,safetyCopy ? media::PublishPolicy::CheckedRenameFallback
                                                                     : media::PublishPolicy::AtomicOnly);
        }
        if(result.status!=media::PublishStatus::published){
            CopyState refused{false,"publish project: "+result.error};
            refused.diskFull=result.diskFull;
            return refused;
        }
        if(mediaToMove)mediaToMove->keepPublished=true;
        auto warning=major==kSchemaMajor?std::string{}:std::string("newer schema copied verbatim; media paths were not relocated");
        warning=joinedWarning(std::move(warning),result.warning);
        if(!result.durabilityConfirmed && result.warning.empty())warning=joinedWarning(std::move(warning),"file published; durability could not be confirmed");
        // A save names a changed sample. A timed backup does not: a warning there would stop
        // the schedule's success and the rotation of old backups, every ten minutes.
        if(!changedMedia.empty() && !backupImage) {
            std::string files;
            for(const auto& file:changedMedia) files += (files.empty() ? "" : ", ") + file;
            warning=joinedWarning(std::move(warning),
                "another program changed an audio file this song or its Undo history uses: "+files);
        }
        if (!outsideMedia.empty() && !backupImage &&
            (firstSave || kind == StoreSaveKind::saveAs || (kind == StoreSaveKind::copy && copyPolicy != StoreCopyPolicy::preserve))) {
            std::string paths;
            for (const auto& file : outsideMedia) paths += (paths.empty() ? "" : ", ") + file;
            warning = joinedWarning(std::move(warning), "Used in place: " + paths +
                                    ". Use Collect All and Save before moving the song.");
        }
        CopyState copied{true,{},std::move(warning),result.identity};
        copied.digest=std::move(result.digest);
        copied.flushUnsupported=result.flushUnsupported;
        copied.diskFull=result.diskFull;
        copied.durable=result.durabilityConfirmed && (!mediaToMove || mediaToMove->durable);
        if(firstSave && targetFolder.has_relative_path() &&
           media::syncPublishedDirectory(targetFolder.parent_path()))
            copied.durable=false;
        if(mediaToMove && privateFolder)
            for(const auto& [key,move]:mediaToMove->sources)
                if(const auto* relative=std::get_if<fs::path>(&key); relative && move.identity)
                    copied.originalMedia.emplace(*relative,CopyState::OriginalMedia{*move.identity,move.hash});
        if(mediaToMove) {
            for(const auto& file:mediaToMove->published)
                if(file.identity)copied.publishedMedia.emplace(file.path,*file.identity);
            for(const auto& [relative,move]:mediaToMove->sources){
                (void)relative;
                if(move.reused){
                    const auto destination = targetFolder / move.destination;
                    copied.publishedMedia.emplace(destination, move.reused->target.identity);
                    if (previous && previous->publishedMedia.contains(destination))
                        copied.durable = copied.durable && previous->durable;
                    else if (mediaToMove->collision != StoreFileCollision::ShareLibraryMedia)
                        copied.durable = false;
                }
            }
        }
        if(firstSave && !copied.durable)
            copied.warning=joinedWarning(std::move(copied.warning),"the unnamed file was kept because durability could not be confirmed");
        return copied;
    } catch (const SaveCancelled&) { throw; }
    catch (const std::exception& e) {
        // SQLite interrupts the private staging statements on cancellation.
        checkSaveCancellation(stop);
        CopyState failed{false, e.what()};
        if (const auto* database = dynamic_cast<const SQLite::Exception*>(&e))
            failed.diskFull = (database->getErrorCode() & 0xff) == SQLITE_FULL;
        else if (const auto* system = dynamic_cast<const std::system_error*>(&e))
            failed.diskFull = media::outOfDiskSpace(system->code());
        return failed;
    }
}
StoreFileResult Store::saveAs(const std::filesystem::path& output,StoreFileCollision collision,
                              const media::FileIdentity* expectedTarget) {
    return saveAsImpl(output,collision,StoreSaveKind::saveAs,expectedTarget);
}
StoreFileResult Store::saveUntitledAs(const std::filesystem::path& output,StoreFileCollision collision,
                                      const media::FileIdentity* expectedTarget) {
    return saveAsImpl(output,collision,StoreSaveKind::firstSave,expectedTarget);
}
StoreFileResult Store::saveAsImpl(const std::filesystem::path& output,StoreFileCollision collision,StoreSaveKind kind,
                                  const media::FileIdentity* expectedTarget) {
    if (audio::onAudioThread) return {false, {}, {}};
    const FileSaveAdmission admission(fileLease_);
    if (!admission) return {false, kExportFileSaveRefusal, {}};
    StoreFileSave job;
    auto prepared = prepareFileSave(output, kind, job, collision, expectedTarget);
    if (!prepared.ok) return prepared;
    auto written = job.write();
    if (!written.ok) return written;
    auto result = adoptFileSave(job);
    if (result.ok) result.warning = joinedWarning(std::move(result.warning), job.closeReplacedProject());
    return result;
}

StoreFileResult Store::adoptFileSave(StoreFileSave& job) {
    if (audio::onAudioThread || !job.data_ ||
        (job.data_->kind != StoreSaveKind::saveAs && job.data_->kind != StoreSaveKind::firstSave) ||
        !job.data_->copy || !job.data_->copy->ok || job.data_->retired)
        return {false, "save job has no published replacement", {}};
    if (closed_ || !db_ || detail::appliedSourceStore(job.data_->owner) != this || detail::appliedDispatchActive(*this))
        return {false, "copy saved but the original project is no longer active", job.data_->copy->warning};
    const FileSaveAdmission admission(fileLease_);
    if (!admission) return {false, kExportFileSaveRefusal, "copy saved; original project remains active"};
    if (!sqlite3_get_autocommit(db_->getHandle()) || sqlite3_next_stmt(db_->getHandle(), nullptr))
        return {false, "copy saved but database transactions or statements are still open", job.data_->copy->warning};
    auto change = gesture::detail::beginSourceChange(*this);
    if (!change.status.ok()) return {false, change.status.message, "copy saved; original project remains active"};
    auto switched = switchToCopy(job.data_->target, *job.data_->copy, change.permit, job.data_->retired, &job);
    job.data_->sourceChanged = !switched.ok && switched.error == kSourceChangedBeforeSwitch;
    return switched;
}

StoreFileResult Store::switchToCopy(const fs::path& output, const CopyState& copied,
    gesture::detail::NavigationPermit& permit, std::unique_ptr<Store>& retired, const StoreFileSave* pending) {
    StoreFileResult saved{true, {}, copied.warning};
    std::unique_ptr<Store> replacement;
    std::unique_ptr<SQLite::Database> admission;
    std::optional<SQLite::Transaction> writerGate;
    std::function<bool()> cleanup;
    try {
        if (pending) {
            const auto& source = *pending->data_;
            // Refuse a competing writer immediately without changing the
            // active Store's normal busy timeout or transaction state, and
            // check the source before opening the copy so a stale copy keeps
            // its published bytes and digest intact for RetryOwnCopy.
            if (!readOnly_) {
                admission = std::make_unique<SQLite::Database>(media::pathUtf8(source.sourcePath), SQLite::OPEN_READWRITE, 0);
                writerGate.emplace(*admission, SQLite::TransactionBehavior::IMMEDIATE);
            }
            const auto applied = appliedSource(*this);
            const auto stamp = gesture::detail::storeWriteStamp(*this);
            if (!source.owner.sameConnection(applied) || source.sequence != applied.sequence() ||
                !stamp || source.stamp != *stamp || !fileLease_ ||
                fileLease_->identity() != source.sourceIdentity || !pathHasIdentity(source.sourcePath, source.sourceIdentity))
                return {false, kSourceChangedBeforeSwitch, copied.warning};
        }
        StoreError error{};
        replacement=Store::open(fs::absolute(output),error);
        if(!replacement || error!=StoreError::Ok || replacement->readOnly())
            return {false,"copy saved but could not switch projects: "+
                (replacement && !replacement->upgradeRefusal().empty() ? replacement->upgradeRefusal()
                                                                       : std::string(toString(error))),{}};
        if(!copied.identity || !replacement->fileLease_ || replacement->fileLease_->identity()!=*copied.identity)
            return {false,"copy saved but destination changed before switching",copied.warning};
        detail::prepareAppliedReplacement(*replacement,*this);
        if (pending && !pathHasIdentity(output, *copied.identity))
            return {false, "copy saved but destination changed before switching", copied.warning};
        auto sourceLease = pending && pending->data_->kind == StoreSaveKind::firstSave && copied.durable
            ? fileLease_ : nullptr;
        if(sourceLease) {
            const auto& oldFolder = pending->data_->sourceFolder;
            const bool privateFolder = oldFolder.filename() == path_.stem();
            const auto permanentCleanupError = [](const std::error_code& code) noexcept {
                if (code == std::errc::state_not_recoverable) return true;
#if defined(_WIN32)
                // Win32 ERROR_SHARING_VIOLATION (32) and ERROR_LOCK_VIOLATION (33) can compare equal to
                // permission_denied in MSVC's system_category yet clear once another reader closes the file.
                if (code.category() == std::system_category() && (code.value() == 32 || code.value() == 33))
                    return false;
#endif
                return code == std::errc::permission_denied ||
                       code == std::errc::operation_not_permitted ||
                       code == std::errc::read_only_file_system;
            };
            cleanup=[sourceLease=std::move(sourceLease),oldFolder,privateFolder,permanentCleanupError,
                              sourceRevision=pending->data_->sourceRevision, files=copied.originalMedia]() mutable {
                std::error_code cleanupError;
                if(sourceLease) {
                    if(const auto readyError=projectDestinationReady(sourceLease->path()))
                        return permanentCleanupError(readyError);
                    const auto validate=[&]() -> std::error_code {
                        if(const auto sidecars=projectDestinationReady(sourceLease->path()))return sidecars;
                        SQLite::Database source(media::pathUtf8(sourceLease->path()),SQLite::OPEN_READONLY);
                        if(readRevision(source)!=sourceRevision)return std::make_error_code(std::errc::state_not_recoverable);
                        return {};
                    };
                    if(!sourceLease->removeCreated(cleanupError,validate)){
                        // A durable edit appeared since the backup, or the folder cannot be written.
                        return permanentCleanupError(cleanupError);
                    }
                    sourceLease.reset();
                }
                for(auto file=files.begin();file!=files.end();) {
                    const auto path=oldFolder/file->first;
                    cleanupError.clear();
#if defined(_WIN32)
                    cleanupError=media::removePublishedFile(path,file->second.identity);
#else
                    // Linux and macOS only remove owned recordings in the app-created Untitled folder.
                    if(privateFolder)
                        cleanupError=media::removePublishedFile(path,file->second.identity,file->second.digest);
#endif
                    if(permanentCleanupError(cleanupError)) {
                        // A different file, link, special file, or unwritable/read-only folder:
                        // keep it untouched and retire the entry so later retries never re-hash it.
                        file=files.erase(file);
                        continue;
                    }
                    if(cleanupError && cleanupError!=std::errc::no_such_file_or_directory){++file;continue;}
                    if(privateFolder) {
                        for(auto parent=path.parent_path();parent!=oldFolder;parent=parent.parent_path()){
                            if(!fs::remove(parent,cleanupError) || cleanupError)break;
                        }
                    }
                    file=files.erase(file);
                }
                if(privateFolder && files.empty())fs::remove(oldFolder,cleanupError);
                return files.empty();
            };
        }
    } catch(const std::exception& exception) {
        return {false,"copy saved but could not switch projects: "+std::string(exception.what()),{}};
    }
    const auto finished=gesture::detail::finishSourceChange(permit);
    if(!finished.ok())return {false,finished.message,"copy saved; original project remains active"};
    gesture::detail::invalidateSource(*this);
    detail::invalidateAppliedDomain(*this,AppliedSourceInvalidation::Replaced);
    db_.swap(replacement->db_);path_.swap(replacement->path_);
    fileLease_.swap(replacement->fileLease_);
    appliedDomain_.swap(replacement->appliedDomain_);
    gestureDomain_.swap(replacement->gestureDomain_);
    detail::rebindAppliedDomain(*this);
    std::swap(readOnly_,replacement->readOnly_);std::swap(major_,replacement->major_);std::swap(minor_,replacement->minor_);
    std::swap(synchronizedLocation_,replacement->synchronizedLocation_);
    upgradedFrom_.swap(replacement->upgradedFrom_);lastError_.clear();
    upgradeRefusal_.swap(replacement->upgradeRefusal_);
    upgradeRefusalCause_.swap(replacement->upgradeRefusalCause_);
    if (cleanup) {
        untitledCleanupReady_ = false;
        untitledCleanup_ = std::move(cleanup);
    }
    retired = std::move(replacement);
    // The separate writer gate rolls back before the retired handle can be
    // sent to a cleanup worker.
    return saved;
}
std::function<bool()> Store::takeUntitledCleanup() noexcept {
    return std::exchange(untitledCleanup_, {});
}
void Store::restoreUntitledCleanup(std::function<bool()> cleanup) noexcept {
    untitledCleanup_ = std::move(cleanup);
    untitledCleanupReady_ = static_cast<bool>(untitledCleanup_);
}
void Store::finishUntitledSave() noexcept {
    untitledCleanupReady_=true;
    try {
        if(untitledCleanup_ && untitledCleanup_())untitledCleanup_={};
    } catch(...) {}
}
}

namespace adi {
// SC-143. Assemble only the selected material in a private project. Collection
// rewrites its history too. First Save publishes the media and file together
// with the usual collision and rollback rules.
StoreFileResult library::save(const Item &item, const std::filesystem::path &destination) {
    try {
        // The open song reports its folder with links resolved, the chosen
        // destination may not (/var is a link to /private/var on a Mac).
        const auto physical = [](const fs::path &folder) {
            std::error_code ec;
            auto resolved = fs::weakly_canonical(folder, ec);
            return ec ? folder.lexically_normal() : resolved;
        };
        const auto inSourceFolder = [&] {
            return localPath(destination.lexically_relative(item.folder)) ||
                   localPath((physical(destination.parent_path()) / destination.filename())
                                 .lexically_relative(physical(item.folder)));
        };
        const auto moved = [&] {
            return !item.sourceProject.empty() && inSourceFolder() &&
                   (!item.sourceIdentity || !pathHasIdentity(item.sourceProject, *item.sourceIdentity));
        };
        if (moved()) return {false, kProjectMoved, {}};
        const Stage stage(destination.parent_path());
        StoreError error{};
        auto project = Store::create(stage.path / "library.adi", error);
        if (!project)
            return {false, toString(error), {}};
        {
            SQLite::Statement title(project->db(), "UPDATE project SET name=? WHERE id=1");
            title.bind(1, media::pathUtf8(destination.stem()));
            title.exec();
        }
        // Collect below owns the copy and its portable library filename.
        const auto result = commit(*project, prepare(*project, item, 0, 0, 0, 48000., false), Actor::User);
        if (!result.ok)
            return {false, result.error, {}};
        const auto collected = project->collectAllAndSave();
        if (!collected.ok)
            return collected;
        if (moved()) return {false, kProjectMoved, {}};
        return project->saveUntitledAs(destination, StoreFileCollision::ShareLibraryMedia);
    } catch (const std::exception &e) {
        return {false, e.what(), {}};
    }
}
bool Store::projectFileMoved() const noexcept {
    if (!db_ || closed_) return true;
    int moved = 0;
    if (sqlite3_file_control(db_->getHandle(), "main", SQLITE_FCNTL_HAS_MOVED, &moved) == SQLITE_OK && moved)
        return true;
    if (!fileLease_) return false;
    try {
        const auto* name = sqlite3_db_filename(db_->getHandle(), "main");
        return !name || !*name || !pathHasIdentity(media::pathFromUtf8(name), fileLease_->identity()) ||
               !pathHasIdentity(fileLease_->path(), fileLease_->identity());
    } catch (...) {
        return true;
    }
}
StoreFileResult Store::collectAllAndSave() {
    if(detail::appliedDispatchActive(*this))return {false,"reentrant collection during applied-batch delivery",{}};
    media::detail::PublishedRollback files;
    try {
        if(closed_ || !db_)return {false,"project is closed",{}};
        if(readOnly_ || major_!=kSchemaMajor)return {false,"project is read-only or unsupported",{}};
        if(projectFileMoved())return {false,kProjectMoved,{}};
        if(!sqlite3_get_autocommit(db_->getHandle()) || sqlite3_next_stmt(db_->getHandle(),nullptr))
            return {false,"finish database transactions and statements before collecting",{}};
        if(db_->execAndGet("SELECT count(*) FROM media_files WHERE embedded<>0").getInt64()!=0 ||
           db_->execAndGet("SELECT count(*) FROM media_blobs").getInt64()!=0)
            return {false,"extract legacy embedded media before collecting",{}};
        // Hold a write transaction across resolution/copying so a second writer
        // cannot append media between the gather and location update passes.
        db_->exec("BEGIN IMMEDIATE");
        struct Transaction {
            SQLite::Database& db;bool committed=false;
            ~Transaction(){if(!committed)try{db.exec("ROLLBACK");}catch(...) {}}
        } transaction{*db_};
        std::map<std::string,std::vector<Payload>> candidates;
        visitPaths(*db_,[&](Payload& paths,const std::string& original,const std::string& hash){
            if(hash.size()!=64 || hash.find_first_not_of("0123456789abcdef")!=std::string::npos)
                throw std::runtime_error("invalid media hash in pool or history");
            auto row=paths;row["orig_name"]=original;row["hash_blake3"]=hash;
            candidates[hash].push_back(std::move(row));return false;
        },false);
        const auto folder=media::projectFolder(*this),audio=folder/"audio";
        struct Source {
            std::string hash;
            fs::path path;
            std::string original;
        };
        std::vector<Source> sources;
        std::map<std::string,std::string> locations;
        // Resolve before publishing any new basename that a later source
        // might otherwise pick up through resolveMedia's audio/ fallback.
        for (const auto& [hash, rows] : candidates) {
            std::string error;
            fs::path source;
            std::string original;
            for (const auto& row : rows) {
                if (original.empty()) original = row.at("orig_name").get<std::string>();
                const auto candidate = media::resolveMedia(folder, row, error);
                if (candidate.empty()) continue;
                if (source.empty()) source = candidate;
                // A relink's inverse can point outside even though a later
                // capture already owns this digest. Prefer the owned file.
                if (const auto rel = media::ownedSampleRelative(folder, candidate, hash)) {
                    locations[hash] = media::pathUtf8(*rel);
                    break;
                }
            }
            if (locations.contains(hash)) continue;
            if (source.empty()) throw std::runtime_error(error);
            if (original.empty()) original = media::pathUtf8(source.filename());
            sources.push_back({hash, std::move(source), std::move(original)});
        }
        if(!sources.empty()) {
            if(fs::is_symlink(fs::symlink_status(audio)))throw std::runtime_error("audio/ must not be a symlink");
            if(projectFileMoved())throw std::runtime_error(kProjectMoved);
            fs::create_directory(audio);
            CollectionNames names;
            for (const auto& item : fs::directory_iterator(audio)) {
                const auto [found, inserted] = names.try_emplace(collectionNameKey(item.path().filename()), item.path());
                if (!inserted)
                    found->second.clear(); // existing ambiguities are left alone
            }
            Stage stage(audio);
            for (const auto& [hash, path, original] : sources) {
                const auto target = publishCollectedMedia(audio, stage.path, path, original, hash, names, files);
                locations[hash] = media::pathUtf8(target.lexically_relative(folder));
            }
        }
        visitPaths(*db_,[&](Payload& paths,const std::string&,const std::string& hash){
            const auto before=paths;
            paths["rel_path"]=locations.at(hash);paths["abs_path_hint"]=nullptr;paths["missing"]=0;
            if(paths.contains("embedded"))paths["embedded"]=0;
            return paths!=before;
        },true);
        if(projectFileMoved())throw std::runtime_error(kProjectMoved);
        db_->exec("COMMIT");transaction.committed=true;files.committed=true;
        const auto status=sqlite3_wal_checkpoint_v2(db_->getHandle(),nullptr,SQLITE_CHECKPOINT_PASSIVE,nullptr,nullptr);
        return {true,{},status==SQLITE_OK?std::string{}:std::string("collection saved; WAL checkpoint is pending")};
    }catch(const std::exception& e){return {false,e.what(),files.rollback()};}
}
StoreFileResult Store::collectAndExport(const std::filesystem::path& output, bool keepUndoHistory) const {
    if(closed_ || !db_)return {false,"project is closed",{}};
    if(!sqlite3_get_autocommit(db_->getHandle()))return {false,"finish the current transaction before exporting",{}};
    const auto result=media::collectExport(media::projectFolder(*this)/path_.filename(),output,{},keepUndoHistory);
    return {result.ok,result.error,result.warning};
}
}

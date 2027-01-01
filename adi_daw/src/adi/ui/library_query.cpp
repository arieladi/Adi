// SPDX-License-Identifier: AGPL-3.0-or-later
#include "library_query.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/schema_trigger.hpp"
#include "adi/store.hpp"
#include "adi/ui/plugin_listing.hpp"
#include <utf8proc.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <utility>

namespace adi::ui {
namespace {
constexpr std::size_t kMaxGramBytes = 3;
std::uint32_t addGramByte(std::uint32_t key, char byte) {
    return (key << 8U) | static_cast<std::uint32_t>(static_cast<unsigned char>(byte));
}
std::string folded(std::string_view text) {
    if (text.empty())
        return {};
    bool asciiOnly = true;
    for (const char c : text)
        if (static_cast<unsigned char>(c) >= 0x80U) {
            asciiOnly = false;
            break;
        }
    if (asciiOnly) {
        std::string out(text.size(), '\0');
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            out[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
        }
        return out;
    }
    if (text.size() <= static_cast<std::size_t>(std::numeric_limits<utf8proc_ssize_t>::max())) {
        utf8proc_uint8_t *data = nullptr;
        constexpr auto options = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD);
        const auto length = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t *>(text.data()),
                                         static_cast<utf8proc_ssize_t>(text.size()), &data, options);
        const std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> owned(data, &std::free);
        if (length >= 0)
            return {reinterpret_cast<const char *>(data), static_cast<std::size_t>(length)};
    }
    // Keep bytes from names supplied by plug-ins even if their text is malformed UTF-8.
    std::string bytes(text);
    for (auto &byte : bytes)
        if (byte >= 'A' && byte <= 'Z')
            byte = static_cast<char>(byte + ('a' - 'A'));
    return bytes;
}
bool isWhitespace(utf8proc_int32_t codepoint) {
    if (codepoint < 128)
        return codepoint == ' ' || (codepoint >= '\t' && codepoint <= '\r');
    const auto category = utf8proc_category(codepoint);
    return category == UTF8PROC_CATEGORY_ZS || category == UTF8PROC_CATEGORY_ZL ||
           category == UTF8PROC_CATEGORY_ZP || codepoint == 0x85;
}
bool isProjectTemplate(const std::filesystem::path &path) {
    try {
        SQLite::Database db(media::pathUtf8(path), SQLite::OPEN_READONLY);
        detail::hardenProjectDatabase(db);
        db.exec("PRAGMA query_only = ON");
        if (db.execAndGet("PRAGMA application_id").getInt() != kApplicationId ||
            db.execAndGet("PRAGMA user_version").getInt() / 1000 <= 0)
            return false;
        if (detail::hasUntrustedViewsOrTriggers(db))
            return false;
        SQLite::Statement meta(db, "PRAGMA main.table_list('adi_meta')");
        if (!meta.executeStep() || meta.getColumn(2).getString() != "table")
            return false;
        return db.execAndGet("SELECT EXISTS(SELECT 1 FROM main.adi_meta "
                             "WHERE key='project_template' AND value='1')").getInt() != 0;
    } catch (const std::exception &) {
        // A damaged or unavailable song cannot be offered as a template.
        return false;
    }
}
} // namespace

LibraryQuery::LibraryQuery(std::string_view text) {
    const auto foldedText = folded(text);
    std::size_t start = 0;
    for (std::size_t pos = 0; pos < foldedText.size();) {
        utf8proc_int32_t codepoint = -1;
        const auto remaining = std::min<std::size_t>(foldedText.size() - pos, 4);
        const auto length = utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t *>(foldedText.data() + pos),
                                             static_cast<utf8proc_ssize_t>(remaining), &codepoint);
        const auto width = static_cast<std::size_t>(std::max<utf8proc_ssize_t>(length, 1));
        if (isWhitespace(codepoint)) {
            if (start < pos)
                words_.emplace_back(foldedText, start, pos - start);
            start = pos + width;
        }
        pos += width;
    }
    if (start < foldedText.size())
        words_.emplace_back(foldedText, start);
}

bool LibraryQuery::matches(std::string_view name, std::string_view other) const {
    if (empty())
        return true;
    return matchesFolded(folded(name), folded(other));
}

bool LibraryQuery::matchesFolded(std::string_view name, std::string_view other) const {
    return std::ranges::all_of(words_, [name, other](const auto &word) {
        return name.find(word) != std::string_view::npos || other.find(word) != std::string_view::npos;
    });
}

namespace {
struct NativeStringHash {
    using is_transparent = void;
    std::size_t operator()(std::basic_string_view<std::filesystem::path::value_type> sv) const noexcept {
        return std::hash<std::basic_string_view<std::filesystem::path::value_type>>{}(sv);
    }
};
bool hasDotSegment(std::basic_string_view<std::filesystem::path::value_type> sv) noexcept {
    using Char = std::filesystem::path::value_type;
    std::size_t pos = 0;
    while (pos < sv.size()) {
        std::size_t end = pos;
        while (end < sv.size() && sv[end] != static_cast<Char>('/') && sv[end] != static_cast<Char>('\\'))
            ++end;
        const auto len = end - pos;
        if (len == 0 || (len == 1 && sv[pos] == static_cast<Char>('.')) ||
            (len == 2 && sv[pos] == static_cast<Char>('.') && sv[pos + 1] == static_cast<Char>('.')))
            return true;
        pos = end + 1;
    }
    return false;
}
} // namespace

BrowserLibrarySnapshot::BrowserLibrarySnapshot(LibraryListing listing) : listing_(std::move(listing)) {
    const auto fileCount = listing_.files.size();
    foldedNames_.reserve(fileCount);
    paths_.reserve(fileCount);
    postings_.reserve(std::min<std::size_t>(fileCount * 2 + 256, 131072));
    bool allAsciiNames = true;
    for (std::size_t i = 0; i < fileCount; ++i) {
        const auto idx = static_cast<std::uint32_t>(i);
        const auto &file = listing_.files[i];
        if (file.kind == LibraryFile::Kind::Project)
            hasProjects_ = true;
        else if (file.kind == LibraryFile::Kind::Groove)
            hasGrooves_ = true;
        if (allAsciiNames)
            for (const char c : file.name)
                if (static_cast<unsigned char>(c) >= 0x80U) {
                    allAsciiNames = false;
                    break;
                }
        paths_.push_back({std::filesystem::hash_value(file.path), idx});
        const auto &name = foldedNames_.emplace_back(folded(file.name));
        const auto nameSize = name.size();
        for (std::size_t start = 0; start < nameSize; ++start) {
            const auto b0 = static_cast<unsigned char>(name[start]);
            auto &p1 = bytePostings_[b0];
            if (p1.empty() || p1.back() != idx)
                p1.push_back(idx);
            if (start + 1 < nameSize) {
                // A leading 1 distinguishes grams of different widths, even for non-ASCII names.
                std::uint32_t key = addGramByte(addGramByte(1U, name[start]), name[start + 1]);
                auto &p2 = postings_[key];
                if (p2.empty() || p2.back() != idx)
                    p2.push_back(idx);
                if (start + 2 < nameSize) {
                    key = addGramByte(key, name[start + 2]);
                    auto &p3 = postings_[key];
                    if (p3.empty() || p3.back() != idx)
                        p3.push_back(idx);
                }
            }
        }
    }
    std::sort(paths_.begin(), paths_.end(), [](const PathEntry &a, const PathEntry &b) {
        return a.hash < b.hash || (a.hash == b.hash && a.index < b.index);
    });
    if (allAsciiNames && fileCount > 0) {
        std::vector<std::uint32_t> order(fileCount);
        for (std::size_t i = 0; i < fileCount; ++i)
            order[i] = static_cast<std::uint32_t>(i);
        const auto *foldedData = foldedNames_.data();
        std::sort(order.begin(), order.end(), [foldedData](std::uint32_t a, std::uint32_t b) {
            return foldedData[a] < foldedData[b];
        });
        nameRanks_.resize(fileCount);
        std::uint32_t rank = 0;
        nameRanks_[order[0]] = 0;
        for (std::size_t i = 1; i < fileCount; ++i) {
            if (foldedData[order[i]] != foldedData[order[i - 1]])
                ++rank;
            nameRanks_[order[i]] = rank;
        }
        maxNameRank_ = rank;
    }
    // A file deduplicated by the library index may belong to several overlapping Places.
    // Keep their path-based membership here, so changing the query never compares paths.
    using PathChar = std::filesystem::path::value_type;
    using PathString = std::filesystem::path::string_type;
    using PathView = std::basic_string_view<PathChar>;
    for (const auto &place : listing_.places) {
        if (place.volumeId.empty())
            continue;
        auto &scope = places_[place.volumeId];
        scope.ordered.clear();
        scope.contains.assign(fileCount, 0);
        scope.folders.clear();
        if (place.root.empty())
            continue;
        scope.folders.emplace_back();
        std::unordered_map<std::filesystem::path, std::size_t, LibraryPathHash> folders{{{}, 0}};
        std::unordered_map<PathString, std::size_t, NativeStringHash, std::equal_to<>> fastParents{{{}, 0}};
        std::vector<std::string> folderSortKeys(1);
        const auto folderIndex = [&](auto &&self, const std::filesystem::path &path) -> std::size_t {
            if (const auto found = folders.find(path); found != folders.end())
                return found->second;
            const auto parent = self(self, path.parent_path());
            auto name = library::detail::scanName(path.filename());
            if (!name) {
                folders.emplace(path, parent);
                return parent;
            }
            const auto index = scope.folders.size();
            folders.emplace(path, index);
            folderSortKeys.push_back(folded(*name));
            scope.folders.push_back({path, std::move(*name), {}, {}});
            scope.folders[parent].children.push_back(index);
            return index;
        };
        for (const auto &directory : place.directories)
            if (!directory.empty() && !directory.has_root_path() && directory != "." && *directory.begin() != "..")
                folderIndex(folderIndex, directory);

        PathString rootPrefix = place.root.native();
        while (rootPrefix.size() > 1 &&
               (rootPrefix.back() == static_cast<PathChar>('/') || rootPrefix.back() == static_cast<PathChar>('\\')))
            rootPrefix.pop_back();
        const bool fastPrefixOk = !rootPrefix.empty() && place.root == place.root.lexically_normal();
        const bool isRootSlash = rootPrefix.size() == 1 &&
                                 (rootPrefix[0] == static_cast<PathChar>('/') || rootPrefix[0] == static_cast<PathChar>('\\'));
        static constexpr PathChar kTemplatesPrefix[] = {
            'T', 'e', 'm', 'p', 'l', 'a', 't', 'e', 's', '\0'
        };
        const PathView templatesWord{kTemplatesPrefix, 9};

        for (std::size_t i = 0; i < fileCount; ++i) {
            const auto idx = static_cast<std::uint32_t>(i);
            auto &file = listing_.files[i];
            if (fastPrefixOk) {
                const auto &native = file.path.native();
                const std::size_t startPos = isRootSlash ? 1 : rootPrefix.size() + 1;
                if (native.size() > startPos &&
                    native.compare(0, rootPrefix.size(), rootPrefix) == 0 &&
                    (isRootSlash || native[rootPrefix.size()] == static_cast<PathChar>('/') ||
                     native[rootPrefix.size()] == static_cast<PathChar>('\\'))) {
                    const PathView relView{native.data() + startPos, native.size() - startPos};
                    if (!hasDotSegment(relView)) {
                        if (place.userLibrary && file.kind == LibraryFile::Kind::Project &&
                            relView.size() > templatesWord.size() &&
                            relView.compare(0, templatesWord.size(), templatesWord) == 0 &&
                            (relView[templatesWord.size()] == static_cast<PathChar>('/') ||
                             relView[templatesWord.size()] == static_cast<PathChar>('\\'))) {
                            file.projectTemplate = isProjectTemplate(file.path);
                        }
                        scope.ordered.push_back(idx);
                        scope.contains[i] = 1;
                        std::size_t lastSep = PathView::npos;
                        for (std::size_t p = relView.size(); p-- > 0;)
                            if (relView[p] == static_cast<PathChar>('/') || relView[p] == static_cast<PathChar>('\\')) {
                                lastSep = p;
                                break;
                            }
                        const PathView parentView = lastSep == PathView::npos ? PathView{} : relView.substr(0, lastSep);
                        std::size_t parentIdx = 0;
                        if (!parentView.empty()) {
                            if (const auto cached = fastParents.find(parentView); cached != fastParents.end()) {
                                parentIdx = cached->second;
                            } else {
                                parentIdx = folderIndex(folderIndex, std::filesystem::path(parentView));
                                fastParents.emplace(PathString(parentView), parentIdx);
                            }
                        }
                        scope.folders[parentIdx].files.push_back(i);
                        continue;
                    }
                }
            }
            const auto relative = file.path.lexically_relative(place.root);
            if (!relative.empty() && relative != "." && *relative.begin() != "..") {
                // Read only candidate files, once on the indexing worker. A regular song next
                // to a template still opens as a regular song.
                if (place.userLibrary && *relative.begin() == "Templates" && file.kind == LibraryFile::Kind::Project)
                    file.projectTemplate = isProjectTemplate(file.path);
                scope.ordered.push_back(idx);
                scope.contains[i] = 1;
                const auto parent = folderIndex(folderIndex, relative.parent_path());
                scope.folders[parent].files.push_back(i);
            }
        }
        for (auto &folder : scope.folders)
            std::sort(folder.children.begin(), folder.children.end(), [&](std::size_t a, std::size_t b) {
                if (folderSortKeys[a] != folderSortKeys[b])
                    return folderSortKeys[a] < folderSortKeys[b];
                return scope.folders[a].name < scope.folders[b].name;
            });
    }
}

std::span<const BrowserLibrarySnapshot::Folder> BrowserLibrarySnapshot::folders(const std::string &volume) const noexcept {
    if (const auto place = places_.find(volume); place != places_.end())
        return place->second.folders;
    return {};
}

void BrowserLibrarySnapshot::appendFiles(const LibraryQuery &query, const std::string *volume,
                                         std::vector<const LibraryFile *> &results, FileFilter fileFilter,
                                         std::size_t maxResults) const {
    const PlaceFiles *scope = nullptr;
    if (volume != nullptr) {
        const auto found = places_.find(*volume);
        if (found == places_.end())
            return;
        scope = &found->second;
    }

    const auto accepts = [fileFilter](const LibraryFile &file) noexcept {
        if (fileFilter == FileFilter::Templates) return file.projectTemplate;
        if (fileFilter == FileFilter::Tunings)
            return file.kind == LibraryFile::Kind::Tuning;
        return fileFilter == FileFilter::All || file.isSample();
    };
    const LibraryFile *const filesData = listing_.files.data();
    std::size_t added = 0;
    if (query.empty()) {
        if (scope != nullptr) {
            const auto count = scope->ordered.size();
            results.reserve(results.size() + (maxResults > 0 ? std::min(count, maxResults) : count));
            for (const auto i : scope->ordered) {
                if (accepts(filesData[i])) {
                    results.push_back(&filesData[i]);
                    if (maxResults > 0 && ++added >= maxResults)
                        break;
                }
            }
        } else {
            const auto count = listing_.files.size();
            results.reserve(results.size() + (maxResults > 0 ? std::min(count, maxResults) : count));
            for (const auto &file : listing_.files) {
                if (accepts(file)) {
                    results.push_back(&file);
                    if (maxResults > 0 && ++added >= maxResults)
                        break;
                }
            }
        }
        return;
    }

    const FileIndices *shortest = nullptr;
    for (const std::string_view word : query.words_) {
        const auto gramSize = std::min(kMaxGramBytes, word.size());
        if (gramSize == 1) {
            const auto &posting = bytePostings_[static_cast<unsigned char>(word[0])];
            if (posting.empty())
                return;
            if (shortest == nullptr || posting.size() < shortest->size())
                shortest = &posting;
            continue;
        }
        for (std::size_t start = 0; start <= word.size() - gramSize; ++start) {
            std::uint32_t key = 1;
            for (std::size_t k = 0; k < gramSize; ++k)
                key = addGramByte(key, word[start + k]);
            const auto found = postings_.find(key);
            if (found == postings_.end())
                return;
            if (shortest == nullptr || found->second.size() < shortest->size())
                shortest = &found->second;
        }
    }
    if (shortest == nullptr || shortest->empty())
        return;
    // Every posting follows library order. The rarest gram across the words (or a smaller
    // Place) limits the names to check. A single gram alone already matches exactly.
    const bool scanPlace = scope != nullptr && scope->ordered.size() < shortest->size();
    const auto &candidates = scanPlace ? scope->ordered : *shortest;
    const auto *filter = scanPlace ? nullptr : scope;
    const auto *containsData = filter != nullptr ? filter->contains.data() : nullptr;
    const std::string_view singleWord = query.words_.size() == 1 ? std::string_view(query.words_.front())
                                                                 : std::string_view{};
    const bool exact = !scanPlace && !singleWord.empty() && singleWord.size() <= kMaxGramBytes;
    const std::size_t reserveCount = maxResults > 0 ? std::min(candidates.size(), maxResults) : candidates.size();
    results.reserve(results.size() + reserveCount);
    const std::string *const foldedData = foldedNames_.data();
    const auto *const candData = candidates.data();
    const auto candCount = candidates.size();
    if (exact && containsData == nullptr) {
        if (fileFilter == FileFilter::All) {
            const auto take = maxResults > 0 ? std::min(candCount, maxResults) : candCount;
            for (std::size_t k = 0; k < take; ++k)
                results.push_back(&filesData[candData[k]]);
            return;
        }
        if (fileFilter == FileFilter::Samples) {
            for (std::size_t k = 0; k < candCount; ++k) {
                const auto &file = filesData[candData[k]];
                if (file.kind == LibraryFile::Kind::Audio) {
                    results.push_back(&file);
                    if (maxResults > 0 && ++added >= maxResults)
                        break;
                }
            }
            return;
        }
    }
    for (std::size_t k = 0; k < candCount; ++k) {
        const auto i = candData[k];
        if (containsData != nullptr && containsData[i] == 0)
            continue;
        const auto &file = filesData[i];
        if (!accepts(file))
            continue;
        if (exact) {
            results.push_back(&file);
        } else if (!singleWord.empty()) {
            if (foldedData[i].find(singleWord) == std::string::npos)
                continue;
            results.push_back(&file);
        } else {
            bool allMatch = true;
            const std::string_view foldedName = foldedData[i];
            for (const auto &word : query.words_) {
                if (foldedName.find(word) == std::string_view::npos) {
                    allMatch = false;
                    break;
                }
            }
            if (!allMatch)
                continue;
            results.push_back(&file);
        }
        if (maxResults > 0 && ++added >= maxResults)
            break;
    }
}

const LibraryFile *BrowserLibrarySnapshot::matchingFileAtPath(const std::filesystem::path &path,
                                                              const LibraryQuery &query) const {
    const auto hash = std::filesystem::hash_value(path);
    for (auto candidate = std::ranges::lower_bound(paths_, hash, {}, &PathEntry::hash);
         candidate != paths_.end() && candidate->hash == hash; ++candidate) {
        const auto &file = listing_.files[candidate->index];
        if (file.path == path && query.matchesFolded(foldedNames_[candidate->index]))
            return &file;
    }
    return nullptr;
}

void queryLibrary(const LibraryQuery &query, const LibraryQuerySources &sources, LibraryQueryResults &results,
                  std::size_t maxFiles) {
    results.files.clear();
    results.builtins.clear();
    results.plugins.clear();
    results.presets.clear();
    if (sources.files != nullptr)
        sources.files->appendFiles(query, nullptr, results.files, BrowserLibrarySnapshot::FileFilter::All, maxFiles);
    if (sources.projectSamples != nullptr) {
        const auto sharedCount = results.files.size();
        sources.projectSamples->appendSamples(query, nullptr, results.files);
        if (sharedCount != 0 && sharedCount < results.files.size()) {
            // appendFiles emits shared matches in listing order. Leave that prefix intact until
            // every replacement position has been found, then prefer the project's display names.
            const auto shared = std::span(results.files).first(sharedCount);
            std::unordered_map<std::size_t, const LibraryFile *> replacements;
            auto tail = sharedCount;
            for (auto index = sharedCount; index < results.files.size(); ++index) {
                const auto *project = results.files[index];
                if (const auto *duplicate = sources.files->matchingFileAtPath(project->path, query)) {
                    const auto slot = std::ranges::lower_bound(shared, duplicate);
                    if (slot != shared.end() && *slot == duplicate) {
                        replacements.try_emplace(static_cast<std::size_t>(slot - shared.begin()), project);
                        continue;
                    }
                }
                results.files[tail++] = project;
            }
            for (const auto &[slot, project] : replacements)
                results.files[slot] = project;
            results.files.resize(tail);
        }
    }
    for (const auto &device : sources.builtins)
        if (query.matches(device.name))
            results.builtins.push_back(&device);
    for (const auto &plugin : sources.plugins)
        if (query.matches(plugin.name, plugin.vendor))
            results.plugins.push_back(&plugin);
    if (sources.presets != nullptr)
        for (const auto &[key, presets] : *sources.presets)
            for (const auto &preset : presets)
                if (query.matches(preset.name))
                    results.presets.push_back(&preset);
}
} // namespace adi::ui

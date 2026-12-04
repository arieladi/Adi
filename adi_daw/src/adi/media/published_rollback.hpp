// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "publish_file.hpp"
#include "media_ops.hpp"
#include <vector>
namespace adi::media::detail {
// Private bookkeeping for the two SQL-backed media publication callers.
// Allocate each path record BEFORE publication; filling identity cannot throw.
struct PublishedRollback {
    struct File {
        std::filesystem::path path;
        std::optional<FileIdentity> identity;
        // Captured at publication; POSIX rollback compares it so a reused
        // inode cannot make a new file look like the published one.
        std::optional<FileRevision> revision;
    };
    PublishedRollback()=default;
    PublishedRollback(const PublishedRollback&)=delete;
    PublishedRollback& operator=(const PublishedRollback&)=delete;
    std::vector<File> files;
    bool committed=false;
    static std::error_code remove(const File& file) {
        if(file.revision)return removePublishedFile(file.path,*file.revision);
        if(file.identity)return removePublishedFile(file.path,*file.identity);
        return std::make_error_code(std::errc::state_not_recoverable);
    }
    ~PublishedRollback() {
        if(!committed)for(const auto& file:files)
            if(file.identity || file.revision)(void)remove(file);
    }
    std::string rollback() {
        if(committed)return {};
        std::string warning;
        for(const auto& file:files) {
            const auto error=(file.identity || file.revision)?remove(file):
                std::make_error_code(std::errc::state_not_recoverable);
            if(error) {
                if(!warning.empty())warning+="; ";
                warning+="rollback retained or changed public media: "+pathUtf8(file.path)+" ("+error.message()+")";
            }
        }
        committed=true;return warning;
    }
};
}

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
        std::filesystem::path path{};
        std::optional<FileIdentity> identity{};
        // POSIX: the published file held open since publication, so its inode
        // cannot be reused before rollback decides.
        PublishedFile file{};
    };
    PublishedRollback()=default;
    PublishedRollback(const PublishedRollback&)=delete;
    PublishedRollback& operator=(const PublishedRollback&)=delete;
    std::vector<File> files;
    bool committed=false;
    static std::error_code remove(const File& file) {
#if defined(_WIN32)
        if(file.identity)return removePublishedFile(file.path,*file.identity);
#else
        if(file.file.valid())return removePublishedFile(file.path,file.file);
#endif
        return std::make_error_code(std::errc::state_not_recoverable);
    }
    ~PublishedRollback() {
        if(!committed)for(const auto& file:files)
            if(file.identity || file.file.valid())(void)remove(file);
    }
    std::string rollback() {
        if(committed)return {};
        std::string warning;
        for(const auto& file:files) {
            const auto error=(file.identity || file.file.valid())?remove(file):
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

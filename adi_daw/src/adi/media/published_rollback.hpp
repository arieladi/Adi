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
        // BLAKE3 of the published content, checked inside the private
        // rollback folder so a reused inode cannot remove another file.
        std::string digest{};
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
        if(file.identity && !file.digest.empty())
            return removePublishedFile(file.path,*file.identity,file.digest);
#endif
        return std::make_error_code(std::errc::state_not_recoverable);
    }
    ~PublishedRollback() {
        if(!committed)for(const auto& file:files)
            if(file.identity || !file.digest.empty())(void)remove(file);
    }
    std::string rollback() {
        if(committed)return {};
        std::string warning;
        for(const auto& file:files) {
            const auto error=(file.identity || !file.digest.empty())?remove(file):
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

// SPDX-License-Identifier: GPL-3.0-or-later
#include "blake3.hpp"
#include "publish_file.hpp"
#include "adi/audio/io_audit.hpp"
#include <blake3.h>
#include <array>
#include <cstdio>

namespace adi::media {
namespace {
HashResult finish(const blake3_hasher& hasher) {
    std::array<unsigned char, BLAKE3_OUT_LEN> digest{};
    blake3_hasher_finalize(&hasher, digest.data(), digest.size());
    constexpr char digits[] = "0123456789abcdef";
    std::string hex(digest.size() * 2, '0');
    for (std::size_t i = 0; i < digest.size(); ++i) {
        hex[i * 2] = digits[digest[i] >> 4];
        hex[i * 2 + 1] = digits[digest[i] & 15];
    }
    return {std::move(hex), HashError::none};
}
}
HashResult blake3Bytes(std::span<const std::byte> bytes) noexcept {
    try {
        blake3_hasher hasher;
        blake3_hasher_init(&hasher);
        if (!bytes.empty()) blake3_hasher_update(&hasher, bytes.data(), bytes.size());
        return finish(hasher);
    } catch (...) { return {{}, HashError::resource}; }
}
namespace {
HashResult hashFile(const std::filesystem::path& path,const FileRevision* expected,std::stop_token stop) noexcept {
    try {
        const auto input = openReadStream(path);
        if (!input) return {{},HashError::open};
        std::error_code error;
        if (expected && readOpenFileRevision(input.get(),error)!=*expected) return {{},HashError::read};
        blake3_hasher hasher;
        blake3_hasher_init(&hasher);
        std::array<char,65536> buffer{};
        for (;;) {
            if (stop.stop_requested()) return {{},HashError::cancelled};
            const auto count = std::fread(buffer.data(),1,buffer.size(),input.get());
            if (count) blake3_hasher_update(&hasher,buffer.data(),count);
            if (count!=buffer.size()) break;
        }
        const bool readFailed = !std::feof(input.get()) || std::ferror(input.get());
        if (readFailed || (expected && readOpenFileRevision(input.get(),error)!=*expected))
            return {{},HashError::read};
        return finish(hasher);
    } catch (...) { return {{},HashError::resource}; }
}
}
HashResult blake3File(const std::filesystem::path& path) noexcept { return blake3File(path,{}); }
HashResult blake3File(const std::filesystem::path& path,std::stop_token stop) noexcept {
    return hashFile(path,nullptr,stop);
}
HashResult blake3File(const std::filesystem::path& path,const FileRevision& expected,std::stop_token stop) noexcept {
    if (audio::onAudioThread) return {{},HashError::read};
    if (stop.stop_requested()) return {{},HashError::cancelled};
    return hashFile(path,&expected,stop);
}
} // namespace adi::media

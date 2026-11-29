// SPDX-License-Identifier: GPL-3.0-or-later
#include "zip_writer.hpp"
#include "blake3.hpp"
#include <miniz.h>
#include <utf8proc.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <string>

namespace adi::media {
namespace {
bool validPath(std::string_view name) noexcept {
    if (name.empty() || name.size() > 65535 || name.front() == '/' || name.back() == '/' ||
        name.find_first_of("\\:") != name.npos || name.find('\0') != name.npos) return false;
    while (!name.empty()) {
        const auto end = name.find('/');
        const auto part = name.substr(0, end);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == name.npos) break;
        name.remove_prefix(end + 1);
    }
    return true;
}
struct Input {
    std::ifstream stream;
    mz_uint64 size = 0;
    mz_uint64 read = 0;
    bool failed = false;
    static size_t callback(void* opaque, mz_uint64 offset, void* buffer, size_t size) noexcept {
        auto& self = *static_cast<Input*>(opaque);
        if (offset != self.read || offset > self.size) { self.failed = true; return 0; }
        const auto count = static_cast<std::streamsize>(std::min<mz_uint64>(
            std::min<size_t>(size, 65536), self.size - offset));
        if (count == 0) return 0;
        try {
            self.stream.read(static_cast<char*>(buffer), count);
            if (self.stream.gcount() != count || !self.stream) { self.failed = true; return 0; }
            self.read += static_cast<mz_uint64>(count);
            return static_cast<size_t>(count);
        } catch (...) { self.failed = true; return 0; }
    }
};
}
struct ZipWriter::Impl {
    std::filesystem::path path;
    std::ofstream output;
    mz_zip_archive zip{};
    bool started = false;
    bool finished = false;
    bool writeFailed = false;
    ~Impl() { if (started) mz_zip_writer_end(&zip); }
    static size_t write(void* opaque, mz_uint64 offset, const void* buffer, size_t size) noexcept {
        auto& self = *static_cast<Impl*>(opaque);
        try {
            if (offset > static_cast<mz_uint64>(std::numeric_limits<std::streamoff>::max()) ||
                size > static_cast<size_t>(std::numeric_limits<std::streamsize>::max())) {
                self.writeFailed = true; return 0;
            }
            self.output.seekp(static_cast<std::streamoff>(offset));
            self.output.write(static_cast<const char*>(buffer), static_cast<std::streamsize>(size));
            if (!self.output) { self.writeFailed = true; return 0; }
            return size;
        } catch (...) { self.writeFailed = true; return 0; }
    }
};
bool ZipWriter::fail(ZipError error) noexcept {
    if (error_ == ZipError::none) error_ = error;
    return false;
}
ZipWriter::ZipWriter(const std::filesystem::path& output) noexcept {
    try {
        impl_ = std::make_unique<Impl>();
        impl_->path = output;
        impl_->output.open(output, std::ios::binary | std::ios::trunc);
        if (!impl_->output) { fail(ZipError::open); return; }
        impl_->zip.m_pIO_opaque = impl_.get();
        impl_->zip.m_pWrite = Impl::write;
        // Start ZIP64 deliberately: miniz's automatic promotion can miss an
        // archive crossing 4 GiB through several smaller entries (ADR-0127).
        impl_->started = mz_zip_writer_init_v2(&impl_->zip, 0, MZ_ZIP_FLAG_WRITE_ZIP64) != 0;
        if (!impl_->started) fail(ZipError::archive);
    } catch (...) { fail(ZipError::resource); }
}
ZipWriter::~ZipWriter() = default;
bool ZipWriter::addFile(const std::filesystem::path& source, std::string_view archivePath,
                        ZipCompression compression) noexcept {
    if (error_ != ZipError::none) return false;
    if (!impl_ || impl_->finished) return fail(ZipError::state);
    if (!validPath(archivePath)) return fail(ZipError::invalidPath);
    try {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(source, ec) || ec) return fail(ZipError::open);
        if (std::filesystem::equivalent(source, impl_->path, ec) || ec) return fail(ZipError::invalidPath);
        const std::string name(archivePath);
        Input input;
        input.stream.open(source, std::ios::binary | std::ios::ate);
        if (!input.stream) return fail(ZipError::open);
        const auto end = input.stream.tellg();
        if (end < 0) return fail(ZipError::read);
        input.size = static_cast<mz_uint64>(end);
        input.stream.seekg(0);
        const mz_uint level = compression == ZipCompression::store ? 0u : 6u;
        const bool ok = mz_zip_writer_add_read_buf_callback(&impl_->zip, name.c_str(), Input::callback,
            &input, input.size, nullptr, nullptr, 0, level, nullptr, 0, nullptr, 0) != 0;
        if (input.failed || input.read != input.size) return fail(ZipError::read);
        if (impl_->writeFailed) return fail(ZipError::write);
        if (!ok) return fail(ZipError::archive);
        return true;
    } catch (...) { return fail(ZipError::resource); }
}
bool ZipWriter::finish() noexcept {
    if (error_ != ZipError::none) return false;
    if (!impl_) return fail(ZipError::state);
    if (impl_->finished) return true;
    try {
        const bool ok = mz_zip_writer_finalize_archive(&impl_->zip) != 0;
        if (impl_->writeFailed) return fail(ZipError::write);
        if (!ok) return fail(ZipError::archive);
        impl_->output.flush();
        impl_->output.close();
        if (!impl_->output) return fail(ZipError::write);
        impl_->finished = true;
        return true;
    } catch (...) { return fail(ZipError::write); }
}
namespace {
bool validProofPath(std::string_view path) noexcept {
    if (!validPath(path)) return false;
    while (!path.empty()) {
        utf8proc_int32_t codePoint = 0;
        const auto count = utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(path.data()),
            static_cast<utf8proc_ssize_t>(path.size()), &codePoint);
        if (count <= 0) return false;
        path.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}
bool validDigest(std::string_view digest) noexcept {
    return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == digest.npos;
}

struct StagedArchive {
    std::ifstream stream;
    mz_zip_archive zip{};
    mz_uint64 archiveBytes = 0;
    std::size_t allocationLimit = 0;
    std::stop_token stop;
    bool ready = false;

    ~StagedArchive() { if (ready) mz_zip_reader_end(&zip); }

    void open(const std::filesystem::path& path, std::size_t limit, std::stop_token cancellation) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, error)) || error) return;
        stream.open(path, std::ios::binary | std::ios::ate);
        const auto end = stream.tellg();
        if (end < 0) return;
        archiveBytes = static_cast<mz_uint64>(end);
        allocationLimit = limit;
        stop = cancellation;
        zip.m_pRead = read;
        zip.m_pIO_opaque = this;
        zip.m_pAlloc = allocate;
        zip.m_pRealloc = reallocate;
        zip.m_pFree = release;
        zip.m_pAlloc_opaque = this;
        ready = mz_zip_reader_init(&zip, archiveBytes, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY) != 0;
    }

    ZipVerifyError error() noexcept {
        if (stop.stop_requested()) return ZipVerifyError::cancelled;
        return mz_zip_get_last_error(&zip) == MZ_ZIP_ALLOC_FAILED ? ZipVerifyError::resource
                                                                : ZipVerifyError::archive;
    }

    static std::size_t read(void* opaque, mz_uint64 offset, void* buffer, std::size_t count) noexcept {
        auto& self = *static_cast<StagedArchive*>(opaque);
        if (self.stop.stop_requested() || offset > self.archiveBytes || count > self.archiveBytes - offset ||
            count > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) return 0;
        try {
            self.stream.seekg(static_cast<std::streamoff>(offset));
            self.stream.read(static_cast<char*>(buffer), static_cast<std::streamsize>(count));
            return static_cast<std::size_t>(self.stream.gcount());
        } catch (...) { return 0; }
    }

    static bool withinLimit(void* opaque, std::size_t count, std::size_t bytes) noexcept {
        const auto& self = *static_cast<const StagedArchive*>(opaque);
        return bytes == 0 || count <= self.allocationLimit / bytes;
    }
    static void* allocate(void* opaque, std::size_t count, std::size_t bytes) noexcept {
        return withinLimit(opaque, count, bytes) ? std::malloc(count * bytes) : nullptr;
    }
    static void* reallocate(void* opaque, void* buffer, std::size_t count, std::size_t bytes) noexcept {
        return withinLimit(opaque, count, bytes) ? std::realloc(buffer, count * bytes) : nullptr;
    }
    static void release(void*, void* buffer) noexcept { std::free(buffer); }

    bool matchesLocalHeader(const mz_zip_archive_file_stat& member, std::string_view name) {
        // The central directory is the listing. Require its name, method and flags to
        // agree with the local header at the offset that the extractor will use.
        std::array<unsigned char, 30> header{};
        if (read(this, member.m_local_header_ofs, header.data(), header.size()) != header.size() ||
            header[0] != 0x50 || header[1] != 0x4b || header[2] != 0x03 || header[3] != 0x04) return false;
        const auto little16 = [&](std::size_t offset) {
            return static_cast<unsigned int>(header[offset]) |
                   (static_cast<unsigned int>(header[offset + 1]) << 8);
        };
        const auto nameBytes = little16(26);
        const auto extraBytes = little16(28);
        if (nameBytes != name.size() || little16(6) != member.m_bit_flag || little16(8) != member.m_method)
            return false;
        const auto nameOffset = member.m_local_header_ofs + header.size();
        const auto centralOffset = zip.m_central_directory_file_ofs;
        if (nameOffset > centralOffset || nameBytes + extraBytes > centralOffset - nameOffset)
            return false;
        const auto dataOffset = nameOffset + nameBytes + extraBytes;
        if (member.m_comp_size > centralOffset - dataOffset) return false;
        std::string local(name.size(), '\0');
        return read(this, nameOffset, local.data(), local.size()) == local.size() && local == name;
    }
};

struct ExpectedProof {
    const ZipExpectedEntry* entry;
    std::optional<mz_uint> index;
};

struct DigestInput {
    mz_zip_reader_extract_iter_state* iterator;
    std::uint64_t remaining;
    std::ostream* output;
    static std::ptrdiff_t read(void* context, std::span<char> buffer) {
        auto& input = *static_cast<DigestInput*>(context);
        const auto count = mz_zip_reader_extract_iter_read(input.iterator, buffer.data(), buffer.size());
        if (count > input.remaining) return -1;
        input.remaining -= count;
        if (input.output && count != 0) {
            input.output->write(buffer.data(), static_cast<std::streamsize>(count));
            if (!*input.output) return -1;
        }
        return static_cast<std::ptrdiff_t>(count);
    }
};
} // namespace

ZipVerification verifyStagedZip(const std::filesystem::path& path,
                                std::span<const ZipExpectedEntry> expected,
                                std::stop_token stop) noexcept {
    try {
        if (stop.stop_requested()) return {ZipVerifyError::cancelled, {}};
        // miniz allocates a fixed number of metadata arrays. Bound each allocation using
        // the trusted inventory, with room for ZIP64 records and the inflate iterator.
        std::size_t allocationLimit = 256u * 1024u;
        std::map<std::string_view, ExpectedProof, std::less<>> inventory;
        for (const auto& entry : expected) {
            if (stop.stop_requested()) return {ZipVerifyError::cancelled, {}};
            if (!validProofPath(entry.path)) return {ZipVerifyError::invalidPath, std::string(entry.path)};
            if (!validDigest(entry.blake3)) return {ZipVerifyError::invalidDigest, std::string(entry.path)};
            if (!inventory.try_emplace(entry.path, ExpectedProof{&entry, std::nullopt}).second)
                return {ZipVerifyError::duplicatePath, std::string(entry.path)};
            constexpr std::size_t entryOverhead = 256u;
            if (allocationLimit > std::numeric_limits<std::size_t>::max() - entry.path.size() - entryOverhead)
                return {ZipVerifyError::resource, {}};
            allocationLimit += entry.path.size() + entryOverhead;
        }

        StagedArchive archive;
        archive.open(path, allocationLimit, stop);
        if (!archive.ready) return {archive.error(), {}};
        const auto entryCount = mz_zip_reader_get_num_files(&archive.zip);
        for (mz_uint index = 0; index < entryCount; ++index) {
            if (stop.stop_requested()) return {ZipVerifyError::cancelled, {}};
            const auto filenameBytes = mz_zip_reader_get_filename(&archive.zip, index, nullptr, 0);
            if (filenameBytes == 0) return {archive.error(), {}};
            std::string filename(filenameBytes, '\0');
            if (mz_zip_reader_get_filename(&archive.zip, index, filename.data(), filenameBytes) != filenameBytes)
                return {archive.error(), {}};
            filename.pop_back();
            if (!validProofPath(filename)) return {ZipVerifyError::invalidPath, filename};
            mz_zip_archive_file_stat member{};
            if (!mz_zip_reader_file_stat(&archive.zip, index, &member)) return {archive.error(), filename};
            if (member.m_is_directory) return {ZipVerifyError::invalidPath, filename};
            const auto madeBy = member.m_version_made_by >> 8;
            const auto unixType = (member.m_external_attr >> 16) & 0170000u;
            if ((madeBy == 3 || madeBy == 19) && unixType != 0 && unixType != 0100000u)
                return {ZipVerifyError::invalidPath, filename};
            const auto position = inventory.find(filename);
            if (position == inventory.end()) return {ZipVerifyError::unexpectedEntry, filename};
            auto& proof = position->second;
            if (proof.index) return {ZipVerifyError::duplicatePath, filename};
            proof.index = index;
            if (member.m_uncomp_size != proof.entry->bytes) return {ZipVerifyError::sizeMismatch, filename};
            if (!member.m_is_supported || member.m_is_encrypted || !archive.matchesLocalHeader(member, filename))
                return {ZipVerifyError::archive, filename};
        }

        for (const auto& [name, proof] : inventory) {
            if (!proof.index) return {ZipVerifyError::missingEntry, std::string(name)};
        }
        for (const auto& [name, proof] : inventory) {
            if (stop.stop_requested()) return {ZipVerifyError::cancelled, {}};
            using Iterator = std::unique_ptr<mz_zip_reader_extract_iter_state, decltype(&mz_zip_reader_extract_iter_free)>;
            Iterator iterator(mz_zip_reader_extract_iter_new(&archive.zip, *proof.index, 0),
                              mz_zip_reader_extract_iter_free);
            if (!iterator) return {archive.error(), std::string(name)};
            DigestInput input{iterator.get(), proof.entry->bytes, proof.entry->output};
            const auto digest = detail::blake3Read(&input, DigestInput::read, stop);
            const bool validCrc = mz_zip_reader_extract_iter_free(iterator.release()) != 0;
            if (digest.error == HashError::cancelled) return {ZipVerifyError::cancelled, {}};
            if (digest.error == HashError::resource) return {ZipVerifyError::resource, {}};
            if (!digest || !validCrc || input.remaining != 0) return {archive.error(), std::string(name)};
            if (digest.hex != proof.entry->blake3) return {ZipVerifyError::digestMismatch, std::string(name)};
        }
        return {stop.stop_requested() ? ZipVerifyError::cancelled : ZipVerifyError::none, {}};
    } catch (...) { return {ZipVerifyError::resource, {}}; }
}
} // namespace adi::media

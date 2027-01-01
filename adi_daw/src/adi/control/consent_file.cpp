// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/consent_file.hpp"

#include "adi/appdata.hpp"
#include "adi/audio/io_audit.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#else
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace adi::control::detail {

struct PrivateFileLock {
#if defined(_WIN32)
    PrivateFileLock(HANDLE folder, HANDLE guard) : folder_(folder), guard_(guard) {}
    ~PrivateFileLock() {
        (void)UnlockFile(guard_, 0, 0, 1, 0);
        CloseHandle(guard_);
        CloseHandle(folder_);
    }
#else
    PrivateFileLock(int folder, int guard) : folder_(folder), guard_(guard) {}
    ~PrivateFileLock() {
        (void)::close(guard_);
        (void)::close(folder_);
    }
#endif
    PrivateFileLock(const PrivateFileLock&) = delete;
    PrivateFileLock& operator=(const PrivateFileLock&) = delete;

private:
#if defined(_WIN32)
    HANDLE folder_, guard_;
#else
    int folder_, guard_;
#endif
};

namespace {

namespace fs = std::filesystem;

bool usablePath(const fs::path& file) {
    return file.has_parent_path() && file.has_filename() &&
           file.filename() != "." && file.filename() != "..";
}

template<typename Read>
std::optional<std::string> readBounded(std::size_t maximum, Read read) {
    std::string bytes;
    std::array<char, 4096> block{};
    while (true) {
        const auto count = read(block);
        if (!count || *count > maximum - bytes.size()) return std::nullopt;
        if (*count == 0) return bytes;
        bytes.append(block.data(), *count);
    }
}

fs::path stageName(fs::path name) {
#if defined(_WIN32)
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = ::getpid();
#endif
    static std::atomic<std::uint64_t> sequence{0};
    name += ".stage-" + std::to_string(pid) + "-" +
            std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
    return name;
}

#if defined(_WIN32)

struct NativeFile {
    explicit NativeFile(HANDLE openHandle) : handle(openHandle) {}
    ~NativeFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    NativeFile(const NativeFile&) = delete;
    NativeFile& operator=(const NativeFile&) = delete;
    explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }
    HANDLE handle;
};

bool missing(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

std::error_code lockError(DWORD code) noexcept {
    return {static_cast<int>(code), std::system_category()};
}

// ADI's local data parent may inherit a normal profile ACL. This leaf and its
// files carry an explicit, inheritable DACL for the current user alone.
class PrivateSecurity {
public:
    bool init(std::error_code* error = nullptr) {
        HANDLE rawToken = INVALID_HANDLE_VALUE;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return fail(error, GetLastError());
        const NativeFile token(rawToken);
        DWORD tokenSize = 0;
        if (!GetTokenInformation(token.handle, TokenUser, nullptr, 0, &tokenSize)) {
            const auto code = GetLastError();
            if (code != ERROR_INSUFFICIENT_BUFFER) return fail(error, code);
        }
        if (tokenSize < sizeof(TOKEN_USER)) return fail(error, ERROR_INVALID_DATA);
        token_.resize(tokenSize);
        if (!GetTokenInformation(token.handle, TokenUser, token_.data(), tokenSize, &tokenSize))
            return fail(error, GetLastError());
        user_ = reinterpret_cast<const TOKEN_USER*>(token_.data())->User.Sid;
        const DWORD aclSize = static_cast<DWORD>(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) +
                              GetLengthSid(user_);
        acl_.resize(aclSize);
        auto* acl = reinterpret_cast<ACL*>(acl_.data());
        if (!InitializeAcl(acl, aclSize, ACL_REVISION) ||
            !AddAccessAllowedAceEx(acl, ACL_REVISION, CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE,
                                   FILE_ALL_ACCESS, user_) ||
            !InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorOwner(&descriptor_, user_, FALSE) ||
            !SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE) ||
            !SetSecurityDescriptorControl(&descriptor_, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
            return fail(error, GetLastError());
        attributes_.nLength = static_cast<DWORD>(sizeof(SECURITY_ATTRIBUTES));
        attributes_.lpSecurityDescriptor = &descriptor_;
        return true;
    }

    SECURITY_ATTRIBUTES* attributes() { return &attributes_; }

    bool verifies(HANDLE file, bool directory, std::error_code* error = nullptr) const {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file, &info)) return fail(error, GetLastError());
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
            (!directory && info.nNumberOfLinks != 1)) return fail(error);
        PSID owner = nullptr;
        PACL acl = nullptr;
        struct Descriptor {
            PSECURITY_DESCRIPTOR value = nullptr;
            ~Descriptor() { if (value) LocalFree(value); }
        } desc;
        const auto code = GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                          &owner, nullptr, &acl, nullptr, &desc.value);
        if (code != ERROR_SUCCESS) return fail(error, code);
        if (!owner || !EqualSid(owner, user_) || !acl || acl->AceCount != 1) return fail(error);
        void* rawAce = nullptr;
        if (!GetAce(acl, 0, &rawAce)) return fail(error, GetLastError());
        if (static_cast<const ACE_HEADER*>(rawAce)->AceType != ACCESS_ALLOWED_ACE_TYPE) return fail(error);
        auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(rawAce);
        return EqualSid(&ace->SidStart, user_) != 0 || fail(error);
    }

private:
    static bool fail(std::error_code* error, DWORD code = ERROR_ACCESS_DENIED) noexcept {
        if (error) *error = lockError(code);
        return false;
    }

    std::vector<std::byte> token_, acl_;
    PSID user_ = nullptr;
    SECURITY_DESCRIPTOR descriptor_{};
    SECURITY_ATTRIBUTES attributes_{};
};

constexpr DWORD readShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool makeDirectory(const fs::path& folder, PrivateSecurity& security) {
    if (folder.has_parent_path()) fs::create_directories(folder.parent_path());
    return CreateDirectoryW(folder.c_str(), security.attributes()) || GetLastError() == ERROR_ALREADY_EXISTS;
}

HANDLE openDirectory(const fs::path& folder) {
    // Deny replacing the checked directory while using child paths.
    return CreateFileW(folder.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}

bool canReplace(const fs::path& target, const PrivateSecurity& security) {
    const NativeFile existing(CreateFileW(target.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
                                         readShare, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    return existing ? security.verifies(existing.handle, false) : missing(GetLastError());
}

PrivateFileStatus fileStatus(const fs::path& file) {
    PrivateSecurity security;
    if (!security.init()) return PrivateFileStatus::Unavailable;
    const NativeFile directory(openDirectory(file.parent_path()));
    if (!directory)
        return missing(GetLastError()) ? PrivateFileStatus::Missing : PrivateFileStatus::Unavailable;
    if (!security.verifies(directory.handle, true)) return PrivateFileStatus::Unavailable;
    const NativeFile existing(CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
                                         readShare, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!existing)
        return missing(GetLastError()) ? PrivateFileStatus::Missing : PrivateFileStatus::Unavailable;
    return security.verifies(existing.handle, false) ? PrivateFileStatus::Private : PrivateFileStatus::Unavailable;
}

std::optional<std::string> readFile(const fs::path& file, std::size_t maximum) {
    PrivateSecurity security;
    if (!security.init()) return std::nullopt;
    const NativeFile directory(openDirectory(file.parent_path()));
    if (!directory) return missing(GetLastError()) ? std::optional<std::string>("") : std::nullopt;
    if (!security.verifies(directory.handle, true)) return std::nullopt;

    const NativeFile input(CreateFileW(file.c_str(), GENERIC_READ, readShare, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!input) return missing(GetLastError()) ? std::optional<std::string>("") : std::nullopt;
    if (!security.verifies(input.handle, false)) return std::nullopt;
    return readBounded(maximum, [&](auto& block) -> std::optional<std::size_t> {
        DWORD count = 0;
        if (!ReadFile(input.handle, block.data(), static_cast<DWORD>(block.size()), &count, nullptr))
            return std::nullopt;
        return static_cast<std::size_t>(count);
    });
}

bool writeFile(const fs::path& file, std::string_view contents) {
    const auto folder = file.parent_path();
    PrivateSecurity security;
    if (!security.init() || !makeDirectory(folder, security)) return false;
    const NativeFile directory(openDirectory(folder));
    if (!directory || !security.verifies(directory.handle, true)) return false;

    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const auto stage = folder / stageName(file.filename());
        bool ready = false;
        {
            const NativeFile output(CreateFileW(stage.c_str(), GENERIC_WRITE, 0, security.attributes(),
                                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!output) {
                const auto error = GetLastError();
                if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) continue;
                return false;
            }
            DWORD written = 0;
            ready = WriteFile(output.handle, contents.empty() ? "" : contents.data(),
                              static_cast<DWORD>(contents.size()), &written, nullptr) &&
                    static_cast<std::size_t>(written) == contents.size() && FlushFileBuffers(output.handle);
        }
        if (ready && canReplace(file, security) &&
            MoveFileExW(stage.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        (void)DeleteFileW(stage.c_str());
        return false;
    }
    return false;
}

bool eraseFile(const fs::path& file) {
    PrivateSecurity security;
    if (!security.init()) return false;
    const NativeFile directory(openDirectory(file.parent_path()));
    if (!directory) return missing(GetLastError());
    if (!security.verifies(directory.handle, true) || !canReplace(file, security)) return false;
    return DeleteFileW(file.c_str()) || missing(GetLastError());
}

std::error_code waitForExclusiveLock(HANDLE guard, DWORD timeoutMs) {
    const auto handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!handle) return lockError(GetLastError());
    const NativeFile event(handle);
    OVERLAPPED range{};
    range.hEvent = event.handle;
    // Keep a single pending request in the filesystem's lock queue. A
    // releasing writer cannot win a retry race against a sleeping waiter.
    if (LockFileEx(guard, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &range)) return {};
    const auto requestError = GetLastError();
    if (requestError != ERROR_IO_PENDING) return lockError(requestError);

    DWORD transferred = 0;
    const auto wait = WaitForSingleObject(event.handle, timeoutMs);
    if (wait == WAIT_OBJECT_0) {
        if (GetOverlappedResult(guard, &range, &transferred, FALSE)) return {};
        return lockError(GetLastError());
    }
    const auto error = lockError(wait == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT);

    // CancelIoEx may race with a grant. Drain the request before returning so
    // the OVERLAPPED and event stay alive. Closing the guard releases a late grant.
    (void)CancelIoEx(guard, &range);
    (void)GetOverlappedResult(guard, &range, &transferred, TRUE);
    return error;
}

PrivateFileLockAttempt tryLock(const fs::path& file, bool create, DWORD timeoutMs = 0) {
    const auto folder = file.parent_path();
    PrivateSecurity security;
    std::error_code securityError;
    if (!security.init(&securityError)) return {nullptr, false, securityError};
    if (create && !makeDirectory(folder, security)) return {nullptr, false, lockError(GetLastError())};
    NativeFile directory(openDirectory(folder));
    if (!directory) return {nullptr, false, lockError(GetLastError())};
    if (!security.verifies(directory.handle, true, &securityError)) return {nullptr, false, securityError};

    auto lock = file;
    lock += ".lock";
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (timeoutMs == 0 ? 0u : FILE_FLAG_OVERLAPPED);
    NativeFile guard(CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, security.attributes(),
                                  create ? OPEN_ALWAYS : OPEN_EXISTING, flags, nullptr));
    if (!guard) return {nullptr, false, lockError(GetLastError())};
    if (!security.verifies(guard.handle, false, &securityError)) return {nullptr, false, securityError};
    if (timeoutMs != 0) {
        if (const auto error = waitForExclusiveLock(guard.handle, timeoutMs); error)
            return {nullptr, false, error};
    } else {
        OVERLAPPED range{};
        if (!LockFileEx(guard.handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                        0, 1, 0, &range)) {
            const auto error = GetLastError();
            return {nullptr, error == ERROR_LOCK_VIOLATION, lockError(error)};
        }
    }
    auto held = std::make_shared<PrivateFileLock>(directory.handle, guard.handle);
    directory.handle = guard.handle = INVALID_HANDLE_VALUE;
    return {std::move(held), false};
}

#else

struct NativeFile {
    explicit NativeFile(int fd) : handle(fd) {}
    ~NativeFile() { if (handle >= 0) (void)::close(handle); }
    NativeFile(const NativeFile&) = delete;
    NativeFile& operator=(const NativeFile&) = delete;
    explicit operator bool() const { return handle >= 0; }
    int handle;
};

bool verifies(const struct stat& status, bool directory) {
    return status.st_uid == ::geteuid() && (status.st_mode & 0077) == 0 &&
           (directory ? S_ISDIR(status.st_mode) : S_ISREG(status.st_mode) && status.st_nlink == 1);
}

bool verifies(int fd, bool directory) {
    struct stat status{};
    return ::fstat(fd, &status) == 0 && verifies(status, directory);
}

bool makeDirectory(const fs::path& folder) {
    if (folder.has_parent_path()) fs::create_directories(folder.parent_path());
    return ::mkdir(folder.c_str(), 0700) == 0 || errno == EEXIST;
}

int openDirectory(const fs::path& folder) {
    return ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

bool canReplace(int directory, const fs::path& name) {
    struct stat status{};
    if (::fstatat(directory, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT;
    return verifies(status, false);
}

PrivateFileStatus fileStatus(const fs::path& file) {
    const NativeFile directory(openDirectory(file.parent_path()));
    if (!directory)
        return errno == ENOENT ? PrivateFileStatus::Missing : PrivateFileStatus::Unavailable;
    if (!verifies(directory.handle, true)) return PrivateFileStatus::Unavailable;
    struct stat status{};
    if (::fstatat(directory.handle, file.filename().c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT ? PrivateFileStatus::Missing : PrivateFileStatus::Unavailable;
    return verifies(status, false) ? PrivateFileStatus::Private : PrivateFileStatus::Unavailable;
}

std::optional<std::string> readFile(const fs::path& file, std::size_t maximum) {
    const auto folder = file.parent_path();
    const NativeFile directory(openDirectory(folder));
    if (!directory) return errno == ENOENT ? std::optional<std::string>("") : std::nullopt;
    if (!verifies(directory.handle, true)) return std::nullopt;

    const auto name = file.filename();
    const NativeFile input(::openat(directory.handle, name.c_str(),
                                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!input) return errno == ENOENT ? std::optional<std::string>("") : std::nullopt;
    if (!verifies(input.handle, false)) return std::nullopt;
    return readBounded(maximum, [&](auto& block) -> std::optional<std::size_t> {
        ssize_t count;
        do { count = ::read(input.handle, block.data(), block.size()); } while (count < 0 && errno == EINTR);
        if (count < 0) return std::nullopt;
        return static_cast<std::size_t>(count);
    });
}

bool syncFile(int fd, bool directory) {
    int status;
#if defined(__APPLE__)
    if (!directory) {
        do { status = ::fcntl(fd, F_FULLFSYNC); } while (status < 0 && errno == EINTR);
        return status == 0;
    }
#else
    (void)directory;
#endif
    do { status = ::fsync(fd); } while (status < 0 && errno == EINTR);
    return status == 0;
}

bool writeAll(int fd, std::string_view contents) {
    while (!contents.empty()) {
        const auto count = ::write(fd, contents.data(), contents.size());
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        contents.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}

bool writeFile(const fs::path& file, std::string_view contents) {
    const auto folder = file.parent_path();
    if (!makeDirectory(folder)) return false;
    const NativeFile directory(openDirectory(folder));
    if (!directory || !verifies(directory.handle, true)) return false;

    const auto name = file.filename();
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const auto stage = stageName(name);
        const NativeFile output(::openat(directory.handle, stage.c_str(),
                                         O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
        if (!output) {
            if (errno == EEXIST) continue;
            return false;
        }
        if (writeAll(output.handle, contents) && syncFile(output.handle, false) &&
            canReplace(directory.handle, name) &&
            ::renameat(directory.handle, stage.c_str(), directory.handle, name.c_str()) == 0)
            return syncFile(directory.handle, true);
        (void)::unlinkat(directory.handle, stage.c_str(), 0);
        return false;
    }
    return false;
}

bool eraseFile(const fs::path& file) {
    const auto folder = file.parent_path();
    const NativeFile directory(openDirectory(folder));
    if (!directory) return errno == ENOENT;
    if (!verifies(directory.handle, true)) return false;

    const auto name = file.filename();
    if (!canReplace(directory.handle, name)) return false;
    if (::unlinkat(directory.handle, name.c_str(), 0) != 0) return errno == ENOENT;
    return syncFile(directory.handle, true);
}

// macOS can fail a plain open(O_CREAT) with ENOENT while another process is
// creating the same name, although the folder exists (seen on APFS when
// several agent-log writers start at once). An exclusive create cannot lose
// that race: it either makes the file or reports EEXIST, and then the file is
// opened as an existing one. A file removed between the two steps is retried.
int openLockFile(int directory, const fs::path& name, bool create) {
    constexpr int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    if (!create) return ::openat(directory, name.c_str(), flags);
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const int made = ::openat(directory, name.c_str(), flags | O_CREAT | O_EXCL, 0600);
        if (made >= 0 || errno != EEXIST) return made;
        const int existing = ::openat(directory, name.c_str(), flags);
        if (existing >= 0 || errno != ENOENT) return existing;
    }
    errno = EAGAIN;
    return -1;
}

PrivateFileLockAttempt tryLock(const fs::path& file, bool create) {
    const auto folder = file.parent_path();
    if (create && !makeDirectory(folder)) return {nullptr, false, {errno, std::generic_category()}};
    NativeFile directory(openDirectory(folder));
    if (!directory) return {nullptr, false, {errno, std::generic_category()}};
    if (!verifies(directory.handle, true))
        return {nullptr, false, std::make_error_code(std::errc::permission_denied)};

    auto lock = file.filename();
    lock += ".lock";
    NativeFile guard(openLockFile(directory.handle, lock, create));
    if (!guard) return {nullptr, false, {errno, std::generic_category()}};
    if (!verifies(guard.handle, false))
        return {nullptr, false, std::make_error_code(std::errc::permission_denied)};
    int status;
    do { status = ::flock(guard.handle, LOCK_EX | LOCK_NB); } while (status < 0 && errno == EINTR);
    if (status != 0) {
        const int error = errno;
        return {nullptr, error == EWOULDBLOCK || error == EAGAIN, {error, std::generic_category()}};
    }
    auto held = std::make_shared<PrivateFileLock>(directory.handle, guard.handle);
    directory.handle = guard.handle = -1;
    return {std::move(held), false};
}

#endif

}  // namespace

fs::path consentFilePath() {
    const auto data = appdata::pathsFor(appdata::App::Daw).data;
    return data.empty() ? fs::path{} : data / "consent-adi" / "ledger.json";
}

std::optional<std::string> readConsentFile(const fs::path& file, std::size_t maximum) {
    if (audio::onAudioThread) return std::nullopt;
    try {
        if (usablePath(file)) return readFile(file, std::min(maximum, kConsentFileMaxBytes));
    } catch (...) {
    }
    return std::nullopt;
}

bool writeConsentFile(const fs::path& file, std::string_view contents) {
    if (audio::onAudioThread || contents.size() > kConsentFileMaxBytes) return false;
    try {
        return usablePath(file) && writeFile(file, contents);
    } catch (...) {
        return false;
    }
}

bool withConsentFileLock(const fs::path& file, const std::function<void()>& action) {
    if (audio::onAudioThread || !action) return false;
    try {
        if (!usablePath(file)) return false;
        std::error_code ec;
        fs::path key = fs::weakly_canonical(file, ec);
        if (ec || key.empty()) key = file.lexically_normal();

        thread_local std::vector<fs::path> heldLocks;
        if (std::find(heldLocks.begin(), heldLocks.end(), key) != heldLocks.end()) return false;

        constexpr auto kLockTimeout = std::chrono::milliseconds{2000};
#if defined(_WIN32)
        const auto lock = waitForPrivateFileLock(file, true, kLockTimeout);
#else
        PrivateFileLockAttempt lock;
        const auto until = std::chrono::steady_clock::now() + kLockTimeout;
        for (;;) {
            lock = lockPrivateFile(file, true);
            if (lock.lock || !lock.busy || std::chrono::steady_clock::now() >= until) break;
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
#endif
        if (!lock.lock) return false;

        struct HoldGuard {
            std::vector<fs::path>& list;
            HoldGuard(std::vector<fs::path>& held, fs::path path) : list(held) {
                list.push_back(std::move(path));
            }
            HoldGuard(const HoldGuard&) = delete;
            HoldGuard& operator=(const HoldGuard&) = delete;
            ~HoldGuard() { list.pop_back(); }
        } guard(heldLocks, std::move(key));

        action();
        return true;
    } catch (...) {
        return false;
    }
}

PrivateFileStatus privateFileStatus(const fs::path& file) {
    if (audio::onAudioThread) return PrivateFileStatus::Unavailable;
    try {
        if (usablePath(file)) return fileStatus(file);
    } catch (...) {
    }
    return PrivateFileStatus::Unavailable;
}

PrivateFileLockAttempt lockPrivateFile(const fs::path& file, bool create) {
    if (audio::onAudioThread) return {};
    try {
        if (usablePath(file)) return tryLock(file, create);
        return {nullptr, false, std::make_error_code(std::errc::invalid_argument)};
    } catch (const fs::filesystem_error& error) {
        return {nullptr, false, error.code()};
    } catch (...) {
        return {nullptr, false, std::make_error_code(std::errc::io_error)};
    }
}

#if defined(_WIN32)
PrivateFileLockAttempt waitForPrivateFileLock(const fs::path& file, bool create,
                                              std::chrono::milliseconds timeout) {
    if (audio::onAudioThread || timeout.count() <= 0 || timeout >= std::chrono::milliseconds{INFINITE}) return {};
    try {
        if (usablePath(file)) return tryLock(file, create, static_cast<DWORD>(timeout.count()));
        return {nullptr, false, std::make_error_code(std::errc::invalid_argument)};
    } catch (const fs::filesystem_error& error) {
        return {nullptr, false, error.code()};
    } catch (...) {
        return {nullptr, false, std::make_error_code(std::errc::io_error)};
    }
}
#endif

bool removePrivateFile(const fs::path& file) {
    if (audio::onAudioThread) return false;
    try {
        return usablePath(file) && eraseFile(file);
    } catch (...) {
        return false;
    }
}

}  // namespace adi::control::detail

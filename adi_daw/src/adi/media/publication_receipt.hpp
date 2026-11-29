// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <memory>
#include <system_error>

namespace adi::media {

// Export transaction fault seams. A zero return allows the native operation.
struct PublicationReceiptHooks {
    std::error_code (*beforeRename)(const std::filesystem::path&, const std::filesystem::path&) = nullptr;
    std::error_code (*syncDirectory)(const std::filesystem::path&) = nullptr;
};

// A closed ordinary output exposed before its batch has committed. Keep the
// file open so that rollback operates on its own delivery, not a later file.
class PublicationReceipt {
public:
    struct Result { std::error_code error, directoryError; };
    explicit PublicationReceipt(std::filesystem::path recoveryPath);
    ~PublicationReceipt();
    PublicationReceipt(PublicationReceipt&&) noexcept;
    PublicationReceipt& operator=(PublicationReceipt&&) noexcept;

    [[nodiscard]] Result publish(const std::filesystem::path& source, const std::filesystem::path& target,
                                 PublicationReceiptHooks = {});
    [[nodiscard]] std::error_code inspect() const noexcept;
    [[nodiscard]] std::error_code rollback() noexcept;
    [[nodiscard]] bool retainsDisplacedFile() const noexcept;
    void release() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace adi::media

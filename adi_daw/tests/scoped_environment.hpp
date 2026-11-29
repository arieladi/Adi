// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace adi::test {

class ScopedPathVariable {
public:
    ScopedPathVariable(const std::filesystem::path::value_type* name, const std::filesystem::path& value)
        : name_(name) {
#if defined(_WIN32)
        wchar_t* original = nullptr;
        std::size_t size = 0;
        if (_wdupenv_s(&original, &size, name_.c_str()) != 0)
            throw std::runtime_error("read test path environment variable");
        const std::unique_ptr<wchar_t, decltype(&std::free)> owned(original, std::free);
        if (owned)
            saved_ = owned.get();
        if (_wputenv_s(name_.c_str(), value.c_str()) != 0)
            throw std::runtime_error("set test path environment variable");
#else
        if (const auto* original = std::getenv(name_.c_str()))
            saved_ = original;
        if (setenv(name_.c_str(), value.c_str(), 1) != 0)
            throw std::runtime_error("set test path environment variable");
#endif
    }

    ~ScopedPathVariable() {
#if defined(_WIN32)
        (void)_wputenv_s(name_.c_str(), saved_ ? saved_->c_str() : L"");
#else
        if (saved_)
            (void)setenv(name_.c_str(), saved_->c_str(), 1);
        else
            (void)unsetenv(name_.c_str());
#endif
    }

    ScopedPathVariable(const ScopedPathVariable&) = delete;
    ScopedPathVariable& operator=(const ScopedPathVariable&) = delete;

private:
    std::filesystem::path::string_type name_;
    std::optional<std::filesystem::path::string_type> saved_;
};

class ScopedOneDrive : private ScopedPathVariable {
public:
    explicit ScopedOneDrive(const std::filesystem::path& root)
#if defined(_WIN32)
        : ScopedPathVariable(L"OneDrive", root) {}
#else
        : ScopedPathVariable("OneDrive", root) {}
#endif
};

} // namespace adi::test

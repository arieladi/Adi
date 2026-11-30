// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace adi {
class Store;

namespace history_detail {
class CheckpointManifestMemo {
public:
    using Rows = std::vector<std::string>;
    using Result = std::shared_ptr<const Rows>;

    static Result get(Store &, std::string_view hash, std::span<const std::byte> encoded,
                      std::string_view errorPrefix);

private:
    struct Entry {
        std::string hash;
        std::vector<std::byte> encoded;
        Result rows;
        std::size_t bytes;
    };
    using Entries = std::list<Entry>;
    using Index = std::map<std::string, Entries::iterator, std::less<>>;

    static std::size_t weight(std::string_view, std::span<const std::byte>, const Rows &) noexcept;
    void erase(Entries::iterator);
    void insert(std::string_view, std::span<const std::byte>, const Result &, std::size_t bytes);

    Entries entries_;
    Index index_;
    std::size_t bytes_ = 0;
};
} // namespace history_detail
} // namespace adi

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace adi::test {
inline void installRackAutoSelect(Store& store) {
    if (store.db().tableExists("rack_auto_select")) return;
    std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() /
                       "docs/format/pending/rack-auto-select-1.50.sql");
    if (!file) throw std::runtime_error("missing staged 1.50 Auto Select schema");
    const std::string sql{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    store.db().exec(sql);
}

inline void installChainMix(Store& store) {
    if (store.db().tableExists("rack_chain_mix")) return;
    std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() /
                       "docs/format/pending/rack-chain-mix-1.43.sql");
    if (!file) throw std::runtime_error("missing staged 1.43 chain mix schema");
    const std::string sql{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    store.db().exec(sql);
}
inline bool installDrumChains(Store& store) {
    if (store.db().tableExists("rack_drum_chains")) return true;
    std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() /
                       "docs/format/pending/rack-drums-1.44.sql");
    if (!file) return false;
    const std::string sql{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    store.db().exec(sql);
    return store.db().tableExists("rack_drum_chains") && store.db().tableExists("rack_chain_sends");
}
}  // namespace adi::test

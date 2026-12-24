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
inline void installMidiTrackOutputs(Store& store) {
    if (store.db().tableExists("midi_track_outputs")) return;
    std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() /
                       "docs/format/pending/midi-track-outputs-1.47.sql");
    if (!file) throw std::runtime_error("missing staged 1.47 MIDI To schema");
    const std::string sql{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    store.db().exec(sql);
}
inline void installDeviceMpeZones(Store& store) {
    if (store.db().tableExists("device_mpe_zones")) return;
    std::ifstream file(std::filesystem::path(__FILE__).parent_path().parent_path() /
                       "docs/format/pending/device-mpe-zones-1.48.sql");
    if (!file) throw std::runtime_error("missing staged 1.48 device MPE schema");
    const std::string sql{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    store.db().exec(sql);
}
} // namespace adi::test

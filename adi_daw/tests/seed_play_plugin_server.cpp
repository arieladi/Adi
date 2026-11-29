// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/appdata.hpp"
#include "adi/blob.hpp"
#include "adi/control/consent_scope.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "juce/net_plugin_owner.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace adi;

constexpr auto pluginId = "org.adi.test.native-host";
constexpr auto pluginName = "Native host test";
constexpr auto serverFingerprint = "adi-play-fixture";

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void seed(const std::filesystem::path& path, std::uint16_t port) {
    require(path.is_absolute() && appdata::environmentPath("ADI_HOME") == path.parent_path() / "home",
            "expected isolated ADI_HOME beside the test project");
    StoreError storeError{};
    auto store = Store::create(path, storeError);
    require(store != nullptr, "could not create the player test project");
    auto& db = store->db();
    db.exec("UPDATE project SET name='Player fixture',sample_rate=48000;"
            "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Keys',0),(9,'master','Main',1);"
            "INSERT INTO device_chains(id,track_id) VALUES(1,1);");
    {
        SQLite::Statement ref(db, "INSERT INTO plugin_refs(id,format,uid,name,subtype)"
                                 " VALUES(1,'clap',?,?,'instrument')");
        ref.bind(1, pluginId);
        ref.bind(2, pluginName);
        ref.exec();
        SQLite::Statement device(db, "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,?)");
        device.bind(1, pluginName);
        device.exec();
        SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks)"
                                  " VALUES(1,1,'midi',0,0,?)");
        clip.bind(1, textproj::kPPQ / 8);
        clip.exec();

        const StreamHeader header{static_cast<std::uint32_t>(FourCC::Notes), 1,
                                  static_cast<std::uint16_t>(sizeof(NoteRecord)), 1,
                                  StreamFlags::SortedByTime};
        NoteRecord note{};
        note.start_ticks = textproj::kPPQ / 128;
        note.dur_ticks = textproj::kPPQ / 16;
        note.note_id = 1;
        note.key = 69;
        note.vel_on = 64;
        note.vel_off = 64;
        note.probability = 10000;
        std::array<std::uint8_t, sizeof(header) + sizeof(note)> bytes{};
        std::memcpy(bytes.data(), &header, sizeof(header));
        std::memcpy(bytes.data() + sizeof(header), &note, sizeof(note));
        SQLite::Statement stream(db, "INSERT INTO event_streams(clip_id,stream_kind,data) VALUES(1,'notes',?)");
        stream.bind(1, bytes.data(), static_cast<int>(bytes.size()));
        stream.exec();
    }
    if (port == 0) return;

    require(!control::projectFileConsentBinding(*store).empty(), "fixture project needs a durable file binding");
    {
        SQLite::Statement server(db, "INSERT INTO remote_hosts(id,name,host,port,protocol,enabled)"
                                    " VALUES(7,'Fixture','127.0.0.1',?,'adps-v1',1)");
        server.bind(1, static_cast<int>(port));
        server.exec();
        db.exec("UPDATE devices SET remote_host_id=7 WHERE id=1");
    }

    net::PluginServerHosting hosting;
    const net::PluginServerAddress address{"127.0.0.1", port};
    std::string error;
    const auto paired = hosting.pairings().pair({address, "adps-v1", {}, serverFingerprint}, error);
    require(paired.has_value(), error);
    const auto cached = hosting.catalogue().refresh({store->projectUuid(), serverFingerprint, address},
        [](const auto&) { return true; },
        [](const auto&, std::string&) -> std::optional<std::vector<net::ServerPlugin>> {
            return std::vector<net::ServerPlugin>{{"clap", pluginId, pluginName, pluginId, true}};
        }, error);
    require(cached, error);

    const auto model = rows::readModel(*store);
    require(model.devices.size() == 1 && model.pluginRefs.size() == 1, "invalid player test project");
    engine::DeviceRequest request;
    request.project = store.get();
    request.device = &model.devices.front();
    request.ref = &model.pluginRefs.front();
    request.maxFrames = 64;
    require(!hosting.loader()(request, error) && error.find("consent is required") != std::string::npos,
            "the fixture expected a consent question before the player could connect");
    const auto questions = hosting.leases().takeQuestions();
    require(questions.size() == 1 && questions.front().scope.connectionId == paired->connectionId,
            "the fixture expected one consent question for the paired endpoint");
    require(hosting.leases().answer(questions.front(), control::ConsentTerm::ThisTime),
            "could not seed the test ledger");
}

} // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "expected fixture project path and loopback port (zero for a local project)");
        const std::string_view portText(argv[2]);
        std::uint16_t port = 0;
        const auto* const end = portText.data() + portText.size();
        const auto result = std::from_chars(portText.data(), end, port);
        require(result.ec == std::errc{} && result.ptr == end, "invalid fixture port");
        seed(argv[1], port);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}

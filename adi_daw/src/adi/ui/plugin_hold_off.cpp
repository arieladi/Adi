#include "adi/ui/plugin_hold_off.hpp"
#include "adi/json_reader.hpp"

#include "adi/appdata.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <exception>
#include <fstream>
#include <random>
#include <string_view>
#include <system_error>
#include <utility>

namespace adi::ui {
namespace fs = std::filesystem;

namespace {
std::string newRunId() {
    std::random_device random;
    constexpr char hex[] = "0123456789abcdef";
    std::string value = "run-";
    value.reserve(36);
    for (unsigned word = 0; word < 4; ++word) {
        const auto bits = static_cast<std::uint32_t>(random());
        for (unsigned nibble = 0; nibble < 8; ++nibble)
            value.push_back(hex[(bits >> (4U * nibble)) & 15U]);
    }
    return value;
}

std::optional<LoadingMarker> readMarkerJson(const fs::path &file) {
    if (file.empty() || audio::onAudioThread)
        return std::nullopt;
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    const auto j = json_reader::parseOrDiscard(json_reader::readAll(in));
    if (!j.is_object())
        return std::nullopt;
    LoadingMarker m;
    const auto text = [&](const char *key) {
        const auto it = j.find(key);
        return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    m.project = text("project");
    m.step = text("step");
    m.detail = text("detail");
    m.format = text("format");
    m.uid = text("uid");
    m.name = text("name");
    if (m.project.empty() && (m.step.empty() || m.step == "plugin"))
        return std::nullopt;
    return m;
}

void writeMarkerJson(const fs::path &target, const nlohmann::json &j) {
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    fs::path next = target;
    next += ".next";
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        if (!out)
            return;
        out << j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        if (!out.flush())
            return;
    }
    fs::rename(next, target, ec);
    if (ec)
        fs::remove(next, ec);
}

enum class MarkerAction { read, startup, clear };

std::optional<LoadingMarker> abandonedMarker(const fs::path &file, const fs::path &project, MarkerAction action) {
    std::error_code ec;
    const auto visit = [&](const fs::path &path, const fs::path &owner) -> std::optional<LoadingMarker> {
        if (!fs::is_regular_file(fs::symlink_status(path, ec)))
            return {};
        std::shared_ptr<media::ProjectFileLease> lock;
        if (!owner.empty()) {
            if (!fs::is_regular_file(fs::symlink_status(owner, ec)))
                return {};
            lock = media::ProjectFileLease::openExclusive(owner, ec);
            if (!lock)
                return {}; // A sibling is still using this marker.
        }
        auto marker = readMarkerJson(path);
        if (!marker || (!project.empty() && !LoadingGuard::names(*marker, project)))
            return {};
        if (action == MarkerAction::read)
            return marker;
        if (action == MarkerAction::startup) {
            if (marker->notice().empty())
                return {};
            if (!marker->project.empty()) {
                // Keep the hold-off until the corresponding song actually opens.
                writeMarkerJson(path, {{"project", marker->project}, {"format", marker->format},
                                       {"uid", marker->uid}, {"name", marker->name}});
                return marker;
            }
        }
        if (fs::remove(path, ec) && lock) {
            lock.reset();
            fs::remove(owner, ec);
        }
        return action == MarkerAction::startup ? marker : std::nullopt;
    };

    if (auto legacy = visit(file, {}))
        return legacy;
    const auto prefix = media::pathUtf8(file.filename()) + ".run-";
    constexpr std::string_view suffix = ".lock.json";
    for (fs::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = media::pathUtf8(it->path().filename());
        if (name.size() != prefix.size() + 32 + suffix.size() || !name.starts_with(prefix) ||
            !name.ends_with(suffix) || name.find_first_not_of("0123456789abcdef", prefix.size()) != prefix.size() + 32)
            continue;
        auto owner = it->path();
        owner.replace_extension();
        if (auto marker = visit(it->path(), owner))
            return marker;
    }
    return {};
}
} // namespace

std::string LoadingMarker::notice() const {
    const auto quoted = [](std::string text) {
        for (auto &c : text)
            if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        return "“" + text + "”";
    };
    const auto subject = [&](const char *prefix) { return detail.empty() ? std::string{} : prefix + quoted(detail); };
    if (step == "settings") return "ADI stopped reading settings.json — check your preferences in Settings.";
    if (step == "audio") return "ADI stopped during audio setup" + subject(" for ") + " — choose a device in Settings > Audio.";
    if (step == "midi") return "ADI stopped during MIDI port setup" + subject(" for ") + " — check Settings > Tempo & MIDI.";
    if (step == "scan") return "ADI stopped during the plug-in scan" + subject(" at ") + " — hold Alt at launch to skip it.";
    if (step == "song") return "ADI stopped opening the song" + subject(" ") + " — try opening a backup.";
    if (step == "plugin")
        return "ADI stopped loading " + quoted(name.empty() ? uid : name) + " in " +
               quoted(media::pathUtf8(media::pathFromUtf8(project).filename())) + " — keep its plug-ins held off.";
    return {};
}

LoadingGuard::LoadingGuard(fs::path file, bool isolateInstances)
    : file_(std::move(file)), isolateInstances_(isolateInstances) {
    if (!isolateInstances_)
        activeFile_ = file_;
}

LoadingGuard::~LoadingGuard() {
    if (lease_ && !audio::onAudioThread) {
        std::error_code ec;
        if (!fs::exists(activeFile_, ec) && !ec) {
            lease_.reset();
            fs::remove(leaseFile_, ec);
        }
    }
}

void LoadingGuard::ensureInstanceFile() {
    if (!isolateInstances_ || !activeFile_.empty() || file_.empty() || audio::onAudioThread)
        return;
    std::error_code ec;
    fs::create_directories(file_.parent_path(), ec);
    if (ec)
        return;
    try {
        auto owner = file_;
        owner += "." + newRunId() + ".lock";
        auto marker = owner;
        marker += ".json";
        auto lease = media::ProjectFileLease::createShared(owner, ec);
        if (lease) {
            leaseFile_ = std::move(owner);
            activeFile_ = std::move(marker);
            lease_ = std::move(lease);
        }
    } catch (const std::exception &) {
        // A missing entropy source must not prevent opening a song.
    }
}

std::string LoadingGuard::beginStartup() {
    if (audio::onAudioThread) return {};
    auto previous = isolateInstances_ && !file_.empty() ? abandonedMarker(file_, {}, MarkerAction::startup)
                                                      : readMarkerJson(file_);
    const auto notice = previous ? previous->notice() : std::string{};
    startup_ = isolateInstances_ ? LoadingMarker{} : previous.value_or(LoadingMarker{});
    startup_.step = "settings";
    startup_.detail.clear();
    write();
    return notice;
}

void LoadingGuard::step(std::string stage, std::string detail, bool scanRunning) {
    if (audio::onAudioThread || !starting()) return;
    // MIDI opens on the owner while the initial scan continues on its worker.
    // Give the port the marker during its call without ending or restarting the scan.
    if (log && !(scanRunning && startup_.step == "scan")) log("End " + startup_.step);
    startup_.step = std::move(stage);
    startup_.detail = std::move(detail);
    write();
    if (log && starting() && !(scanRunning && startup_.step == "scan"))
        log("Begin " + startup_.step + (startup_.detail.empty() ? "" : " " + startup_.detail));
}

void LoadingGuard::progress(std::string detail) {
    if (audio::onAudioThread || !starting() || detail == startup_.detail) return;
    startup_.detail = std::move(detail);
    write();
    if (log) log(startup_.step + " " + startup_.detail);
}

void LoadingGuard::started(bool cancelled) {
    if (audio::onAudioThread || !starting()) return;
    step({});
    if (log) log(cancelled ? "Cancelled" : "Started");
    log = {};
    startup_ = {};
}

void LoadingGuard::arm(const fs::path &project) {
    if (audio::onAudioThread) return;
    marker_ = {};
    marker_.project = media::pathUtf8(project);
    armed_ = true;
    if (!starting()) write();
}

void LoadingGuard::loading(const std::string &format, const std::string &uid, const std::string &name) {
    if (audio::onAudioThread || !armed_)
        return;
    marker_.format = format;
    marker_.uid = uid;
    marker_.name = name;
    write();
    if (log) log("Begin plugin " + name);
}

void LoadingGuard::ended() {
    if (audio::onAudioThread || !armed_ || (marker_.format.empty() && marker_.uid.empty()))
        return;
    if (log) log("End plugin " + marker_.name);
    marker_.format.clear();
    marker_.uid.clear();
    marker_.name.clear();
    write();
}

void LoadingGuard::disarm() {
    if (audio::onAudioThread) return;
    if (!armed_) { // The previous project's held-off open succeeded.
        startup_.project.clear();
        startup_.format.clear();
        startup_.uid.clear();
        startup_.name.clear();
    }
    armed_ = false;
    marker_ = {};
    write();
}

void LoadingGuard::clear(const fs::path &file, const fs::path &project) {
    if (file.empty() || project.empty() || audio::onAudioThread)
        return;
    (void)abandonedMarker(file, project, MarkerAction::clear);
}

void LoadingGuard::write() {
    if (file_.empty() || audio::onAudioThread)
        return;
    const bool plugin = !marker_.format.empty() || !marker_.uid.empty();
    const auto &saved = plugin || (armed_ && !starting()) ? marker_ : startup_;
    std::error_code ec;
    if (saved.project.empty() && !starting()) {
        if (!activeFile_.empty())
            fs::remove(activeFile_, ec);
        return;
    }
    ensureInstanceFile();
    if (activeFile_.empty())
        return;
    const nlohmann::json j = {{"project", saved.project}, {"format", saved.format},
                              {"uid", saved.uid}, {"name", saved.name},
                              {"step", plugin && starting() ? "plugin" : startup_.step}, {"detail", startup_.detail}};
    // Written beside and renamed over: a crash during the write keeps the earlier marker whole.
    writeMarkerJson(activeFile_, j);
}

std::optional<LoadingMarker> LoadingGuard::read(const fs::path &file, const fs::path &project) {
    if (file.empty() || audio::onAudioThread)
        return std::nullopt;
    return abandonedMarker(file, project, MarkerAction::read);
}

bool LoadingGuard::names(const LoadingMarker &marker, const fs::path &project) {
    if (marker.project.empty() || audio::onAudioThread) return false;
    const fs::path named = media::pathFromUtf8(marker.project);
    std::error_code ec;
    if (fs::equivalent(named, project, ec))
        return true;
    return named.lexically_normal() == project.lexically_normal();
}

bool PluginHoldOff::holds(const std::string &refFormat, const std::string &refUid) const noexcept {
    if (refFormat == "internal")
        return false; // ADI's own devices are not plug-ins
    switch (scope) {
    case Scope::None:
        return false;
    case Scope::All:
        return true;
    case Scope::One:
        return refFormat == format && refUid == uid;
    }
    return false;
}

engine::DeviceLoader holdingOff(engine::DeviceLoader inner, std::shared_ptr<const PluginHoldOff> holdOff,
                                std::shared_ptr<LoadingGuard> guard) {
    if (!inner)
        return inner;
    return [inner = std::move(inner), holdOff = std::move(holdOff), guard = std::move(guard)](
               const engine::DeviceRequest &rq, std::string &error) -> std::unique_ptr<device::DeviceInstance> {
        if (rq.ref != nullptr && holdOff && holdOff->holds(rq.ref->format, rq.ref->uid)) {
            error = holdOff->scope == PluginHoldOff::Scope::All
                        ? "held off: ADI closed while this project's plug-ins were loading"
                        : "held off: ADI closed while this plug-in was loading";
            return nullptr;
        }
        const bool plugin = rq.ref != nullptr && rq.ref->format != "internal";
        if (plugin && guard)
            guard->loading(rq.ref->format, rq.ref->uid,
                           !rq.ref->name.empty() ? rq.ref->name
                           : rq.device != nullptr ? rq.device->name
                                                  : rq.ref->uid);
        auto made = inner(rq, error);
        if (plugin && guard)
            guard->ended();
        return made;
    };
}

fs::path loadingMarkerFile() {
    const auto paths = appdata::pathsFor(appdata::App::Daw);
    return paths.config.empty() ? fs::path() : paths.config / "loading-project.json";
}

} // namespace adi::ui

// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/ui_control.hpp"
#include "juce/ui_headless_peer.hpp"
#include "juce/ui_shell.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/control/live_project.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace adi;
using namespace adi::ui;
using Json = nlohmann::json;

bool hasId(const Json& value, std::string_view id) {
    if (value.is_object()) {
        const auto field = value.find("id");
        if (field != value.end() && field->is_string() && field->get_ref<const std::string&>() == id)
            return true;
    }
    return (value.is_object() || value.is_array()) &&
           std::any_of(value.begin(), value.end(), [id](const Json& item) { return hasId(item, id); });
}

class Acceptance {
public:
    explicit Acceptance(UiControl& control) : control_(control) {}
    void add(std::string method, std::function<Json()> params,
             std::function<bool(const Json&, const juce::Image&)> check, const char* label) {
        steps_.emplace_back([this, method = std::move(method), params = std::move(params),
                             check = std::move(check), label] {
            const bool queued = control_.request(method, params(), [this, check, label](const Json& result, const juce::Image& image) {
                if (result.contains("error") || !check(result, image)) {
                    std::fprintf(stderr, "FAIL %s: %s\n", label, result.dump().c_str());
                    finish(1);
                    return;
                }
                std::printf("PASS %s\n", label);
                if (!juce::MessageManager::callAsync([this] { next(); }))
                    finish(1);
            });
            if (!queued) {
                std::fprintf(stderr, "FAIL %s: request did not queue\n", label);
                finish(1);
            }
        });
    }
    int run() {
        if (!juce::MessageManager::callAsync([this] { next(); }))
            return 1;
        juce::MessageManager::getInstance()->runDispatchLoop();
        return result_;
    }
private:
    void next() {
        if (steps_.empty()) {
            finish(0);
            return;
        }
        auto step = std::move(steps_.front());
        steps_.pop_front();
        step();
    }
    void finish(int status) {
        result_ = status;
        juce::MessageManager::getInstance()->stopDispatchLoop();
    }

    UiControl& control_;
    std::deque<std::function<void()>> steps_;
    int result_ = 1;
};

int run(const std::filesystem::path& folder) {
    std::string error;
    auto document = ProjectDocument::open(folder / "ui.adi", true, {}, error);
    if (!document) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    const auto wavPath = folder / "drop.wav";
    {
        const std::vector<float> samples(96'000, .125f);
        audio::WavWriter writer(wavPath, 48'000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    settings::AppSettings settings(appdata::App::Daw, folder / "settings.json");
    AppCommands commands(settings);
    UiHeadlessRoot surface;
    auto content = std::make_unique<AdiRootComponent>(
        document->view(), document->ops(), document->mailbox(), commands, document->views(),
        document->sessionState(), "main");
    content->afterEdit = [&] { document->synchronise(); };
    content->importAudio = [&](const std::string& source, AudioImport& audioImport, std::string& refusal) {
        if (document->prepareImport(source, 1'700'000'000'000'000LL, audioImport))
            return true;
        refusal = document->error();
        return false;
    };
    AdiWindow window(std::move(content), commands, false);
    window.quiet = true;
    surface.setSize(1440, 900);
    surface.addAndMakeVisible(window);
    window.setBounds(surface.getLocalBounds());
    surface.setVisible(true);
    surface.addToDesktop(0);
    if (dynamic_cast<UiHeadlessPeer*>(window.getPeer()) == nullptr)
        return 1;
    auto& root = window.root();
    root.grabKeyboardFocus();
    root.frame();

    const auto& tracks = root.reader().tracks();
    const auto audioTrack = std::find_if(tracks.begin(), tracks.end(), [](const auto& track) {
        return track->kind == "audio";
    });
    if (audioTrack == tracks.end())
        return 1;

    const auto trackId = (*audioTrack)->id;
    const auto clip = [&]() -> const engine::ClipNode* {
        const auto* track = root.reader().findTrack(trackId);
        return track != nullptr && track->clips.size() == 1 ? track->clips.front().get() : nullptr;
    };
    const auto head = [&] { return OpJournal(document->store()).headSeq(); };
    const auto beforeDrop = head();
    decltype(head()) afterDrop;
    std::int64_t originalPosition = 0;
    Json dropPoint, dragStart, dragEnd;
    UiHeadlessRoot otherSurface;
    std::unique_ptr<AdiWindow> otherWindow;
    UiControl uiControl([&] {
        std::vector<UiControl::Window> windows{{"main", &window, &root}};
        if (otherWindow)
            windows.push_back({"other", otherWindow.get(), &otherWindow->root()});
        return windows;
    });
    Acceptance suite(uiControl);
    const auto empty = [] { return Json::object(); };

    suite.add("ui.elements", empty, [](const Json& result, const juce::Image&) {
        return hasId(result, "transport.play");
    }, "AT-9 Play has its stable id");
    suite.add("ui.frames", [] { return Json{{"count", 2}}; },
              [](const Json&, const juce::Image&) { return true; },
              "advance after resizing");
    suite.add("ui.elements", [&] {
        surface.setSize(1400, 880);
        window.setBounds(surface.getLocalBounds());
        return Json::object();
    }, [](const Json& result, const juce::Image&) {
        return hasId(result, "transport.play");
    }, "AT-9 Play keeps its id when the window changes size");

    suite.add("ui.click", [] { return Json{{"target", "transport.play"}}; },
              [&](const Json&, const juce::Image&) { return document->mailbox().desiredPlaying(); },
              "AT-10 Play click posts playback");
    suite.add("ui.click", [] { return Json{{"target", "transport.stop"}}; },
              [&](const Json&, const juce::Image&) { return !document->mailbox().desiredPlaying(); },
              "stop before testing Space");
    suite.add("ui.key", [] { return Json{{"key", "space"}}; },
              [&](const Json&, const juce::Image&) { return document->mailbox().desiredPlaying(); },
              "AT-10 Space posts the same playback");
    suite.add("ui.click", [] { return Json{{"target", "transport.stop"}}; },
              [&](const Json&, const juce::Image&) { return !document->mailbox().desiredPlaying(); },
              "stop before arrangement edits");

    suite.add("ui.invoke", [] { return Json{{"target", "transport.play"}}; },
              [&](const Json &result, const juce::Image &) {
                  return result.value("handled", false) && document->mailbox().desiredPlaying();
              }, "invoke Play even when the peer has no platform accessibility backend");
    suite.add("ui.click", [] { return Json{{"target", "transport.stop"}}; },
              [&](const Json &, const juce::Image &) { return !document->mailbox().desiredPlaying(); },
              "stop after invoking Play");

    const auto coordinate = [&](std::int64_t tick, int yOffset) {
        return Json{{"track", trackId}, {"tick", tick}, {"yOffset", yOffset}};
    };
    const auto recordPoint = [](Json& point) {
        return [&point](const Json& result, const juce::Image&) {
            if (!result.contains("x") || !result.contains("y"))
                return false;
            point = {{"x", result.at("x")}, {"y", result.at("y")}};
            return true;
        };
    };
    suite.add("ui.arrangement.locate", [&] { return coordinate(0, 20); },
              recordPoint(dropPoint), "locate the first audio lane");
    suite.add("ui.drop", [&] {
        auto request = dropPoint;
        request["files"] = Json::array({media::pathUtf8(wavPath)});
        return request;
    }, [&](const Json&, const juce::Image&) {
        const auto* added = clip();
        if (!added || !added->audio)
            return false;
        afterDrop = head();
        originalPosition = added->posTicks;
        return afterDrop != beforeDrop && root.undoTitle(false) == "Undo Insert Audio Clip";
    }, "AT-12 the dropped WAV is visible and labelled at reply");
    suite.add("ui.arrangement.locate", [&] {
        return coordinate(originalPosition + textproj::kPPQ, 5);
    }, recordPoint(dragStart), "locate the clip title bar");
    suite.add("ui.arrangement.locate", [&] {
        return coordinate(originalPosition + 5 * textproj::kPPQ, 5);
    }, recordPoint(dragEnd), "locate the drag destination");
    suite.add("ui.drag", [&] { return Json{{"from", dragStart}, {"to", dragEnd}}; },
              [&](const Json&, const juce::Image&) {
                  const auto* moved = clip();
                  return moved != nullptr && moved->posTicks > originalPosition &&
                         head() != afterDrop && root.undoTitle(false) == "Undo Move Clip";
              }, "AT-11 the title drag is visible and labelled at reply");

    const auto undo = [] { return Json{{"key", "z"}, {"modifiers", Json::array({"command"})}}; };
    suite.add("ui.key", undo, [&](const Json&, const juce::Image&) {
        const auto* restored = clip();
        return restored != nullptr && restored->posTicks == originalPosition && head() == afterDrop;
    }, "AT-11 one Undo restores the position and pre-drag head");
    suite.add("ui.key", undo, [&](const Json&, const juce::Image&) {
        const auto* track = root.reader().findTrack(trackId);
        return track != nullptr && track->clips.empty() && head() == beforeDrop;
    }, "AT-12 one Undo removes the drop and restores the old head");
    suite.add("ui.screenshot", empty, [](const Json&, const juce::Image& shot) {
        return shot.isValid() && shot.getWidth() > 0 && shot.getHeight() > 0;
    }, "render the real window from a software peer");

    bool applied = false;
    suite.add("ui.frames", [&] {
        auto otherContent = std::make_unique<AdiRootComponent>(
            document->view(), document->ops(), document->mailbox(), commands, document->views(),
            document->sessionState(), "other");
        otherWindow = std::make_unique<AdiWindow>(std::move(otherContent), commands, false);
        otherSurface.setSize(1000, 720);
        otherSurface.addAndMakeVisible(*otherWindow);
        otherWindow->setBounds(otherSurface.getLocalBounds());
        otherSurface.setVisible(true);
        otherSurface.addToDesktop(0);
        otherWindow->root().frame();
        auto live = control::LiveProject::open(*document, error);
        if (live) {
            auto changes = agent::begin(document->store(), "Create the API test track", "test client", 1);
            OpRequest addition;
            addition.opType = "track.create";
            addition.payload = {{"id", 101}, {"kind", "audio"}, {"name", "API track"}, {"index", 0}};
            changes.ops.push_back(std::move(addition));
            applied = live->applyChangeset(changes, {}).ok;
        }
        return Json::object();
    }, [&](const Json &, const juce::Image &) {
        return applied && root.reader().findTrack(101) != nullptr &&
               otherWindow->root().reader().findTrack(101) != nullptr;
    }, "CTL-09 both open windows display the API edit on the next frame");

    return suite.run();
}
} // namespace

int main() {
    try {
        adi::test::TempDirectory temp("ui_control", "at9_12");
#if JUCE_WINDOWS
        if (_wputenv_s(L"ADI_HOME", temp.path().c_str()) != 0)
            return 1;
#else
        if (setenv("ADI_HOME", temp.path().c_str(), 1) != 0)
            return 1;
#if JUCE_LINUX || JUCE_BSD
        if (unsetenv("DISPLAY") != 0)
            return 1;
#endif
#endif
        juce::ScopedJuceInitialiser_GUI gui;
        return run(temp.path());
    } catch (const std::exception& problem) {
        std::fprintf(stderr, "UI acceptance fixture: %s\n", problem.what());
        return 1;
    }
}

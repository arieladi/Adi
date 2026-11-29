// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/ui_palette.hpp"

#include "adi/ui/project_document.hpp"
#include "juce/ui_floating.hpp"
#include "juce/ui_shell.hpp"
#include "temp_directory.hpp"
#include "ui_fake_peer.hpp"
#include "ui_test_hygiene.hpp"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace adi;
using namespace adi::ui;

void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

juce::TextEditor &searchField(FloatingSearch &search) {
    for (auto *child : search.getChildren())
        if (auto *editor = dynamic_cast<juce::TextEditor *>(child))
            return *editor;
    throw std::runtime_error("floating search text editor unavailable");
}

void modesAndDrafts() {
    test::TempDirectory temp("floating_search", "modes");
    std::string error;
    auto document = ProjectDocument::open(temp.path() / "Search.adi", true, {}, error);
    if (!document)
        throw std::runtime_error(error);
    settings::AppSettings settings(appdata::App::Daw, temp.path() / "settings.json");
    AppCommands commands(settings);
    auto root = std::make_unique<AdiRootComponent>(document->view(), document->ops(), document->mailbox(), commands,
                                                  document->views(), document->sessionState(), "floating-search-test");
    FloatingSearch search(*root);
    using Mode = FloatingSearch::Mode;
    std::vector<std::string> submitted;
    bool admit = false;
    search.onSubmitAgent = [&](std::string line) {
        if (!admit)
            return false;
        submitted.push_back(std::move(line));
        return true;
    };
    const juce::KeyPress enter(juce::KeyPress::returnKey);
    const juce::KeyPress right(juce::KeyPress::rightKey);
    const juce::KeyPress left(juce::KeyPress::leftKey);
    const juce::KeyPress shiftEnter(juce::KeyPress::returnKey, juce::ModifierKeys::shiftModifier, 0);
    const juce::KeyPress ctrlEnter(juce::KeyPress::returnKey, juce::ModifierKeys::ctrlModifier, 0);

    search.open();
    require(search.mode() == Mode::Samples, "the search opens in Samples");
    require(!search.chooseMode(Mode::AI) && search.mode() == Mode::Samples,
            "an unavailable agent cannot be reached with the mode button");
    search.setQuery("kick short");
    require(search.keyPressed(right) && search.mode() == Mode::Devices && search.query().isEmpty(),
            "Right moves from Samples to Devices with its own draft");
    search.setQuery("synth preset");
    require(search.keyPressed(right) && search.mode() == Mode::Commands && search.query().isEmpty(),
            "Right skips unavailable AI and reaches Commands with its own draft");
    search.setQuery("copy mode draft");
    require(search.keyPressed(left) && search.mode() == Mode::Devices && search.query() == "synth preset",
            "Left skips unavailable AI and preserves the device draft");
    require(search.keyPressed(left) && search.mode() == Mode::Samples && search.query() == "kick short",
            "the sample draft is restored");
    require(submitted.empty(), "searching and switching modes never submits a line");

    auto &field = searchField(search);
    field.setText("paste before arrow", true);
    require(field.keyPressed(right) && search.mode() == Mode::Devices && field.keyPressed(left) &&
                search.query() == "paste before arrow",
            "changing mode immediately after a paste still saves the current draft");
    field.setText("paste before clicking a mode", true);
    require(search.chooseMode(Mode::Devices) && search.chooseMode(Mode::Samples) &&
                search.query() == "paste before clicking a mode",
            "the mode button also saves the edit before the text-change message arrives");

    search.setAgentAvailable(true);
    require(search.chooseMode(Mode::AI) && search.query().isEmpty(), "AI starts with its own empty draft");
    search.setQuery("   ");
    search.keyPressed(enter);
    require(submitted.empty(), "plain Enter ignores a blank AI draft");
    search.setQuery("tighten the drums in the chorus");
    search.keyPressed(shiftEnter);
    search.keyPressed(ctrlEnter);
    require(submitted.empty(), "modified Enter never sends an AI draft");
    require(search.keyPressed(right) && search.mode() == Mode::Commands && search.query() == "copy mode draft",
            "Right leaves AI without sending and restores Commands' draft");
    require(search.keyPressed(left) && search.mode() == Mode::AI && search.query() == "tighten the drums in the chorus",
            "Left restores the AI draft without sending");
    require(search.keyPressed(enter) && submitted.empty() && search.isVisible() &&
                search.mode() == Mode::AI && search.query() == "tighten the drums in the chorus",
            "a refusal keeps the palette open and the AI draft intact");
    admit = true;
    require(search.keyPressed(enter) && submitted == std::vector<std::string>{"tighten the drums in the chorus"},
            "plain Enter in AI sends just its current draft once");

    search.open();
    require(search.mode() == Mode::Samples, "reopening after a send starts in Samples");
    require(search.chooseMode(Mode::AI), "available AI can be chosen again");
    search.setQuery("former AI draft");
    search.setAgentAvailable(false);
    require(search.mode() != Mode::AI && !search.chooseMode(Mode::AI),
            "availability withdrawal leaves AI and prevents it being chosen again");
    require(submitted.size() == 1, "availability withdrawal does not send the discarded mode's text");
    require(search.chooseMode(Mode::Commands), "Commands remains available without an agent");
    search.setQuery("a query with no matching command");
    search.keyPressed(enter);
    require(submitted.size() == 1, "Enter in Commands cannot send either draft to the agent");
}

void runsLocalSearchActions() {
    test::TempDirectory temp("floating_search", "sources");
    std::string error;
    auto document = ProjectDocument::open(temp.path() / "Preset.adi", true, {}, error);
    if (!document)
        throw std::runtime_error(error);
    settings::AppSettings settings(appdata::App::Daw, temp.path() / "settings.json");
    AppCommands commands(settings);
    auto root = std::make_unique<AdiRootComponent>(document->view(), document->ops(), document->mailbox(), commands,
                                                  document->views(), document->sessionState(), "floating-search-preset");
    FloatingSearch search(*root);
    const auto path = temp.path() / "Fixture Pad.adipreset";
    root->browser.setDevicePresets({{preset::deviceKey({"internal", "test.instrument", std::nullopt}), "Fixture Pad", path}});
    std::filesystem::path loaded;
    int submitted = 0;
    root->browser.loadDevicePreset = [&](const auto &file) { loaded = file; return true; };
    search.onSubmitAgent = [&](std::string) { ++submitted; return true; };
    search.setAgentAvailable(true);
    search.open();
    require(search.chooseMode(FloatingSearch::Mode::Devices), "the Devices mode can be chosen directly");
    search.setQuery("no matching preset");
    auto &field = searchField(search);
    field.setText("Fixture Pad", true);
    require(field.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)), "Enter activates a Devices search row");
    require(loaded == path && submitted == 0, "Enter immediately after a paste loads the newly matched preset");

    PluginScan scan;
    scan.phase = PluginScan::Phase::Done;
    scan.listed = 1;
    scan.listing.plugins.push_back({"clap", "test.instrument", "Fixture Rumble Synth", "Fixture Vendor", "1.0",
                                    "not-loaded.clap", PluginEntry::Kind::Instrument});
    root->browser.setPluginScan(scan);
    std::string pluginUid;
    root->loadPlugin = [&](rows::PluginRef ref, std::int64_t, std::optional<std::int64_t>, bool) {
        pluginUid = std::move(ref.uid);
        return true;
    };
    search.open();
    require(search.chooseMode(FloatingSearch::Mode::Devices), "Devices can reopen after loading a preset");
    search.setQuery("Fixture Rumble Synth");
    search.keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    require(pluginUid == "test.instrument" && submitted == 0, "the Devices row uses the Browser plug-in loader");

    search.open();
    require(search.chooseMode(FloatingSearch::Mode::Commands), "Commands can be chosen directly");
    search.setQuery("Browser Preview");
    const bool before = commands.browserPreviewEnabled();
    search.keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    require(commands.browserPreviewEnabled() != before && submitted == 0,
            "the Commands row uses the shared Browser Preview command");

    if (commands.browserPreviewEnabled())
        require(root->command(AppCommands::ToggleBrowserPreview), "the shared automatic-preview flag can be disabled");
    const auto kick = temp.path() / "Kick Short.wav";
    LibraryListing listing;
    listing.files = {{"Kick Short.wav", kick, {}}, {"Other.wav", temp.path() / "Other.wav", {}}};
    root->browser.setListing(std::move(listing));
    std::filesystem::path heard;
    root->playSamplePreview = [&](const auto &file, double) { heard = file; };
    search.open();
    search.setQuery("kick short");
    search.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    search.keyPressed(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::shiftModifier, 0));
    require(heard == kick && submitted == 0, "Samples queries the Browser and previews through the same cue path");
}
void rootPlacement() {
    test::TempDirectory temp("floating_search", "placement");
    std::string error;
    auto document = ProjectDocument::open(temp.path() / "Placement.adi", true, {}, error);
    if (!document)
        throw std::runtime_error(error);
    settings::AppSettings settings(appdata::App::Daw, temp.path() / "settings.json");
    AppCommands commands(settings);
    const bool native = !juce::Desktop::getInstance().isHeadless();
    UiPeerRoot softwareWindow;
    auto root = std::make_unique<AdiRootComponent>(document->view(), document->ops(), document->mailbox(), commands,
                                                  document->views(), document->sessionState(), "floating-search-placement");
    if (native) {
        root->addToDesktop(juce::ComponentPeer::windowHasTitleBar);
        root->setVisible(true);
    } else {
        softwareWindow.setSize(root->getWidth(), root->getHeight());
        softwareWindow.addAndMakeVisible(*root);
        softwareWindow.setVisible(true);
        softwareWindow.addToDesktop(0);
    }
    commands.activate(*root);
    const juce::KeyPress chord('p', juce::ModifierKeys::commandModifier, 0);
    require(AppCommands::commandFor("view.command-palette") == AppCommands::CommandPalette &&
                commands.manager.getKeyMappings()->findCommandForKeyPress(chord) == AppCommands::CommandPalette,
            "the stable floating search command retains Ctrl/Cmd+P");
    root->arrangement.canvas.grabKeyboardFocus();
    require(commands.manager.invokeDirectly(AppCommands::CommandPalette, false), "the command opens from Arrangement");
    auto *search = root->floatingSearch();
    require(search && search->isShowing() && search->getParentComponent()->getParentComponent() == root.get() &&
                searchField(*search).hasKeyboardFocus(false),
            "the Arrangement surface places the palette and gives the field focus");
    require(search->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && !search->isVisible() &&
                root->arrangement.canvas.hasKeyboardFocus(false),
            "Escape dismisses the palette and restores where keyboard focus was");

    BrowserPanel::AgentMode mode;
    mode.canAnswer = true;
    mode.head = "Agent asks first";
    root->browser.setAgentMode(std::move(mode));
    root->browser.restoreLabel(settings);
    const auto originalLabel = root->browser.selected();
    root->browser.search.setText("arrangement draft", false);
    const bool collapsed = root->state().panels.find(Panel::Browser)->collapsed;
    const auto preferredWidth = root->state().panels.find(Panel::Browser)->width;
    require(root->setMixView(true, false) && !root->browser.isVisible(),
            "docked Mix View keeps the ordinary Browser hidden");
    require(root->mixViewPanel.focusChannelSearch(), "Mix controls can take keyboard focus");
    const auto *mixFocus = juce::Component::getCurrentlyFocusedComponent();
    require(mixFocus && root->mixViewPanel.isParentOf(mixFocus), "keyboard focus starts in Mix View");
    std::vector<bool> mixSubmissions;
    root->onAskAgent = [&](std::string line, bool mix) {
        require(line == "Tighten the chorus", "the app receives the accepted line");
        mixSubmissions.push_back(mix);
        require(root->showAgentConversation(mix), "an accepted Mix line shows the AI conversation");
        return true;
    };
    root->setFloatingSearchAgentAvailable(true);
    require(commands.manager.invokeDirectly(AppCommands::CommandPalette, false) && search->isShowing() &&
                search->getParentComponent()->getParentComponent() == &root->mixViewPanel,
            "the same command places the palette over docked Mix View");
    require(search->chooseMode(FloatingSearch::Mode::AI), "the injected agent is available in Mix View");
    search->setQuery("Tighten the chorus");
    require(search->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)) && !search->isVisible() &&
                mixSubmissions == std::vector<bool>{true},
            "accepting the AI line dismisses the search and passes its Mix context to the app");
    require(root->agentConversationOverMix() && root->browser.agentChosen() && root->browser.isShowing() &&
                root->browser.getWidth() == 420 && root->browser.search.getText() == "arrangement draft",
            "only the temporary AI Browser appears over Mix at the state-D width");
    require(root->command(AppCommands::ToggleBrowser) && !root->agentConversationOverMix() && !root->browser.isVisible() &&
                root->browser.selected() == originalLabel && root->browser.search.getText() == "arrangement draft" &&
                root->state().panels.find(Panel::Browser)->collapsed == collapsed &&
                root->state().panels.find(Panel::Browser)->width == preferredWidth && mixFocus->hasKeyboardFocus(false),
            "the existing Browser close restores Arrangement preferences and focus to the Mix controls");

    require(root->setMixView(false, false) && root->showAgentConversation(false) && root->browser.agentChosen() &&
                !root->agentConversationOverMix(),
            "the Arrangement chooses AI in the ordinary Browser");
    const auto detachedBrowser = [&]() -> BrowserPanel * {
        for (auto *layer : root->mixViewPanel.getChildren())
            for (auto *view : layer->getChildren())
                if (auto *browser = dynamic_cast<BrowserPanel *>(view))
                    return browser;
        return nullptr;
    };
    const auto checkDetached = [&] {
        BrowserPanel::AgentMode outside;
        outside.project = "same-project";
        outside.cards.push_back({"outside", "Review an outside proposal", 1});
        root->setAgentMode(std::move(outside));
        require(root->showAgentConversation(true) && detachedBrowser(), "a transient outside proposal can open the column");
        BrowserPanel::AgentMode empty;
        empty.project = "same-project";
        root->setAgentMode(std::move(empty));
        require(!detachedBrowser() && !root->agentConversationOverMix(), "loss of the AI label unmounts the whole column");

        BrowserPanel::AgentMode live;
        live.project = "same-project";
        live.canAnswer = true;
        live.cards.push_back({"live", "Review a current proposal", 2});
        root->setAgentMode(std::move(live));
        root->browser.ask.setText("Shared unsent Ask", false);
        std::string rejected;
        root->browser.onRejectCard = [&](const std::string &id) { rejected = id; };
        const auto arrangementBounds = root->browser.getBounds();
        require(root->mixViewPanel.focusChannelSearch(), "the detached Mix controls have the keyboard");
        const auto *previous = juce::Component::getCurrentlyFocusedComponent();
        require(previous && root->mixViewPanel.isParentOf(previous), "detached focus starts inside Mix View");
        require(root->openFloatingSearch(root->mixViewPanel) && search->isShowing() &&
                    search->getTopLevelComponent() == root->mixViewPanel.getTopLevelComponent() &&
                    search->getTopLevelComponent() != root->getTopLevelComponent(),
                "the detached Mix View's direct window-key route puts the palette in its own window");
        require(search->chooseMode(FloatingSearch::Mode::AI), "AI is available in detached Mix search");
        search->setQuery("Tighten the chorus");
        require(search->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)) && !search->isVisible() &&
                    mixSubmissions == std::vector<bool>{true, true}, "detached Mix submits through the same route");
        auto *presentation = detachedBrowser();
        require(presentation && presentation->agentChosen() && presentation->getWidth() == 420 &&
                    presentation->getTopLevelComponent() == root->mixViewPanel.getTopLevelComponent() &&
                    root->browser.getParentComponent() == root.get() && root->browser.getBounds() == arrangementBounds &&
                    root->agentConversationVisible(), "the state-D column appears in Mix and leaves Arrangement intact");
        require(&presentation->agentMode() == &root->browser.agentMode() &&
                    presentation->ask.getTextValue().refersToSameSourceAs(root->browser.ask.getTextValue()) &&
                    presentation->ask.getText() == "Shared unsent Ask",
                "both presentations share the same conversation and the existing Ask draft");
        presentation->ask.setText("Edited in detached Mix", true);
        require(root->browser.ask.getTextValue().toString() == "Edited in detached Mix" &&
                    presentation->pressAgentButton(0, BrowserPanel::CardButton::Reject) && rejected == "live",
                "detached drafts propagate immediately and cards use the original callbacks");
        root->browser.onRejectCard = {};
        require(root->closeAgentConversation() && !detachedBrowser() && previous->hasKeyboardFocus(false) &&
                    root->browser.ask.getTextValue().toString() == "Edited in detached Mix",
                "closing removes the mount and preserves the one draft and detached keyboard focus");
        root->browser.ask.setDraft("Edited in Arrangement while detached is shut");
        require(root->showAgentConversation(true) && detachedBrowser() &&
                    detachedBrowser()->ask.getText() == "Edited in Arrangement while detached is shut",
                "reopening synchronizes the editor before a pending JUCE notification");
    };
    if (native) {
        FloatingHost floating(*root, commands, document->views(), document->view(), [](std::int64_t) { return true; });
        require(detachMixView(floating, *root, true), "detach the native Mix View");
        checkDetached();
        require(detachMixView(floating, *root, false) && !detachedBrowser() && !root->agentConversationOverMix(),
                "reattachment removes the detached column before Mix moves home");
        root->removeFromDesktop();
    } else {
        UiPeerRoot detachedWindow;
        detachedWindow.setSize(root->getWidth(), root->getHeight());
        require(root->setMixView(true, true), "detach Mix View from Arrangement for a software peer");
        detachedWindow.addAndMakeVisible(root->mixViewPanel);
        root->mixViewPanel.setBounds(detachedWindow.getLocalBounds());
        detachedWindow.setVisible(true);
        detachedWindow.addToDesktop(0);
        checkDetached();
        require(root->setMixView(false, true) && !detachedBrowser(), "project state closure unmounts the software view");
        root->addChildComponent(root->mixViewPanel);
    }
}
} // namespace

int main() {
    adi::uitest::noDialogs();
    juce::ScopedJuceInitialiser_GUI init;
#if JUCE_LOG_ASSERTIONS
    adi::uitest::AssertionWatch assertions;
#endif
    try {
        modesAndDrafts();
        runsLocalSearchActions();
        rootPlacement();
#if JUCE_LOG_ASSERTIONS
        require(assertions.count() == 0, "floating search must avoid unexpected JUCE assertions");
#endif
        std::puts("PASS -- floating search mode drafts, local Browser and command routing and AI submit gate");
        return 0;
    } catch (const std::exception &error) {
        std::printf("FAIL -- %s\n", error.what());
        return 1;
    }
}

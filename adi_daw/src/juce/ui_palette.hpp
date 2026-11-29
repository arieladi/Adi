// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "ui_browser.hpp"
#include "adi/ui/fuzzy_match.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace adi::ui {

class AdiRootComponent;

/// The floating search from the Browser sheet (ADR-0262 d4, states E and F).
/// The app places and shows the component and handles accepted AI requests.
class FloatingSearch final : public juce::Component {
  public:
    enum class Mode { Samples, Devices, AI, Commands };

    explicit FloatingSearch(AdiRootComponent &);
    void open();
    void dismiss();
    void setAgentAvailable(bool);
    // Refresh an open list after the Browser publishes a new listing.
    void refreshSources();
    [[nodiscard]] bool chooseMode(Mode);
    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    void setQuery(juce::String);
    [[nodiscard]] juce::String query() const { return field_.getText(); }

    std::function<bool(std::string)> onSubmitAgent;
    // Whether the search still held keyboard focus before being hidden.
    std::function<void(bool heldFocus)> onDismiss;

    bool keyPressed(const juce::KeyPress &) override;
    void paint(juce::Graphics &) override;
    void resized() override;
    void mouseUp(const juce::MouseEvent &) override;

    static constexpr int kWidth = 860;

  private:
    static constexpr int kFieldHeight = 44, kHeader = 70, kRow = 27, kRows = 6, kFooter = 32;
    static constexpr std::size_t kLibraryResults = 128;

    struct ModeButton final : juce::Button {
        ModeButton(Mode, const juce::String &);
        void paintButton(juce::Graphics &, bool over, bool down) override;
        Mode mode;
    };
    struct Field final : juce::TextEditor {
        std::function<bool(const juce::KeyPress &)> intercept;
        bool keyPressed(const juce::KeyPress &key) override {
            return intercept(key) || juce::TextEditor::keyPressed(key);
        }
    };
    struct CommandRow {
        int id;
        std::string label, hint;
        bool enabled;
        fuzzy::Score score;
        std::vector<std::size_t> marked;
    };

    void refill();
    void refreshQuery();
    void select(int row, bool preview);
    void selectPreview();
    void stopPreview();
    void activate();
    void moveMode(int);
    [[nodiscard]] int rowCount() const noexcept;
    [[nodiscard]] int firstRow() const noexcept;
    [[nodiscard]] juce::Rectangle<int> resultArea() const noexcept;

    AdiRootComponent &root_;
    Field field_;
    std::array<ModeButton, 4> modes_{{{Mode::Samples, "Samples"}, {Mode::Devices, "Devices"},
                                      {Mode::AI, "AI"}, {Mode::Commands, "Commands"}}};
    std::array<juce::String, 4> drafts_;
    BrowserPanel::PreviewToggle previewToggle_;
    std::filesystem::path previewPath_;
    std::vector<BrowserPanel::SearchItem> libraryRows_;
    std::vector<CommandRow> commandRows_;
    Mode mode_ = Mode::Samples;
    bool agentAvailable_ = false;
    bool open_ = false;
    int selected_ = -1;
};

} // namespace adi::ui

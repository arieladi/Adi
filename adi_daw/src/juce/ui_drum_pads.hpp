// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_shell.hpp"
#include "adi/ui/note_geometry.hpp"
#include "adi/drum_pad.hpp"
#include "adi/media/media_ops.hpp"

namespace adi::ui {
// The sixteen visible pads are a window on the rack's Receive notes (manual 24.6.1).
// No component owns the mapping. Edit the chains and read the next project snapshot.
struct DevicePanelView::DrumPads final : juce::Component, juce::FileDragAndDropTarget, juce::DragAndDropTarget {
    static constexpr int width = 268, overview = 24;
    struct Entry {
        std::int64_t id;
        std::string name;
        bool muted, soloed;
    };
    struct Pad final : juce::Component {
        DrumPads &grid;
        struct PreviewButton final : juce::TextButton {
            Pad &pad;
            explicit PreviewButton(Pad &cell) : juce::TextButton(">"), pad(cell) {}
            void mouseDown(const juce::MouseEvent &e) override {
                juce::TextButton::mouseDown(e);
                if (e.mods.isLeftButtonDown()) pad.grid.preview(pad.key);
            }
            void mouseUp(const juce::MouseEvent &e) override {
                if (pad.grid.playing==pad.key) pad.grid.release();
                juce::TextButton::mouseUp(e);
            }
            void focusLost(FocusChangeType reason) override {
                if (pad.grid.playing==pad.key) pad.grid.release();
                juce::TextButton::focusLost(reason);
            }
        } listen{*this};
        struct PadSwitch final : juce::TextButton {
            Pad &pad;
            struct Press {
                int note;
                std::vector<Entry> shown;
            };
            std::optional<Press> press;
            PadSwitch(Pad &cell, bool isSolo) : juce::TextButton(isSolo ? "S" : "M"), pad(cell) {
                onClick = [this, isSolo] {
                    // Changing banks reuses this button. Another edit of the pressed pad's chains cancels the
                    // click, but not one elsewhere, as the track name that this very click stored.
                    const int note = press ? press->note : pad.key;
                    if (press && !std::ranges::equal(press->shown, pad.grid.notes[static_cast<std::size_t>(note)],
                            [](const Entry &a, const Entry &b) {
                                return a.id==b.id && a.muted==b.muted && a.soloed==b.soloed;
                            })) return;
                    pad.grid.toggle(note, isSolo);
                };
            }
            void mouseDown(const juce::MouseEvent &e) override {
                press = Press{pad.key, pad.grid.notes[static_cast<std::size_t>(pad.key)]};
                juce::TextButton::mouseDown(e);
            }
            void mouseUp(const juce::MouseEvent &e) override {
                const juce::Component::SafePointer<PadSwitch> alive(this);
                juce::TextButton::mouseUp(e);
                if (alive) press.reset();
            }
        } mute{*this, false}, solo{*this, true};
        std::array<juce::TextButton *, 3> padButtons() { return {&mute, &listen, &solo}; }
        HotSwapButton swap;
        int pressedNote = -1;
        int key = -1, dragKey = -1;
        bool moving = false;
        explicit Pad(DrumPads &view) : grid(view) {
            mute.setTitle("Mute");
            listen.setTitle("Preview");
            solo.setTitle("Solo");
            swap.setTitle("Hot-Swap Sample");
            swap.setTooltip("Hot-Swap Sample");
            swap.onStateChange = [this] { if (swap.isDown()) pressedNote = key; };
            swap.onClick = [this] {
                const int pressed = std::exchange(pressedNote, -1);
                if ((pressed >= 0 && pressed != key) || !grid.current() || !grid.panel.data ||
                    grid.notes[static_cast<std::size_t>(key)].size() > 1) return;
                grid.selectNote(key);
                grid.panel.requestHotSwap(*grid.panel.data, key, grid.panel.menuEpoch_);
            };
            addChildComponent(swap);
            for (auto *button : padButtons()) {
                button->getProperties().set("live.small", true);
                button->setTooltip(button->getTitle());
                addChildComponent(button);
            }
        }
        void bind(int note) {
            key = note;
            setTitle(noteName(key));
            const auto &entries = grid.notes[static_cast<std::size_t>(key)];
            setName(entries.empty() || (entries.size()==1 && entries.front().name.empty()) ? getTitle()
                    : entries.size()>1 ? juce::String("Multi") : juce::String(entries.front().name));
            const auto state = [&](juce::TextButton &button, auto member) {
                const auto count = std::ranges::count_if(entries, member);
                button.setToggleState(count!=0, juce::dontSendNotification);
                button.setAlpha(count!=0 && count!=std::ssize(entries) ? .6f : 1.f);
            };
            state(mute, &Entry::muted);
            state(solo, &Entry::soloed);
            for (auto *button : padButtons()) button->setVisible(!entries.empty());
            swap.setEnabled(entries.size() <= 1);
            swap.setVisible(swap.isEnabled() && isMouseOver(true));
            repaint();
        }
        void mouseEnter(const juce::MouseEvent &) override { swap.setVisible(swap.isEnabled()); }
        void mouseExit(const juce::MouseEvent &) override { if (!isMouseOver(true)) swap.setVisible(false); }
        void resized() override {
            auto buttons = getLocalBounds().removeFromBottom(std::min(getHeight()/2, 16));
            swap.setBounds(buttons.removeFromRight(getWidth()/4));
            mute.setBounds(buttons.removeFromLeft(getWidth()/4));
            solo.setBounds(buttons.removeFromRight(getWidth()/4));
            listen.setBounds(buttons);
        }
        void paint(juce::Graphics &g) override {
            const bool filled = listen.isVisible();
            g.fillAll(grid.target == key || grid.playing == key ? look::accent
                    : grid.selected == key ? look::focus : filled ? look::button : look::field);
            g.setColour(grid.playing==key || grid.target==key ? look::ink : look::text);
            auto label = getLocalBounds().reduced(2,0);
            if (filled) label.setBottom(listen.getY());
            g.setFont(look::font(11.f));
            g.drawText(getName(), label, juce::Justification::centred);
        }
        void mouseDown(const juce::MouseEvent &) override {
            moving = false;
            // Scrolling rebinds this cell, but the drag still belongs to the pressed note.
            dragKey = listen.isVisible() && grid.current() ? key : -1;
            grid.selectNote(key);
            if (grid.isShowing()) grid.grabKeyboardFocus();
        }
        void mouseDrag(const juce::MouseEvent &e) override {
            const int to = grid.keyAt(e.getEventRelativeTo(&grid).getPosition());
            if (dragKey >= 0 && to != dragKey) moving = true;
            if (moving) grid.highlight(to);
        }
        void mouseUp(const juce::MouseEvent &e) override {
            const int from = std::exchange(dragKey, -1);
            if (!std::exchange(moving, false) && (from < 0 || !movedPastSlop(e))) return;
            grid.highlight(-1);
            const int to = grid.keyAt(e.getEventRelativeTo(&grid).getPosition());
            if (to>=0 && to!=from && grid.current() && grid.root.swapDrumPads)
                grid.root.swapDrumPads(grid.track, grid.rack, from, to, padModifierDown(e.mods));
        }
    };
    DevicePanelView &panel;
    AdiRootComponent &root;
    juce::ListBox &list;
    const std::int64_t track, rack;
    std::array<std::vector<Entry>, 128> notes;
    std::array<std::unique_ptr<Pad>, 16> cells;
    std::uint64_t generation = 0;
    int first = 36, selected = -1, playing = -1, target = -1;
    int anchor = 0, origin = 0, lastY = 0;

    DrumPads(DevicePanelView &owner, juce::ListBox &chains)
        : panel(owner), root(owner.strip.root), list(chains), track(owner.data->track), rack(owner.id) {
        setTitle("Pad View");
        setWantsKeyboardFocus(true);
        for (auto &pad : cells) {
            pad = std::make_unique<Pad>(*this);
            addAndMakeVisible(*pad);
        }
        refresh();
    }
    ~DrumPads() override { release(); }
    bool current() const { return panel.validTarget() && generation==root.projectViewGeneration(); }
    void refresh() {
        generation = root.projectViewGeneration();
        for (auto &entries : notes) entries.clear();
        if (const auto *node = root.reader().findTrack(track)) {
            for (const auto &row : node->rackChains) {
                if (row.rack!=rack || !row.drum || row.drum->isReturn || !row.hasDevices) continue;
                const auto add = [&](std::size_t key) {
                    notes[key].push_back({row.id, row.name, row.muted, row.soloed});
                };
                if (row.drum->receive)
                    add(static_cast<std::size_t>(*row.drum->receive));
                else
                    for (std::size_t key = 0; key < notes.size(); ++key) add(key);
            }
        }
        show(first);
    }
    void show(int start) {
        const auto next = std::clamp(start, 0, 112);
        if (first!=next) release();
        first = next;
        for (std::size_t i = 0; i < cells.size(); ++i) cells[i]->bind(first + static_cast<int>(i));
        repaint();
    }
    void selectNote(int key) {
        if (!current() || !panel.data) return;
        selected = key;
        const auto &entries = notes[static_cast<std::size_t>(key)];
        juce::SparseSet<int> picked;
        int i = 0;
        for (const auto &chain : panel.data->rackChains) {
            if (chain.isReturn) continue;
            if (std::ranges::find(entries, chain.id, &Entry::id) != entries.end()) picked.addRange({i,i+1});
            ++i;
        }
        list.setSelectedRows(picked, juce::dontSendNotification);
        if (!picked.isEmpty()) list.scrollToEnsureRowIsOnscreen(picked[0]);
        repaint();
    }
    void toggle(int key, bool solo) {
        if (!current()) return;
        const auto &entries = notes[static_cast<std::size_t>(key)];
        const auto member = solo ? &Entry::soloed : &Entry::muted;
        const bool on = !std::ranges::all_of(entries, member);
        std::vector<OpRequest> ops;
        for (const auto &entry : entries) {
            if (entry.*member == on) continue;
            auto &op = ops.emplace_back();
            op.opType = solo ? "chain.setSolo" : "chain.setMute";
            op.payload = {{"id",entry.id},{solo ? "soloed" : "muted",on}};
            op.label = solo ? "Solo Drum Pad" : "Mute Drum Pad";
        }
        root.submitEdits(std::move(ops));
    }
    void preview(int key) {
        if (!current() || !root.previewMidiNote) return;
        release();
        selectNote(key);
        if (root.previewMidiNote(track,key,100,true)) playing = key;
        repaint();
    }
    void release() {
        if (std::exchange(playing,-1) < 0) return;
        if (root.stopMidiPreview) root.stopMidiPreview();
        repaint();
    }
    void visibilityChanged() override { if (!isVisible()) release(); }
    void focusLost(FocusChangeType) override { release(); }
    void resized() override {
        const auto w = std::max(0, getWidth()-overview);
        for (std::size_t i = 0; i < cells.size(); ++i) {
            const auto x = static_cast<int>(i%4), y = 3-static_cast<int>(i/4);
            const auto box = juce::Rectangle<int>::leftTopRightBottom(
                overview+x*w/4, y*getHeight()/4, overview+(x+1)*w/4, (y+1)*getHeight()/4);
            cells[i]->setBounds(box.reduced(1));
        }
    }
    void paint(juce::Graphics &g) override {
        const int h = getHeight();
        for (int key = 0; key < 128; ++key) {
            const int row = 31-key/4;
            g.setColour(notes[static_cast<std::size_t>(key)].empty() ? look::field : look::text);
            g.fillRect(1+(key%4)*5, row*h/32, 4, std::max(1, (row+1)*h/32-row*h/32-1));
        }
        g.setColour(look::accent);
        g.drawRect(0,(28-first/4)*h/32,21,std::max(1,h/8),1);
    }
    bool keyPressed(const juce::KeyPress &key) override {
        const auto code = key.getKeyCode();
        if (code == juce::KeyPress::escapeKey) {
            for (auto &cell : cells) {
                if (cell->dragKey < 0) continue;
                cell->dragKey = -1;
                cell->moving = false;
                highlight(-1);
                return true;
            }
        }
        if (code!=juce::KeyPress::upKey && code!=juce::KeyPress::downKey) return false;
        const int step = padModifierDown(key.getModifiers()) ? 4 : 16;
        show(first + (code==juce::KeyPress::upKey ? step : -step));
        return true;
    }
    void mouseDown(const juce::MouseEvent &e) override {
        anchor = lastY = e.y;
        origin = first;
    }
    void mouseDrag(const juce::MouseEvent &e) override {
        lastY = e.y;
        const int step = padModifierDown(e.mods) ? 4 : 16;
        const double delta = static_cast<double>(anchor-e.y)*128.0/std::max(1,getHeight());
        show(origin + step*static_cast<int>(std::lround(delta/step)));
    }
    void mouseUp(const juce::MouseEvent &e) override {
        if (e.y != lastY) mouseDrag(e);
    }
    int keyAt(juce::Point<int> point) const {
        for (const auto &cell : cells)
            if (cell->getBounds().contains(point)) return cell->key;
        return -1;
    }
    void highlight(int key) {
        if (target != key) {
            target = key;
            repaint();
        }
    }
    static bool padModifierDown(juce::ModifierKeys mods) {
#if JUCE_MAC
        return mods.isCommandDown();
#else
        return mods.isAltDown();
#endif
    }
    bool isInterestedInFileDrag(const juce::StringArray &files) override {
        return current() && root.loadDrumSamples && isMediaFileDrag(files);
    }
    void fileDragMove(const juce::StringArray &, int x, int y) override { highlight(keyAt({x,y})); }
    void fileDragExit(const juce::StringArray &) override { highlight(-1); }
    void filesDropped(const juce::StringArray &files, int x, int y) override {
        highlight(-1);
        const auto key = keyAt({x,y});
        if (key<0 || !isInterestedInFileDrag(files)) return;
        std::vector<std::filesystem::path> paths;
        for (const auto &file : files) paths.push_back(media::pathFromUtf8(file.toStdString()));
        root.loadDrumSamples(track,rack,key,paths,paths.size()>1 && padModifierDown(juce::ModifierKeys::getCurrentModifiers()));
    }
    bool isInterestedInDragSource(const SourceDetails &details) override {
        return (current() && root.loadDrumDevice && root.browser.acceptsDeviceDrop(details)) ||
               isInterestedInFileDrag(BrowserPanel::droppedFiles(details.description));
    }
    void itemDragMove(const SourceDetails &details) override { highlight(keyAt(details.localPosition)); }
    void itemDragExit(const SourceDetails &) override { highlight(-1); }
    void itemDropped(const SourceDetails &details) override {
        if (root.browser.acceptsDeviceDrop(details)) {
            highlight(-1);
            const auto key = keyAt(details.localPosition);
            if (key>=0 && current()) root.browser.dropOnDrum(details,{track,rack,key});
            return;
        }
        filesDropped(BrowserPanel::droppedFiles(details.description),details.localPosition.x,details.localPosition.y);
    }
};
}  // namespace adi::ui

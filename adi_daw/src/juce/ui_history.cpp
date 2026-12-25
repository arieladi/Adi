// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_history.hpp"
#include "ui_look.hpp"
#include <algorithm>
#include <map>
namespace adi::ui {
namespace {
juce::String historyTime(std::int64_t utcMicros) {
    return utcMicros != 0 ? juce::Time(utcMicros / 1000).formatted("%Y-%m-%d %H:%M") : juce::String{};
}
juce::String limits(bool steps, bool bytes) {
    if (steps && bytes) return "Step and byte limits";
    return steps ? "Step limit" : "Byte limit";
}
juce::String retentionSummaryFor(const History::Timeline &timeline) {
    const auto &budget = timeline.retention;
    if (budget.maxTransactions == 0) return {};
    const auto count = juce::String(timeline.undoSteps);
    const auto steps = count + (timeline.undoSteps == 1 ? " step" : " steps");
    const bool cropped = timeline.baseSeq > 0 && timeline.originSeq != timeline.baseSeq;
    auto text = "Undo to " + juce::String(cropped ? "retained boundary" : "project start") + " in " + steps;
    if (cropped && (budget.stepBoundary || budget.byteBoundary))
        text += "\n" + limits(budget.stepBoundary, budget.byteBoundary) + " set this boundary";
    const bool overSteps = budget.stepLimit() || budget.protectedTransactions > budget.maxTransactions;
    const bool overBytes = budget.byteLimit() || budget.protectedBytes > budget.maxBytes;
    if (overSteps || overBytes)
        text += "\n" + limits(overSteps, overBytes) +
                (budget.protectedOverBudget() ? " exceeded by protected history" : " exceeded; edits still allowed");
    if (!budget.stepBoundary && !budget.byteBoundary && !overSteps && !overBytes)
        text += "\nLimits " + juce::String(budget.maxTransactions) + " steps or " +
                (budget.maxBytes >= 1000000 ? juce::String(static_cast<double>(budget.maxBytes) / 1000000.0, 0) + " MB"
                                            : juce::String(budget.maxBytes) + " bytes");
    return text;
}
} // namespace
UndoHistoryPanel::UndoHistoryPanel() {
    setTitle("Undo History");
    close_.setTitle("Close Undo History");
    close_.onClick = [this] { setVisible(false); };
    addAndMakeVisible(close_);
    list.setModel(this);
    list.setRowHeight(kRowHeight);
    list.setColour(juce::ListBox::backgroundColourId, look::panel);
    list.setColour(juce::ListBox::outlineColourId, look::outline);
    list.setOutlineThickness(1);
    addAndMakeVisible(list);
    retentionText_.setFont(look::font(look::fontCaption));
    retentionText_.setColour(juce::Label::textColourId, look::textDim);
    addAndMakeVisible(retentionText_);
    for (auto *tab : {&stepsTab, &snapshotsTab})
        addAndMakeVisible(tab);
    for (auto *button : {&restoreKeptRedoButton, &revertButton, &renameButton, &removeButton, &cancelButton})
        addChildComponent(button);
    for (auto *button : {&dropBranchButton, &manageSnapshotsButton, &allowGrowthButton})
        addChildComponent(button);
    addChildComponent(snapshotName);
    snapshotName.setTitle("Snapshot name");
    restoreKeptRedoButton.setTitle("Restore Kept Redo");
    stepsTab.onClick = [this] { showSnapshots(false); };
    snapshotsTab.onClick = [this] { showSnapshots(true); };
    dropBranchButton.onClick = [this] { showDropBranchMenu(); };
    manageSnapshotsButton.onClick = [this] {
        if (protectedOverBudget_ && !growthAllowed_ && removeSnapshot && !snapshots_.empty() && !showSnapshots_)
            showSnapshots(true);
    };
    allowGrowthButton.onClick = [this] {
        if (!protectedOverBudget_)
            return;
        growthAllowed_ = !growthAllowed_;
        updateActions();
    };
    restoreKeptRedoButton.onClick = [this] {
        const auto index = list.getSelectedRow();
        if (const auto *row = stepRow(index); !showSnapshots_ && row && row->keptRedoBranchId)
            restoreRow(index);
    };
    revertButton.onClick = [this] { revertSelectedSnapshot(); };
    renameButton.onClick = [this] { renameSelectedSnapshot(); };
    removeButton.onClick = [this] {
        if (const auto *snapshot = selectedSnapshot(); snapshot && removeSnapshot && removeSnapshot(snapshot->id))
            refresh();
    };
    cancelButton.onClick = [this] { cancelSnapshotRename(); };
    snapshotName.onTextChange = [this] {
        if (renaming_)
            renameButton.setEnabled(snapshotName.getText().trim().isNotEmpty());
    };
    snapshotName.onReturnKey = [this] { renameSelectedSnapshot(); };
    snapshotName.onEscapeKey = [this] { cancelSnapshotRename(); };
    showSnapshots(false);
}
UndoHistoryPanel::~UndoHistoryPanel() { list.setModel(nullptr); }
void UndoHistoryPanel::projectSavedAs(const std::string &fileName) {
    const auto open = rootLabel.find("\u201c");
    rootLabel = (open == std::string::npos ? rootLabel + ": " : rootLabel.substr(0, open)) + "\u201c" + fileName +
                "\u201d";
    refresh();
}
void UndoHistoryPanel::refresh() {
    std::optional<std::int64_t> selected;
    if (const auto *snapshot = selectedSnapshot())
        selected = snapshot->id;
    rows_.clear();
    snapshots_.clear();
    savedBranches_.clear();
    currentStep_ = -1;
    protectedOverBudget_ = false;
    error_.clear();
    retentionText_.setText({}, juce::dontSendNotification);
    if (!read) {
        list.updateContent();
        updateActions();
        return;
    }
    const auto timeline = read();
    if (!timeline.error.empty()) {
        error_ = timeline.error;
        list.updateContent();
        updateActions();
        return;
    }
    retentionText_.setText(retentionSummaryFor(timeline), juce::dontSendNotification);
    protectedOverBudget_ = timeline.retention.maxTransactions != 0 && timeline.retention.protectedOverBudget();
    if (!protectedOverBudget_)
        growthAllowed_ = false;
    std::map<std::int64_t, std::string> branchNames;
    for (const auto &branch : timeline.branches) {
        branchNames[branch.id] = branch.name;
        if (protectedOverBudget_ && !branch.isCurrent) {
            auto label = juce::String::fromUTF8(branch.name.c_str());
            if (label.isEmpty()) label = "Branch " + juce::String(branch.id);
            const auto when = historyTime(branch.createdUtc);
            if (when.isNotEmpty()) label += " (" + when + ")";
            savedBranches_.push_back({branch.id, std::move(label)});
        }
    }
    int currentSnapshot = -1;
    for (const auto &snapshot : timeline.snapshots) {
        if (selected == snapshot.id)
            currentSnapshot = static_cast<int>(snapshots_.size());
        snapshots_.push_back({snapshot.id, snapshot.name, historyTime(snapshot.createdUtc)});
    }
    const auto opening = openingHead ? openingHead : timeline.originSeq;
    const bool atOpening = timeline.headSeq == opening;
    const bool cropped = timeline.baseSeq > 0 && timeline.originSeq != timeline.baseSeq;
    for (const auto &s : timeline.steps) {
        Row row;
        row.txnId = s.step.txnId;
        row.label = s.step.label.empty() ? "Change" : s.step.label;
        row.time = historyTime(s.createdUtc);
        row.applied = s.applied;
        row.otherBranch = !s.onCurrentLine;
        row.current = !atOpening && timeline.headSeq == s.step.lastSeq;
        if (row.otherBranch && !s.branchIds.empty())
            row.detail = "on " + (branchNames[s.branchIds.front()].empty() ? std::string("another branch")
                                                                          : branchNames[s.branchIds.front()]);
        if (opening == s.step.lastSeq)
            row.detail += (row.detail.empty() ? "" : ", ") + std::string("Project opened here");
        if (cropped && s.onCurrentLine && s.parentSeq == timeline.baseSeq)
            row.detail += (row.detail.empty() ? "" : ", ") + std::string("Undo ends before this step");
        for (const auto id : s.snapshotIds)
            for (const auto &snap : timeline.snapshots)
                if (snap.id == id)
                    row.detail += (row.detail.empty() ? "" : ", ") + std::string("◆ ") + snap.name;
        if (row.current)
            currentStep_ = static_cast<int>(rows_.size());
        rows_.push_back(std::move(row));
    }
    if (opening != timeline.originSeq) {
        Row origin;
        for (const auto &snapshot : timeline.snapshots)
            if (!snapshot.opSeq || snapshot.opSeq == timeline.originSeq)
                origin.detail += (origin.detail.empty() ? "" : ", ") + std::string("\u25c6 ") + snapshot.name;
        if (!origin.detail.empty()) {
            origin.label = "Project created";
            origin.applied = true;
            origin.current = timeline.headSeq == timeline.originSeq;
            if (origin.current)
                currentStep_ = static_cast<int>(rows_.size());
            rows_.push_back(std::move(origin));
        }
    }
    // Kept Redo lines have a captured state even if no step identifies their old tip.
    for (auto branch = timeline.branches.rbegin(); branch != timeline.branches.rend(); ++branch) {
        if (!branch->keptRedoStateHash || branch->keptRedoStateHash->empty())
            continue;
        Row row;
        row.label = "Kept Redo";
        row.detail = branch->name;
        row.time = historyTime(branch->createdUtc);
        row.otherBranch = !branch->isCurrent;
        row.keptRedoBranchId = branch->id;
        rows_.push_back(std::move(row));
    }
    // The opening event has its own row even when earlier edits remain visible.
    {
        Row root;
        root.label = rootLabel;
        root.time = historyTime(openedUtc);
        root.applied = true;
        root.root = true;
        root.current = atOpening;
        for (const auto &snap : timeline.snapshots) {
            const auto snapshotHead = snap.opSeq ? snap.opSeq : timeline.originSeq;
            if (snapshotHead == opening)
                root.detail += (root.detail.empty() ? "" : ", ") + std::string("\u25c6 ") + snap.name;
        }
        if (root.current)
            currentStep_ = static_cast<int>(rows_.size());
        rows_.push_back(std::move(root));
    }
    list.updateContent();
    const int current = showSnapshots_ ? currentSnapshot : currentStep_;
    if (current >= 0)
        list.selectRow(current, true, true);
    else
        list.deselectAllRows();
    updateActions();
    repaint();
}
// SC-681: Delete is the panel's while it has the keyboard, as in the Browser. The panel deletes
// nothing, and the key never reaches the song's selected track or clip. Its list and name field take
// their keys first; the Undo and Redo keys go on to the song.
bool UndoHistoryPanel::keyPressed(const juce::KeyPress &key) { return isDeleteKey && isDeleteKey(key); }
void UndoHistoryPanel::paint(juce::Graphics &g) {
    g.fillAll(look::frame);
    if (!error_.empty()) {
        g.setColour(look::text);
        g.setFont(look::font(look::fontBody));
        g.drawFittedText(juce::String::fromUTF8(error_.c_str()), getLocalBounds().reduced(8), juce::Justification::topLeft, 3);
    }
}
void UndoHistoryPanel::resized() {
    auto area = getLocalBounds().reduced(4);
    auto tabs = area.removeFromTop(25);
    close_.setBounds(tabs.removeFromRight(25).reduced(2, 0));
    stepsTab.setBounds(tabs.removeFromLeft(76).reduced(2, 0));
    snapshotsTab.setBounds(tabs.removeFromLeft(96).reduced(2, 0));
    area.removeFromTop(4);
    const auto retention = retentionText_.getText();
    retentionText_.setBounds(area.removeFromTop(retention.isEmpty() ? 0 :
        17 * juce::StringArray::fromLines(retention).size()).reduced(4, 0));
    if (allowGrowthButton.isVisible()) {
        auto choices = area.removeFromTop(25);
        if (dropBranchButton.isVisible()) {
            const int width = choices.getWidth() / 3;
            dropBranchButton.setBounds(choices.removeFromLeft(width).reduced(2, 0));
            manageSnapshotsButton.setBounds(choices.removeFromLeft(width).reduced(2, 0));
            allowGrowthButton.setBounds(choices.reduced(2, 0));
        } else {
            allowGrowthButton.setBounds(choices.removeFromLeft(104).reduced(2, 0));
        }
        area.removeFromTop(4);
    }
    if (restoreKeptRedoButton.isVisible()) {
        auto actions = area.removeFromBottom(25);
        restoreKeptRedoButton.setBounds(actions.removeFromLeft(76).reduced(2, 0));
        area.removeFromBottom(4);
    } else if (showSnapshots_) {
        auto actions = area.removeFromBottom(25);
        if (renaming_) {
            cancelButton.setBounds(actions.removeFromRight(62).reduced(2, 0));
            renameButton.setBounds(actions.removeFromRight(84).reduced(2, 0));
            snapshotName.setBounds(actions.reduced(2, 0));
        } else {
            revertButton.setBounds(actions.removeFromLeft(65).reduced(2, 0));
            renameButton.setBounds(actions.removeFromLeft(76).reduced(2, 0));
            removeButton.setBounds(actions.removeFromLeft(76).reduced(2, 0));
        }
        area.removeFromBottom(4);
    }
    list.setBounds(area);
}
void UndoHistoryPanel::showSnapshots(bool shouldShow) {
    renaming_.reset();
    list.deselectAllRows();
    showSnapshots_ = shouldShow;
    stepsTab.setToggleState(!showSnapshots_, juce::dontSendNotification);
    snapshotsTab.setToggleState(showSnapshots_, juce::dontSendNotification);
    list.setTitle(showSnapshots_ ? "Project snapshots" : "Undo History steps");
    list.updateContent();
    if (!showSnapshots_ && currentStep_ >= 0)
        list.selectRow(currentStep_, true, true);
    updateActions();
    list.repaint();
}
void UndoHistoryPanel::showDropBranchMenu() {
    if (!protectedOverBudget_ || growthAllowed_ || !dropBranch || savedBranches_.empty())
        return;
    juce::PopupMenu menu;
    const SafePointer<UndoHistoryPanel> alive(this);
    std::map<juce::String, std::size_t> names;
    for (const auto &branch : savedBranches_)
        ++names[branch.label];
    for (const auto &branch : savedBranches_) {
        auto label = "Drop " + branch.label;
        if (names.at(branch.label) > 1)
            label += " #" + juce::String(branch.id);
        menu.addItem(std::move(label), [alive, id = branch.id] {
            if (!alive || !alive->protectedOverBudget_ || alive->growthAllowed_ || !alive->dropBranch ||
                std::none_of(alive->savedBranches_.begin(), alive->savedBranches_.end(),
                             [id](const auto &candidate) { return candidate.id == id; }))
                return;
            const auto drop = alive->dropBranch;
            if (drop(id) && alive)
                alive->refresh();
        });
    }
    if (onDropBranchMenu)
        onDropBranchMenu(std::move(menu));
    else
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&dropBranchButton));
}
const UndoHistoryPanel::Row *UndoHistoryPanel::stepRow(int index) const noexcept {
    return index >= 0 && index < static_cast<int>(rows_.size()) ? &rows_[static_cast<std::size_t>(index)] : nullptr;
}
const UndoHistoryPanel::SnapshotRow *UndoHistoryPanel::selectedSnapshot() const {
    const int index = list.getSelectedRow();
    return showSnapshots_ && index >= 0 && index < static_cast<int>(snapshots_.size()) ?
               &snapshots_[static_cast<std::size_t>(index)] : nullptr;
}
void UndoHistoryPanel::updateActions() {
    const bool choosing = protectedOverBudget_ && !growthAllowed_;
    dropBranchButton.setVisible(choosing);
    dropBranchButton.setEnabled(choosing && dropBranch && !savedBranches_.empty());
    manageSnapshotsButton.setVisible(choosing);
    manageSnapshotsButton.setEnabled(choosing && removeSnapshot && !snapshots_.empty() && !showSnapshots_);
    allowGrowthButton.setVisible(protectedOverBudget_);
    allowGrowthButton.setButtonText(growthAllowed_ ? "Review Limits" : "Allow Growth");
    const auto *row = showSnapshots_ ? nullptr : stepRow(list.getSelectedRow());
    const bool keptRedoSelected = row && row->keptRedoBranchId.has_value();
    restoreKeptRedoButton.setVisible(keptRedoSelected);
    restoreKeptRedoButton.setEnabled(keptRedoSelected && static_cast<bool>(restoreKeptRedo));
    const auto *snapshot = selectedSnapshot();
    if (!snapshot || renaming_ != snapshot->id)
        renaming_.reset();
    const bool editing = renaming_.has_value();
    revertButton.setVisible(showSnapshots_ && !editing);
    removeButton.setVisible(showSnapshots_ && !editing);
    renameButton.setVisible(showSnapshots_);
    cancelButton.setVisible(editing);
    snapshotName.setVisible(editing);
    renameButton.setButtonText(editing ? "Save Name" : "Rename");
    revertButton.setEnabled(snapshot && static_cast<bool>(revertSnapshot));
    renameButton.setEnabled(snapshot && static_cast<bool>(renameSnapshot) &&
                            (!editing || snapshotName.getText().trim().isNotEmpty()));
    removeButton.setEnabled(snapshot && static_cast<bool>(removeSnapshot));
    resized();
}
void UndoHistoryPanel::revertSelectedSnapshot() {
    if (const auto *snapshot = selectedSnapshot(); snapshot && revertSnapshot && revertSnapshot(snapshot->id))
        refresh();
}
void UndoHistoryPanel::renameSelectedSnapshot() {
    const auto *snapshot = selectedSnapshot();
    if (!snapshot || !renameSnapshot)
        return;
    if (!renaming_) {
        renaming_ = snapshot->id;
        snapshotName.setText(juce::String::fromUTF8(snapshot->name.c_str()), false);
        updateActions();
        if (isShowing())
            snapshotName.grabKeyboardFocus();
        snapshotName.selectAll();
        return;
    }
    const auto name = snapshotName.getText().trim();
    if (name.isNotEmpty() && renameSnapshot(*renaming_, name.toStdString())) {
        renaming_.reset();
        refresh();
    }
}
void UndoHistoryPanel::cancelSnapshotRename() {
    renaming_.reset();
    updateActions();
}
int UndoHistoryPanel::getNumRows() { return static_cast<int>(showSnapshots_ ? snapshots_.size() : rows_.size()); }
void UndoHistoryPanel::paintListBoxItem(int index, juce::Graphics &g, int width, int height, bool selected) {
    if (index < 0 || index >= getNumRows())
        return;
    // Live's rows (manual 5.4.2, its figure): a rule under each, the selected one lit.
    if (selected)
        g.fillAll(look::selection);
    g.setColour(look::separator.withAlpha(0.6f));
    g.fillRect(0, height - 1, width, 1);
    if (showSnapshots_) {
        const auto &snapshot = snapshots_[static_cast<std::size_t>(index)];
        const int timeWidth = std::min(width / 2, 120);
        g.setColour(look::text);
        g.setFont(look::font(look::fontBody));
        g.drawText(juce::String::fromUTF8(snapshot.name.c_str()), 6, 0, std::max(0, width - timeWidth - 12),
                   height, juce::Justification::centredLeft, true);
        g.setColour(look::textDim);
        g.setFont(look::font(look::fontCaption));
        if (timeWidth > 6)
            g.drawText(snapshot.time, width - timeWidth, 0, timeWidth - 6, height, juce::Justification::centredRight, true);
        return;
    }
    const auto &row = rows_[static_cast<std::size_t>(index)];
    // An undone step, or one on another branch, greyed, as Live greys the steps after the current one.
    g.setColour(row.applied || row.keptRedoBranchId ? look::text : look::textDim.withAlpha(0.7f));
    g.setFont(look::font(look::fontBody, row.current));
    const int timeWidth = row.time.isEmpty() ? 0 : std::min(width / 3, 120);
    const int detailWidth = row.detail.empty() ? 0 : std::min((width - timeWidth) / 2, 160);
    g.drawText(juce::String::fromUTF8(row.label.c_str()), 6, 0, std::max(0, width - 12 - timeWidth - detailWidth), height,
               juce::Justification::centredLeft, true);
    g.setColour(look::textDim);
    g.setFont(look::font(look::fontCaption));
    if (detailWidth > 0) {
        g.drawText(juce::String::fromUTF8(row.detail.c_str()), width - timeWidth - detailWidth - 6, 0, detailWidth, height,
                   juce::Justification::centredRight, true);
    }
    if (timeWidth > 6)
        g.drawText(row.time, width - timeWidth, 0, timeWidth - 6, height, juce::Justification::centredRight, true);
}
bool UndoHistoryPanel::restoreRow(int index) {
    const auto *row = stepRow(index);
    if (!row)
        return false;
    if (row->keptRedoBranchId) {
        const auto restoreLine = restoreKeptRedo;
        if (!restoreLine)
            return false;
        // Restoring a captured line can reload the document and close this panel.
        const SafePointer<UndoHistoryPanel> alive(this);
        const bool done = restoreLine(*row->keptRedoBranchId);
        if (done && alive)
            alive->refresh();
        return done;
    }
    const bool done = row->root && restoreOpening ? restoreOpening() : restore && restore(row->txnId);
    refresh();
    return done;
}
void UndoHistoryPanel::listBoxItemClicked(int row, const juce::MouseEvent &) {
    const auto *step = stepRow(row);
    if (!showSnapshots_ && step && !step->keptRedoBranchId)
        restoreRow(row);
}
void UndoHistoryPanel::returnKeyPressed(int lastRowSelected) {
    if (showSnapshots_ && !renaming_)
        revertSelectedSnapshot();
    else if (!showSnapshots_)
        restoreRow(lastRowSelected);
}
void UndoHistoryPanel::selectedRowsChanged(int) { updateActions(); }
} // namespace adi::ui

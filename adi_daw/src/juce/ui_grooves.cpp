// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_grooves.hpp"
#include "ui_controls.hpp"
#include "ui_groove_file.hpp"
#include "ui_shell.hpp"
#include "ui_look.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/groove_edit.hpp"
#include "adi/row_ids.hpp"
#include "adi/ui/automation_mode.hpp"
#include "adi/ui/clip_edits.hpp"
#include "adi/ui/waveform.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace adi::ui {
namespace {
constexpr int rowHeight = 21, nameWidth = 132, cellWidth = 62;
constexpr int columns = 5;
constexpr int tableWidth = nameWidth + columns * cellWidth;
std::array<double*,4> values(groove::Pattern& p) {
    return {&p.quantize,&p.timing,&p.random,&p.velocity};
}
const groove::Pattern& entry(const groove::Pool& pool, std::int64_t id) {
    return id < 0 ? groove::swings().at(id) : pool.patterns.at(id);
}
}
GroovePoolView::GroovePoolView(AdiRootComponent& owner) : root_(owner) {
    setTitle("Groove Pool");
    table_.setWantsKeyboardFocus(true);
    viewport_.setViewedComponent(&table_,false);
    viewport_.setScrollBarsShown(true,true);
    addAndMakeVisible(viewport_);
    addAndMakeVisible(amount);
    addAndMakeVisible(swap_);
    swap_.setTooltip("Hot-Swap the selected groove in every clip that uses it.");
    swap_.onClick = [this] { swap(table_.selected,0); };
}
void GroovePoolView::enable() {
    available = true;
    auto& control = root_.transport.grooveAmount;
    root_.transport.addChildComponent(control);
    for (auto* slider : {&amount,&control}) {
        slider->setTitle("Global Groove Amount");
        slider->setTooltip("Scale Timing, Random and Velocity for every groove.");
        slider->setSliderStyle(juce::Slider::LinearBar);
        slider->setTextBoxStyle(juce::Slider::TextBoxLeft,false,60,18);
        slider->setTextValueSuffix("%");
        setSliderRange(*slider, 0, 130, .1);
        slider->setValue(100,juce::dontSendNotification);
        slider->commitOnRelease([this,slider] { setAmount(slider->getValue()); });
    }
}
void GroovePoolView::frame() {
    if (!available) return;
    auto& bar = root_.transport;
    if (seen_ != root_.generation()) {
        seen_ = root_.generation();
        try {
            pool_ = groove::read(root_.editStore().db());
            if (!pool_.patterns.contains(table_.selected))
                table_.selected = pool_.patterns.empty() ? 0 : pool_.patterns.begin()->first;
            if (swapId_ && !pool_.patterns.contains(swapId_)) swapId_ = 0;
            swap_.setEnabled(table_.selected != 0);
            if (bar.hasGroove != !pool_.assignments.empty()) {
                bar.hasGroove = !pool_.assignments.empty();
                bar.resized();
            }
            if (!swapping()) root_.browser.refreshGrooves();
            resized();
            table_.repaint();
        } catch (const std::exception& ex) { root_.say(ex.what()); }
    }
    double shown = pool_.amount;
    if (const auto* snapshot = root_.reader().get()) {
        for (const auto& track : snapshot->tracks) {
            if (!track || track->kind != "master") continue;
            const auto lane = followedLane(*snapshot, "track", track->id, "grooveAmount", root_.timelineTick());
            if (lane.value) shown = std::clamp(*lane.value, 0., 130.);
            break;
        }
    }
    const auto editing = [](const ValueSlider& slider) {
        return slider.isMouseButtonDown(true) || slider.isValueDragging() ||
               (slider.hasKeyboardFocus(true) && !slider.hasKeyboardFocus(false));
    };
    if (!editing(amount) && amount.getValue() != shown)
        amount.setValue(shown, juce::dontSendNotification);
    if (!editing(bar.grooveAmount) && bar.grooveAmount.getValue() != shown)
        bar.grooveAmount.setValue(shown, juce::dontSendNotification);
}
bool GroovePoolView::setAmount(double value) {
    if (value != pool_.amount)
        return root_.submitEdit("groove.setAmount",{{"amount",value}},"Global Groove Amount");
    // Returning to the stored value is an override only when a lane plays.
    // An empty lane cannot drive the control and there is no edit to undo.
    if (const auto snapshot = root_.current()) {
        for (const auto& track : snapshot->tracks) {
            if (!track || track->kind != "master") continue;
            if (followedLane(*snapshot, "track", track->id, "grooveAmount", root_.timelineTick()).value) {
                const auto* lane = laneOf(*snapshot, "track", track->id, "grooveAmount");
                return lane && root_.overrideLane && root_.overrideLane(lane->id);
            }
            break;
        }
    }
    return true;
}
bool GroovePoolView::write(Id id, const groove::Pattern& p) {
    try { return root_.submitEdit("groove.set",groove::edit(id,p),"Edit Groove"); }
    catch (const std::exception& ex) { root_.say(ex.what()); return false; }
}
std::optional<groove::Pattern> GroovePoolView::patternFor(Id key) const {
    if (key < 0) {
        const auto& swings = groove::swings();
        if (const auto found = swings.find(key); found != swings.end())
            return found->second;
        return std::nullopt;
    }
    if (const auto found = pool_.patterns.find(key); found != pool_.patterns.end())
        return found->second;
    return std::nullopt;
}
bool GroovePoolView::tableSelected() const {
    return table_.hasKeyboardFocus(true) && table_.selected != 0;
}
juce::PopupMenu GroovePoolView::tableMenu() {
    juce::PopupMenu menu;
    const auto id = table_.selected;
    if (!pool_.patterns.contains(id)) return menu;
    const SafePointer<GroovePoolView> safe(this);
    menu.addItem("Hot-Swap Groove", [safe, id] { if (safe) safe->swap(id, 0); });
    menu.addItem("Delete", [safe, id] { if (safe) safe->remove(id); });
    return menu;
}
bool GroovePoolView::keyboardMenu() {
    auto menu = tableMenu();
    if (!menu.getNumItems()) return false;
    if (root_.keyboardMenuPresenter)
        root_.keyboardMenuPresenter(table_, menu);
    else
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&table_));
    return true;
}
bool GroovePoolView::removeSelected() {
    return tableSelected() && remove(table_.selected);
}
bool GroovePoolView::remove(Id id) {
    return id != 0 && root_.submitEdit("groove.set",{{"id",id},{"pattern",Payload::object()}},"Remove Groove");
}
bool GroovePoolView::swap(Id id, Id clip) {
    if (swapping()) {
        swapId_ = swapClip_ = 0;
        swap_.setToggleState(false,juce::dontSendNotification);
        root_.browser.refreshGrooves();
        return true;
    }
    if (!id && !clip) return false;
    if (root_.browserArea().isEmpty() && !root_.command(AppCommands::ToggleBrowser)) return false;
    root_.browser.showGrooves();
    swapId_ = id;
    swapClip_ = clip;
    swap_.setToggleState(id != 0,juce::dontSendNotification);
    if (root_.browser.list.isShowing()) root_.browser.list.grabKeyboardFocus();
    return true;
}
bool GroovePoolView::audition(Id key) {
    if (swapClip_) return root_.clipView.pickGroove(swapClip_,key);
    if (!swapId_ || !pool_.patterns.contains(swapId_)) return false;
    try { return write(swapId_,entry(pool_,key)); }
    catch (const std::exception& ex) { root_.say(ex.what()); return false; }
}
void GroovePoolView::resized() {
    auto area = getLocalBounds().reduced(2);
    auto top = area.removeFromTop(22);
    amount.setBounds(top.removeFromRight(64).reduced(1));
    swap_.setBounds(top.removeFromRight(46).reduced(1));
    viewport_.setBounds(area);
    table_.setSize(tableWidth,rowHeight*(1+static_cast<int>(pool_.patterns.size())));
}
void GroovePoolView::paint(juce::Graphics& g) {
    g.fillAll(look::panel);
    g.setColour(look::text);
    g.setFont(look::font(look::fontHeading));
    g.drawText("Groove Pool",6,2,std::max(0,getWidth()-120),20,juce::Justification::centredLeft);
}
void GroovePoolView::Table::paint(juce::Graphics& g) {
    g.fillAll(look::panel);
    g.setColour(look::textDim);
    g.setFont(look::font(look::fontField,true));
    g.drawText("Groove",4,0,nameWidth-6,rowHeight,juce::Justification::centredLeft);
    constexpr std::array labels{"Base","Quantize","Timing","Random","Velocity"};
    for (int i=0; i<columns; ++i)
        g.drawText(labels[static_cast<std::size_t>(i)],nameWidth+i*cellWidth,0,cellWidth,rowHeight,juce::Justification::centred);
    int y = 0;
    for (const auto& [id,p] : panel.pool_.patterns) {
        y += rowHeight;
        if (id==selected) {
            g.setColour(look::selection);
            g.fillRect(0,y,getWidth(),rowHeight);
        }
        const bool used = std::ranges::any_of(panel.pool_.assignments,[id](const auto& pair){return pair.second==id;});
        const auto& show = id==selected && field>0 ? preview : p;
        g.setColour(look::text);
        g.drawText(juce::String::fromUTF8(show.name.c_str()),4,y,nameWidth-6,rowHeight,juce::Justification::centredLeft);
        if (!used) g.setColour(look::textDim);
        const auto division = std::ranges::find(groove::divisions,show.base,&groove::Division::ticks);
        g.drawText(division==groove::divisions.end() ? "1/"+juce::String(static_cast<int>(4*textproj::kPPQ/show.base))
                                                     : juce::String(division->label),
                   nameWidth,y,cellWidth,rowHeight,juce::Justification::centred);
        int x = nameWidth + cellWidth;
        for (double v : {show.quantize,show.timing,show.random,show.velocity}) {
            g.drawText(juce::String(v,1)+"%",x,y,cellWidth,rowHeight,juce::Justification::centred);
            x += cellWidth;
        }
    }
}
void GroovePoolView::Table::mouseDown(const juce::MouseEvent& e) {
    field = -1;
    const int index = e.y/rowHeight-1;
    if (index<0 || index>=static_cast<int>(panel.pool_.patterns.size())) return;
    const auto it = std::next(panel.pool_.patterns.begin(),index);
    selected = it->first;
    preview = it->second;
    if (isShowing()) grabKeyboardFocus();
    repaint();
    if (e.mods.isPopupMenu() || (e.x>=nameWidth && e.x<nameWidth+cellWidth)) {
        juce::PopupMenu menu;
        const juce::Component::SafePointer<GroovePoolView> safe(&panel);
        if (e.mods.isPopupMenu()) {
            menu = panel.tableMenu();
        } else {
            for (const auto division : groove::divisions) {
                menu.addItem(division.label,true,preview.base==division.ticks,
                    [safe,id=selected,division] {
                        if (safe && safe->pool_.patterns.contains(id)) {
                            auto p = safe->pool_.patterns.at(id);
                            p.base = division.ticks;
                            safe->write(id,p);
                        }
                    });
            }
        }
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this));
    } else if (e.x>=nameWidth) {
        field = (e.x-nameWidth)/cellWidth;
        pointer = e.position;
        if (field>0 && field<columns) original = *values(preview)[static_cast<std::size_t>(field-1)];
    }
}
void GroovePoolView::Table::mouseDrag(const juce::MouseEvent& e) {
    if (field>0 && field<columns) {
        auto& v = *values(preview)[static_cast<std::size_t>(field-1)];
        pointer = e.position;
        v = std::clamp(original-e.getDistanceFromDragStartY()*(e.mods.isShiftDown()?.1:1.),field==4?-100.:0.,100.);
        repaint();
    } else if (selected && e.getMouseDownX()<nameWidth && e.mouseWasDraggedSinceMouseDown()) {
        if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this))
            if (!container->isDragAndDropActive()) container->startDragging(BrowserPanel::grooveDescription(selected),this);
    }
}
void GroovePoolView::Table::mouseUp(const juce::MouseEvent& e) {
    // The final motion may arrive only on release. Never start a name drag here. A still release keeps
    // the preview, also when Shift was let go first.
    if (field>0 && field<columns && e.position!=pointer) mouseDrag(e);
    const int column = std::exchange(field,-1);
    if (column>0 && column<columns && *values(preview)[static_cast<std::size_t>(column-1)]!=original)
        panel.write(selected,preview);
}
bool GroovePoolView::Table::keyPressed(const juce::KeyPress& key) {
    if (key == juce::KeyPress::escapeKey && field > 0 && field < columns) {
        field = -1;
        repaint();
        return true;
    }
    if (key != juce::KeyPress::deleteKey && key != juce::KeyPress::backspaceKey) return false;
    panel.remove(selected);
    return true;
}
bool GroovePoolView::isInterestedInDragSource(const SourceDetails& source) {
    return BrowserPanel::droppedGroove(source.description)!=0;
}
void GroovePoolView::itemDropped(const SourceDetails& source) {
    if (const auto key = BrowserPanel::droppedGroove(source.description)) root_.clipView.pickGroove(0,key);
}
bool GroovePoolView::commit(Id clip) {
    return root_.commitEdit(clip_edit::prepareCommitGroove(root_.editStore(),clip,root_.editRate()));
}
bool GroovePoolView::makeClip(Id key, Id track, Id position, const juce::String& file) {
    const auto current = root_.current();
    if (!available || !current || position < 0) return false;
    try {
        // A file dragged to a free lane becomes notes without adding anything to the pool.
        std::optional<groove::Pattern> imported;
        if (file.isNotEmpty()) {
            imported = readGrooveFile(media::pathFromUtf8(file.toStdString()));
            groove::validate(*imported);
        }
        const auto& p = imported ? *imported : entry(pool_,key);
        if (position > std::numeric_limits<Id>::max()-p.length) return false;
        auto edit = insertMidiClips(*current,{track},position,position+p.length);
        if (!edit.refusal.empty()) { root_.say(edit.refusal); return false; }
        auto& store = root_.editStore();
        RowIds ids(store.db());
        edit.ops.push_back(clip_edit::grooveNotes(store,edit.clip,ids.next("event_streams"),p));
        for (auto& request : edit.ops) request.label = "Insert Groove as MIDI";
        if (!root_.submitEdits(std::move(edit.ops))) return false;
        // The canvas still reads the previous frame. Select from the just-published project.
        root_.selectClip(edit.clip);
        return true;
    } catch (const std::exception& ex) { root_.say(ex.what()); return false; }
}
bool GroovePoolView::extract(Id clip, Id replace) {
    try {
        const auto source = engine::readClipDetails(root_.editStore(),clip);
        if (!source.clip || !available) return false;
        const auto* track = root_.reader().findTrack(source.clip->trackId);
        if (!track) return false;
        const auto found = std::ranges::find_if(track->clips,[clip](const auto& row){return row->id==clip;});
        if (found == track->clips.end()) return false;
        const auto& node = **found;
        std::vector<clip_edit::GrooveHit> hits;
        if (node.audio) {
            auto* cache = root_.arrangement.waveforms;
            const auto& audio = *node.audio;
            const auto onsets = cache ? cache->transients(audio) : nullptr;
            const auto peaks = cache ? cache->peaks(audio) : nullptr;
            if (!onsets || !peaks) {
                root_.say("Waiting for transient and waveform analysis. Try Extract Groove again when it finishes.");
                return false;
            }
            const auto& finest = peaks->finest();
            if (!finest.framesPerBin || !finest.channels || !finest.sampleRate ||
                audio.sourceLengthFrames<=0 || audio.sourceStartFrames<0) return false;
            const auto frames = static_cast<std::uint64_t>(audio.sourceLengthFrames);
            const auto first = static_cast<std::uint64_t>(audio.sourceStartFrames);
            const auto map = audio.warpEnabled && audio.warpMarkers
                ? audio::readWarpMap(*audio.warpMarkers,frames) : audio::WarpMapRead{};
            if (audio.warpEnabled && (!map || map.markers.size()<2)) return false;
            for (const auto onset : *onsets) {
                if (onset<first || onset-first>=frames) continue;
                const auto frame = static_cast<Id>(audio.reverse ? frames-1-(onset-first) : onset-first);
                Id tick;
                if (audio.warpEnabled) {
                    const auto right = std::ranges::upper_bound(map.markers,frame,{},&WarpMarker::sourceFrame);
                    if (right == map.markers.end() || right == map.markers.begin()) continue;
                    const auto& left = right[-1];
                    const auto fraction = static_cast<double>(frame-left.sourceFrame) /
                                          static_cast<double>(right->sourceFrame-left.sourceFrame);
                    tick = left.tick + std::llround(fraction*static_cast<double>(right->tick-left.tick));
                } else {
                    const auto seconds = static_cast<double>(frame)/static_cast<double>(finest.sampleRate) -
                                         static_cast<double>(node.contentOffsetNs.value_or(0))*1e-9;
                    const auto* tempo = root_.reader().tempo();
                    if (!tempo || seconds < 0) continue;
                    tick = source.clip->contentOffsetTicks +
                        (tempo->secondsToTicks(tempo->ticksToSeconds(node.posTicks)+seconds)-node.posTicks);
                }
                const auto bin = onset/finest.framesPerBin;
                if (bin >= finest.bins.size()/finest.channels) continue;
                float peak = 0;
                for (std::uint32_t ch=0; ch<finest.channels; ++ch) {
                    const auto& data = finest.bins[static_cast<std::size_t>(bin*finest.channels+ch)];
                    peak = std::max({peak,std::abs(data.minimum),std::abs(data.maximum)});
                }
                if (peak>0) hits.push_back({tick,static_cast<std::uint8_t>(std::clamp(std::lround(127.*peak),1L,127L))});
            }
        }
        auto p = clip_edit::extractGroove(*source.clip,node.lengthTicks,hits);
        if (replace && pool_.patterns.contains(replace)) {
            const auto& old = pool_.patterns.at(replace);
            p.base=old.base; p.timing=old.timing; p.quantize=old.quantize;
            p.velocity=old.velocity; p.random=old.random;
        }
        const auto id = replace ? replace : pool_.nextId();
        if (!write(id,p)) return false;
        table_.selected = id;
        if (!open) root_.command(AppCommands::ToggleGroovePool);
        return true;
    } catch (const std::exception& ex) { root_.say(ex.what()); return false; }
}
} // namespace adi::ui

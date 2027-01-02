// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_clip_controller.hpp"
#include "ui_clipview.hpp"
#include "ui_controls.hpp"
#include "ui_decimal.hpp"
#include "adi/textproj.hpp"
#include "ui_look.hpp"
#include "ui_shell.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/engine/curves.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace adi::ui {
namespace {
constexpr int kChooseController = std::numeric_limits<int>::max();
constexpr int kChoicesPerChannel = controllers::kPitchBend + 1;

bool canEdit(const controllers::Lane& lane) noexcept {
    return lane.id > 0 && lane.error.empty() && lane.channel && *lane.channel >= 0 && *lane.channel < 16 &&
           lane.controller && controllers::validController(*lane.controller);
}

juce::String controllerName(int cc) {
    if (cc == controllers::kChannelPressure)
        return "Channel Pressure";
    if (cc == controllers::kPitchBend)
        return "Pitch Bend";
    const auto name = cc == 1 ? "Mod Wheel" : cc == 7 ? "Volume" : cc == 10 ? "Pan" :
                      cc == 11 ? "Expression" : cc == 64 ? "Sustain" : "Controller";
    return juce::String(name) + " (CC " + juce::String(cc) + ")";
}

juce::String laneName(int channel, int cc) {
    return controllerName(cc) + ", Ch " + juce::String(channel + 1);
}
} // namespace

AudioEnvelopeEditor::AudioEnvelopeEditor(ClipViewPanel& panel) : panel_(panel), elsewhere_(*this) {
    setWantsKeyboardFocus(true);
    juce::Desktop::getInstance().addGlobalMouseListener(&elsewhere_);
    addAndMakeVisible(chooser_);
    chooser_.addItem("Gain",1);
    chooser_.addItem("Transposition",2);
    chooser_.addItem("Sample Offset",3);
    chooser_.onChange=[this] {
        const auto index=chooser_.getSelectedId();
        if(index>=1 && index<=3)choose(static_cast<clip_mod::Lane>(index-1));
    };
    addAndMakeVisible(link_);
    addAndMakeVisible(loop_);
    addAndMakeVisible(clear_);
    link_.onClick=[this]{toggleLink();};
    loop_.onClick=[this]{toggleLoop();};
    clear_.onClick=[this]{data_.points.clear();commit();};
    constexpr std::array titles{"Start","End","Position","Length"};
    for(std::size_t i=0;i<fields_.size();++i) {
        auto& field=fields_[i];
        addAndMakeVisible(field);
        field.setName(titles[i]);
        field.setTooltip(field.getName()+" in beats");
        field.setEditable(true);
        field.onTextChange=[this,i]{changeRegion(i);};
    }
}
AudioEnvelopeEditor::~AudioEnvelopeEditor() {
    juce::Desktop::getInstance().removeGlobalMouseListener(&elsewhere_);
}
void AudioEnvelopeEditor::ClickElsewhere::mouseDown(const juce::MouseEvent& e) {
    // SC-698: a click anywhere but on the editor itself lets go of the chosen breakpoint, also a
    // click that takes no keyboard focus, such as one on the Clip View's title or clip switch.
    // A click on the menu bar or its open popup menu keeps the choice so Edit > Delete can act on it.
    if(e.eventComponent==&editor || (!editor.selected_ && !editor.dragging_))return;
    if(e.eventComponent!=nullptr) {
        if(dynamic_cast<const juce::MenuBarComponent*>(e.eventComponent)!=nullptr ||
           e.eventComponent->findParentComponentOfClass<juce::MenuBarComponent>()!=nullptr)
            return;
        if(const auto* top=e.eventComponent->getTopLevelComponent();
           top!=nullptr && top!=editor.getTopLevelComponent() && top->isCurrentlyModal() &&
           dynamic_cast<const juce::TopLevelWindow*>(top)==nullptr)
            return;
    }
    editor.cancelDrag();
    editor.selected_.reset();
    editor.repaint();
}
void AudioEnvelopeEditor::sync() {
    // SC-698: a chosen breakpoint stays chosen when the clip is read again, until the user clicks
    // elsewhere, chooses another lane or clip, or presses Escape.
    std::optional<std::uint64_t> chosen;
    if(selected_ && *selected_<data_.points.size())chosen=data_.points[*selected_].point_id;
    const auto lane=lane_;
    dragging_=false;
    selected_.reset();
    const auto* details=panel_.details();
    if(!details || !details->modulation) {clip_=0;return;}
    if(clip_!=details->id)chosen.reset();
    clip_=details->id;
    const auto* node=panel_.node();
    const bool beats=node && node->audio && node->audio->warpMode=="beats";
    const bool pitched=node && node->audio && node->audio->warpMode!="re-pitch";
    chooser_.setItemEnabled(2,pitched);
    chooser_.setItemEnabled(3,beats);
    if(!chooser_.isItemEnabled(static_cast<int>(lane_)+1))lane_=clip_mod::Gain;
    chooser_.setSelectedId(static_cast<int>(lane_)+1,juce::dontSendNotification);
    data_=(*details->modulation)[lane_];
    if(lane_!=lane)chosen.reset();
    for(std::size_t i=0;chosen && i<data_.points.size();++i)
        if(data_.points[i].point_id==*chosen)selected_=i;
    const auto end=std::max<std::int64_t>(1,details->endMarkerTicks.value_or(details->lengthTicks.value_or(textproj::kWhole)));
    if(data_.points.empty()) {
        data_.start=std::min(details->contentOffsetTicks,end-1);
        data_.end=end;
        data_.loopStart=details->loopStartTicks;
        data_.length=details->loopLengthTicks.value_or(end);
        if(data_.length<1)data_.length=end;
    }
    auto linkedEnd=end;
    if(details->loopEnabled && details->loopLengthTicks && *details->loopLengthTicks>0 &&
       details->loopStartTicks>=0 &&
       *details->loopLengthTicks<=std::numeric_limits<std::int64_t>::max()-details->loopStartTicks)
        linkedEnd=std::max(linkedEnd,details->loopStartTicks+*details->loopLengthTicks);
    extent_=data_.linked?linkedEnd:std::max(data_.end,data_.loopStart+data_.length);
    link_.setButtonText(data_.linked?"Linked":"Unlinked");
    loop_.setToggleState(data_.loop,juce::dontSendNotification);
    loop_.setEnabled(!data_.linked);
    clear_.setEnabled(!data_.points.empty());
    const std::array ticks{data_.start,data_.end,data_.loopStart,data_.length};
    for(std::size_t i=0;i<fields_.size();++i) {
        auto& field=fields_[i];
        field.setVisible(!data_.linked);
        field.setText(field.getName()+" "+juce::String(static_cast<double>(ticks[i])/textproj::kPPQ,3),
                      juce::dontSendNotification);
    }
    repaint();
}
bool AudioEnvelopeEditor::choose(clip_mod::Lane lane) {
    if(!chooser_.isItemEnabled(static_cast<int>(lane)+1))return false;
    if(lane!=lane_)selected_.reset();
    lane_=lane;sync();return true;
}
bool AudioEnvelopeEditor::commit() {
    if(!clip_ || panel_.clip()!=clip_ || !panel_.envelopesShown())return false;
    const auto ok=panel_.root.submitEdit("audioClip.setEnvelope",clip_mod::edit(clip_,lane_,data_),"Edit Clip Envelope");
    panel_.reread();
    sync();
    return ok;
}
bool AudioEnvelopeEditor::toggleLink() {
    cancelDrag();
    if(data_.points.empty())data_.points.push_back({0,clip_mod::neutral[lane_],0,1,0,0,1});
    data_.linked=!data_.linked;
    return commit();
}
bool AudioEnvelopeEditor::toggleLoop() {
    cancelDrag();
    if(data_.linked)return false;
    data_.loop=!data_.loop;
    return commit();
}
void AudioEnvelopeEditor::changeRegion(std::size_t index) {
    const auto value=decimal::parseEntry(fields_[index].getText().trim().fromLastOccurrenceOf(" ",false,false).toStdString());
    cancelDrag(); // Read the typed value first. Restoring the points also refreshes the fields.
    if(data_.linked || !value || !(*value>=0 && *value<=1.e9)){sync();return;}
    const std::array targets{&data_.start,&data_.end,&data_.loopStart,&data_.length};
    *targets[index]=std::llround(*value*textproj::kPPQ);
    if(data_.start>=data_.end || data_.length<=0){sync();return;}
    commit();
}
juce::Rectangle<int> AudioEnvelopeEditor::plotArea() const noexcept {
    return getLocalBounds().withTrimmedTop(getWidth()<800?58:32).withTrimmedLeft(52).reduced(6,8);
}
void AudioEnvelopeEditor::resized() {
    auto area=getLocalBounds().reduced(4,2);
    auto row=area.removeFromTop(24);
    chooser_.setBounds(row.removeFromLeft(135).reduced(2,1));
    link_.setBounds(row.removeFromLeft(76).reduced(2,1));
    loop_.setBounds(row.removeFromLeft(53).reduced(2,1));
    clear_.setBounds(row.removeFromLeft(108).reduced(2,1));
    if(getWidth()<800)row=area.removeFromTop(24);
    const auto width=std::min(110,row.getWidth()/4);
    for(auto& field:fields_)field.setBounds(row.removeFromLeft(width));
}
juce::Point<float> AudioEnvelopeEditor::position(const AutomationPoint& point) const noexcept {
    const auto plot=plotArea().toFloat();
    const auto scale=(point.value-clip_mod::low[lane_])/(clip_mod::high[lane_]-clip_mod::low[lane_]);
    return {plot.getX()+plot.getWidth()*static_cast<float>(static_cast<double>(point.time)/static_cast<double>(extent_)),
            plot.getBottom()-plot.getHeight()*static_cast<float>(scale)};
}
void AudioEnvelopeEditor::paint(juce::Graphics& g) {
    g.fillAll(look::panel);
    const auto plot=plotArea();
    if(plot.isEmpty())return;
    g.setColour(look::lane);
    g.fillRect(plot);
    g.setFont(look::font(look::fontSmall));
    for(int i=0;i<=4;++i) {
        const auto y=plot.getBottom()-plot.getHeight()*i/4;
        g.setColour(look::pianoLine);
        g.drawHorizontalLine(y,static_cast<float>(plot.getX()),static_cast<float>(plot.getRight()));
        const auto value=std::lerp(clip_mod::low[lane_],clip_mod::high[lane_],i*.25);
        const auto label=lane_==clip_mod::Gain?juce::String(value*100,0)+"%":
            juce::String(value,0)+(lane_==clip_mod::Transpose?" st":" /16");
        g.setColour(look::text);
        g.drawText(label,0,y-8,plot.getX()-5,16,juce::Justification::centredRight);
    }
    g.reduceClipRegion(plot.expanded(4));
    g.setColour(look::pianoLine);
    auto step=static_cast<std::int64_t>(textproj::kPPQ)/4;
    while(extent_/step>std::max(1,plot.getWidth()/10))step*=2;
    for(std::int64_t t=0;t<extent_;) {
        const auto x=position({t,0,0,0,0,0,0}).x;
        g.drawVerticalLine(juce::roundToInt(x),static_cast<float>(plot.getY()),static_cast<float>(plot.getBottom()));
        if(extent_-t<=step)break;
        t+=step;
    }
    g.setColour(look::accent);
    const auto initial=data_.points.empty()?clip_mod::neutral[lane_]:data_.points.front().value;
    auto prev=position({0,initial,0,0,0,0,0});
    bool hold=false;
    for(std::size_t i=0;i<data_.points.size();++i) {
        const auto at=position(data_.points[i]);
        if(hold){g.drawLine({prev,{at.x,prev.y}});prev.x=at.x;}
        g.drawLine({prev,at},1.5f);
        g.setColour(selected_==i?look::textBright:look::accent);
        g.fillEllipse(at.x-3,at.y-3,6,6);
        g.setColour(look::accent);
        hold=data_.points[i].curve==0;
        prev=at;
    }
    if(prev.x<static_cast<float>(plot.getRight()))g.drawLine(prev.x,prev.y,static_cast<float>(plot.getRight()),prev.y,1.5f);
}
bool AudioEnvelopeEditor::dragCurrent() const noexcept {
    return dragging_ && selected_ && clip_==panel_.clip() && dragGeneration_==panel_.root.committedGeneration();
}
void AudioEnvelopeEditor::cancelDrag() {
    if(!dragging_)return;
    sync();
}
void AudioEnvelopeEditor::mouseDown(const juce::MouseEvent& e) {
    // SC-698: a click beside the plot is a click elsewhere, so it lets go of the chosen breakpoint.
    cancelDrag();
    if(!plotArea().toFloat().contains(e.position) || !clip_){selected_.reset();repaint();return;}
    if(isShowing())grabKeyboardFocus();
    selected_.reset();
    std::uint64_t id=1;
    for(std::size_t i=0;i<data_.points.size();++i) {
        if(position(data_.points[i]).getDistanceFrom(e.position)<6)selected_=i;
        id=std::max(id,data_.points[i].point_id+1);
    }
    if(e.mods.isPopupMenu() || e.mods.isRightButtonDown()) {
        if(selected_) {
            data_.points.erase(data_.points.begin()+static_cast<std::ptrdiff_t>(*selected_));
            selected_.reset();
            commit();
        } else {
            repaint();
        }
        return;
    }
    if(e.mods.isMiddleButtonDown()) {
        repaint();
        return;
    }
    if(selected_ && e.getNumberOfClicks()>1) {
        data_.points.erase(data_.points.begin()+static_cast<std::ptrdiff_t>(*selected_));
        selected_.reset();
        commit();return;
    }
    movingExisting_=selected_.has_value();
    if(!selected_) {
        selected_=data_.points.size();
        data_.points.push_back({0,0,0,1,0,0,id});
    }
    dragging_=true;
    dragGeneration_=panel_.root.committedGeneration();
    lastPointer_=e.position;
    if(movingExisting_)repaint();
    else mouseDrag(e);
}
void AudioEnvelopeEditor::mouseDrag(const juce::MouseEvent& e) {
    if(!dragCurrent() || (movingExisting_ && !movedPastSlop(e)))return;
    const auto plot=plotArea().toFloat();
    if(plot.isEmpty())return;
    lastPointer_=e.position;
    auto& p=data_.points[*selected_];
    p.time=std::llround(static_cast<double>(extent_)*std::clamp((e.position.x-plot.getX())/plot.getWidth(),0.f,1.f));
    const auto level=std::clamp((plot.getBottom()-e.position.y)/plot.getHeight(),0.f,1.f);
    p.value=std::lerp(clip_mod::low[lane_],clip_mod::high[lane_],static_cast<double>(level));
    repaint();
}
void AudioEnvelopeEditor::mouseUp(const juce::MouseEvent& e) {
    if(!dragging_)return;
    // SC-217: a press inside the dot can be off centre. Keep the selection and
    // discard any drag preview if the pointer ends back within the click threshold.
    if(!dragCurrent() || (movingExisting_ && !movedPastSlop(e))) {
        sync();
        return;
    }
    // A resize can move the plot under a stationary pointer. Keep the displayed value.
    if(e.position!=lastPointer_)mouseDrag(e);
    const auto id=data_.points[*selected_].point_id;
    std::stable_sort(data_.points.begin(),data_.points.end(),[](const auto& a,const auto& b){return a.time<b.time;});
    // SC-698: the sort moves the breakpoint, so find it again before commit() reads the clip back.
    for(std::size_t i=0;i<data_.points.size();++i)if(data_.points[i].point_id==id)selected_=i;
    dragging_=false;
    commit();
}
bool AudioEnvelopeEditor::hasSelectedBreakpoint() const noexcept {
    return selected_.has_value() && *selected_ < data_.points.size();
}
bool AudioEnvelopeEditor::deleteSelectedBreakpoint() {
    if(!hasSelectedBreakpoint())return false;
    if(dragging_) {
        const bool pending = !movingExisting_ || !dragCurrent();
        cancelDrag();
        if(pending || !hasSelectedBreakpoint())return true;
    }
    data_.points.erase(data_.points.begin()+static_cast<std::ptrdiff_t>(*selected_));
    selected_.reset();
    return commit();
}
bool AudioEnvelopeEditor::keyPressed(const juce::KeyPress& key) {
    if(key==juce::KeyPress::escapeKey){
        if(dragging_){sync();return true;}
        if(hasSelectedBreakpoint()){selected_.reset();repaint();return true;}
        return false;
    }
    // SC-682: Delete is the editor's while it has the keyboard, as in the Sample Editor. With no
    // breakpoint chosen it does nothing, and never deletes the open clip, whatever key it is on.
    // SC-698: with a breakpoint chosen, Delete removes it, also on a key the user gave to Delete.
    const bool erase=panel_.root.commands().manager.getKeyMappings()->findCommandForKeyPress(key)==AppCommands::DeleteTrack;
    if(hasSelectedBreakpoint() && (erase || key==juce::KeyPress::deleteKey || key==juce::KeyPress::backspaceKey))
        return deleteSelectedBreakpoint();
    return erase;
}

ClipControllerEditor::ClipControllerEditor(ClipViewPanel& panel) : panel_(panel) {
    setTitle("MIDI Clip Envelopes");
    setWantsKeyboardFocus(true);
    setOpaque(true);
    addAndMakeVisible(chooser_);
    addAndMakeVisible(clear_);
    chooser_.setTitle("MIDI Controller Envelope");
    chooser_.setTextWhenNothingSelected("No MIDI controller envelopes");
    chooser_.onChange = [this] {
        const auto id = chooser_.getSelectedId();
        if (id == kChooseController) {
            updateChooserSelection();
            openControllerMenu();
            return;
        }
        const auto index = id - 1;
        if (clip_ && index >= 0 && static_cast<std::size_t>(index) < clip_->controllers.size())
            chooseLane(clip_->controllers[static_cast<std::size_t>(index)].id);
    };
    clear_.onClick = [this] { clearEnvelope(); };
    chooser_.setEnabled(false);
    clear_.setEnabled(false);
}

void ClipControllerEditor::setClip(std::shared_ptr<const engine::ClipNode> clip) {
    if (clip == clip_)
        return;
    const bool changed = !clip || !clip_ || clip->id != clip_->id;
    const auto selected = changed ? 0 : selected_;
    cancelGesture();
    points_.clear();
    clip_ = std::move(clip);
    chooser_.clear(juce::dontSendNotification);
    if (changed) {
        channel_ = 0;
        controller_ = 1;
    }
    selected_ = 0;
    chooser_.setEnabled(clip_ != nullptr);
    if (clip_) {
        const controllers::Lane* first = nullptr;
        for (std::size_t index = 0; index < clip_->controllers.size(); ++index) {
            const auto& entry = clip_->controllers[index];
            if (!canEdit(entry))
                continue;
            chooser_.addItem(laneName(static_cast<int>(*entry.channel), static_cast<int>(*entry.controller)),
                             static_cast<int>(index) + 1);
            if (!first)
                first = &entry;
        }
        if (first) {
            chooser_.addSeparator();
            if (changed) {
                channel_ = static_cast<int>(*first->channel);
                controller_ = static_cast<int>(*first->controller);
            }
        }
        chooser_.addItem("Choose a MIDI Controller...", kChooseController);
        updateChooserSelection();
        rebuildPoints();
    }
    if (selected && std::any_of(points_.begin(), points_.end(),
                                [selected](const auto* p) { return p->id == selected; }))
        selected_ = selected;
    clear_.setEnabled(!points_.empty());
    repaint();
}

bool ClipControllerEditor::chooseLane(std::int64_t laneId) {
    if (!clip_)
        return false;
    const auto found = std::find_if(clip_->controllers.begin(), clip_->controllers.end(),
                                    [laneId](const auto& entry) { return entry.id == laneId && canEdit(entry); });
    if (found == clip_->controllers.end())
        return false;
    return chooseController(static_cast<int>(*found->channel), static_cast<int>(*found->controller));
}

bool ClipControllerEditor::chooseController(int channel, int controller) {
    if (!clip_ || channel < 0 || channel >= 16 || !controllers::validController(controller))
        return false;
    cancelGesture();
    channel_ = channel;
    controller_ = controller;
    selected_ = 0;
    updateChooserSelection();
    rebuildPoints();
    clear_.setEnabled(!points_.empty());
    repaint();
    return true;
}

void ClipControllerEditor::openControllerMenu() {
    if (!clip_)
        return;
    juce::PopupMenu channels;
    for (int channel = 0; channel < 16; ++channel) {
        juce::PopupMenu ranges;
        const auto firstId = 1 + kChoicesPerChannel * channel;
        for (const int control : {controllers::kPitchBend, controllers::kChannelPressure})
            ranges.addItem(firstId + control, controllerName(control), true,
                           channel == channel_ && controller_ == control);
        for (int first = 0; first < 128; first += 16) {
            juce::PopupMenu ccs;
            for (int cc = first; cc < first + 16; ++cc)
                ccs.addItem(firstId + cc, controllerName(cc), true,
                            channel == channel_ && cc == controller_);
            ranges.addSubMenu("CC " + juce::String(first) + "-" + juce::String(first + 15), ccs);
        }
        channels.addSubMenu("Channel " + juce::String(channel + 1), ranges);
    }
    const auto clip = clip_->id;
    const juce::Component::SafePointer<ClipControllerEditor> safe(this);
    channels.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(chooser_), [safe, clip](int choice) {
        if (choice > 0 && safe != nullptr && safe->clip_ && safe->clip_->id == clip) {
            const auto controller = (choice - 1) % kChoicesPerChannel;
            safe->chooseController((choice - 1) / kChoicesPerChannel, controller);
        }
    });
}

void ClipControllerEditor::updateChooserSelection() {
    if (const auto* selected = lane())
        chooser_.setSelectedId(static_cast<int>(selected - clip_->controllers.data()) + 1, juce::dontSendNotification);
    else if (clip_)
        chooser_.setText(laneName(channel_, controller_), juce::dontSendNotification);
}

const controllers::Lane* ClipControllerEditor::lane() const noexcept {
    if (!clip_)
        return nullptr;
    const auto found = std::find_if(clip_->controllers.begin(), clip_->controllers.end(),
        [this](const auto& entry) {
            return entry.channel == channel_ && entry.controller == controller_ && canEdit(entry);
        });
    return found == clip_->controllers.end() ? nullptr : &*found;
}

void ClipControllerEditor::rebuildPoints() {
    points_.clear();
    if (const auto* selectedLane = lane()) {
        points_.reserve(selectedLane->points.size());
        for (const auto& point : selectedLane->points)
            points_.push_back(&point);
        std::stable_sort(points_.begin(), points_.end(),
                         [](const auto* a, const auto* b) { return a->timeTicks < b->timeTicks; });
    }
    if (selected_ != 0u && std::none_of(points_.begin(), points_.end(),
                                        [this](const controllers::Point* p) { return p->id == selected_; }))
        selected_ = 0;
}

std::pair<std::int64_t, std::int64_t> ClipControllerEditor::window() const noexcept {
    constexpr auto limit = std::int64_t{1} << 50;
    const auto* clip = panel_.details();
    if (clip == nullptr)
        return {0, textproj::kPPQ};
    const auto loopStart = std::clamp(clip->loopStartTicks, -limit, limit - 1);
    const auto first = std::clamp(clip->loopEnabled ? std::min(clip->startMarkerTicks, clip->loopStartTicks)
                                                    : clip->startMarkerTicks,
                                  -limit, limit - 1);
    const auto last = clip->loopEnabled && clip->loopLengthTicks && *clip->loopLengthTicks > 0
                          ? loopStart + std::min(*clip->loopLengthTicks, limit - loopStart)
                          : clip->endMarkerTicks.value_or(first + std::clamp<std::int64_t>(
                                clip->lengthTicks.value_or(textproj::kPPQ), 1, limit - first));
    return {first, std::clamp(last, first + 1, limit)};
}

juce::Rectangle<int> ClipControllerEditor::plotArea() const noexcept {
    const int labels = controller_ == controllers::kPitchBend ? 44 : 32;
    return getLocalBounds().withTrimmedTop(34).withTrimmedLeft(labels).withTrimmedRight(9).withTrimmedBottom(12);
}

juce::Point<float> ClipControllerEditor::pointPosition(const controllers::Point& point) const noexcept {
    const auto plot = plotArea();
    const auto [first, last] = window();
    const auto amount = (static_cast<double>(point.timeTicks) - static_cast<double>(first)) /
                        static_cast<double>(last - first);
    return {static_cast<float>(plot.getX()) + static_cast<float>(amount * std::max(1, plot.getWidth() - 1)),
            static_cast<float>(plot.getY()) + static_cast<float>((1.0 - point.value) * std::max(1, plot.getHeight() - 1))};
}

const controllers::Point* ClipControllerEditor::pointAt(juce::Point<float> at) const {
    const auto [first, last] = window();
    const controllers::Point* nearest = nullptr;
    float radius = 7.f;
    for (const auto* point : points_) {
        if (point->timeTicks < first || point->timeTicks > last)
            continue;
        const auto distance = pointPosition(*point).getDistanceFrom(at);
        if (distance <= radius) {
            radius = distance;
            nearest = point;
        }
    }
    return nearest;
}

controllers::Point ClipControllerEditor::at(controllers::Point point, const juce::MouseEvent& event) const {
    const auto plot = plotArea();
    const auto [first, last] = window();
    const auto x = std::clamp(static_cast<double>(event.position.x - static_cast<float>(plot.getX())) /
                                 std::max(1, plot.getWidth() - 1), 0., 1.);
    const auto y = std::clamp(static_cast<double>(event.position.y - static_cast<float>(plot.getY())) /
                                 std::max(1, plot.getHeight() - 1), 0., 1.);
    std::int64_t tick = first + static_cast<std::int64_t>(std::llround(x * static_cast<double>(last - first)));
    if (panel_.notes.time.grid.snap && !event.mods.isAltDown()) {
        const auto step = std::max<std::int64_t>(1, panel_.notes.gridTicks());
        tick = first + static_cast<std::int64_t>(std::llround(static_cast<double>(tick - first) / static_cast<double>(step))) * step;
    }
    point.timeTicks = std::clamp(tick, first, last);
    if (controller_ == controllers::kPitchBend) {
        const auto center = static_cast<float>(plot.getY()) + 0.5f * static_cast<float>(plot.getHeight() - 1);
        point.value = std::abs(event.position.y - center) <= 1.f ? .5 : 1. - y;
    } else {
        point.value = static_cast<double>(std::lround((1. - y) * 127.)) / 127.;
    }
    return point;
}

void ClipControllerEditor::resized() {
    auto controls = getLocalBounds().reduced(8, 6).removeFromTop(21);
    clear_.setBounds(controls.removeFromRight(std::min(112, controls.getWidth() / 2)));
    controls.removeFromRight(6);
    chooser_.setBounds(controls.removeFromLeft(std::min(250, controls.getWidth())));
}

void ClipControllerEditor::paint(juce::Graphics& g) {
    g.fillAll(look::panel);
    const auto plot = plotArea();
    if (plot.isEmpty())
        return;
    g.setColour(look::lane);
    g.fillRect(plot);
    g.setFont(look::font(look::fontSmall));
    const bool pitch = controller_ == controllers::kPitchBend;
    const auto displayValue = [pitch](double value) {
        return pitch ? static_cast<int>(std::lround(controllers::pitchBendWordExact(value))) - 8192
                     : static_cast<int>(std::lround(value * 127.));
    };
    const std::array<double, 5> scale = pitch ? std::array{1., .75, .5, .25, 0.}
        : std::array{1., 96. / 127., 64. / 127., 32. / 127., 0.};
    for (const auto value : scale) {
        const auto y = static_cast<int>(std::lround(pointPosition({0, 0, value}).y));
        g.setColour(look::pianoLine);
        g.fillRect(plot.getX(), y, plot.getWidth(), 1);
        g.setColour(look::text);
        g.drawText(juce::String(displayValue(value)), 0, y - 7, plot.getX() - 5, 14, juce::Justification::centredRight);
    }
    if (!clip_) {
        g.setColour(look::text);
        g.drawText("Select a MIDI clip to edit its envelopes.", plot, juce::Justification::centred);
        return;
    }
    if (points_.empty() && !gesture_) {
        g.setColour(look::text);
        g.drawText("Click to draw the first breakpoint.", plot, juce::Justification::centred);
        return;
    }

    juce::Graphics::ScopedSaveState clipped(g);
    g.reduceClipRegion(plot);
    if (!points_.empty()) {
        g.setColour(look::accent);
        const auto [first, last] = window();
        const auto pointWithValue = [&](std::int64_t tick, double value) {
            controllers::Point point{};
            point.timeTicks = tick;
            point.value = value;
            return pointPosition(point);
        };
        if (points_.front()->timeTicks > first) {
            const auto stop = std::min(last, points_.front()->timeTicks);
            g.drawLine(juce::Line<float>(pointWithValue(first, points_.front()->value),
                                         pointWithValue(stop, points_.front()->value)),
                       1.5f);
        }
        const controllers::Point* previous = nullptr;
        for (const auto* point : points_) {
            if (previous && point->timeTicks >= first && previous->timeTicks < last) {
                if (previous->timeTicks == point->timeTicks) {
                    if (point->timeTicks < last)
                        g.drawLine(juce::Line<float>(pointPosition(*previous), pointPosition(*point)), 1.5f);
                } else {
                    const auto from = std::max(previous->timeTicks, first);
                    const auto to = std::min(point->timeTicks, last);
                    const auto width = static_cast<double>(point->timeTicks) - static_cast<double>(previous->timeTicks);
                    const auto shape = [&](std::int64_t tick) {
                        const auto x = (static_cast<double>(tick) - static_cast<double>(previous->timeTicks)) / width;
                        return pointWithValue(tick, engine::curveValue(previous->value, point->value, x,
                                                                        previous->curve, previous->tension));
                    };
                    auto lastPoint = shape(from);
                    if (previous->curve == static_cast<std::uint8_t>(Curve::Hold)) {
                        const auto edge = pointWithValue(to, previous->value);
                        g.drawLine(juce::Line<float>(lastPoint, edge), 1.5f);
                        if (to == point->timeTicks)
                            g.drawLine(juce::Line<float>(edge, pointPosition(*point)), 1.5f);
                    } else {
                        const auto segmentPixels = shape(to).x - lastPoint.x;
                        const auto samples = std::clamp(static_cast<int>(segmentPixels / 5.f) + 1, 1, 24);
                        for (int i = 1; i <= samples; ++i) {
                            const auto current = shape(from + (to - from) * i / samples);
                            g.drawLine(juce::Line<float>(lastPoint, current), 1.5f);
                            lastPoint = current;
                        }
                    }
                }
            }
            previous = point;
        }
        if (previous && previous->timeTicks < last) {
            const auto begin = pointWithValue(std::max(first, previous->timeTicks), previous->value);
            g.drawLine(juce::Line<float>(begin, pointWithValue(last, previous->value)), 1.5f);
        }
        for (const auto* point : points_) {
            if (point->timeTicks < first || point->timeTicks > last || (gesture_ && gesture_->id == point->id))
                continue;
            const auto p = pointPosition(*point);
            g.setColour(point->id == selected_ ? look::textBright : look::accent);
            g.fillEllipse(p.x - 3.f, p.y - 3.f, 6.f, 6.f);
        }
    }
    if (gesture_) {
        const auto p = pointPosition(*gesture_);
        g.setColour(look::textBright);
        g.fillEllipse(p.x - 4.f, p.y - 4.f, 8.f, 8.f);
    }
    if (const auto value = gesture_ ? &*gesture_ : (selected_ == 0 ? nullptr : [&]() -> const controllers::Point* {
            const auto it = std::find_if(points_.begin(), points_.end(),
                                         [this](const auto* p) { return p->id == selected_; });
            return it == points_.end() ? nullptr : *it;
        }())) {
        g.setColour(look::textBright);
        g.drawText(juce::String(displayValue(value->value)),
                   plot.reduced(6).removeFromTop(16), juce::Justification::topRight);
    }
}

void ClipControllerEditor::mouseDown(const juce::MouseEvent& e) {
    if (!clip_ || !plotArea().contains(e.getPosition())) {
        if (selected_ != 0) {
            selected_ = 0;
            repaint();
        }
        return;
    }
    focusIfShowing(*this);
    cancelGesture();
    pressed_ = e.position;
    pressMoved_ = false;
    const auto* point = pointAt(pressed_);
    selected_ = point ? point->id : 0;
    if (e.mods.isPopupMenu() || e.mods.isRightButtonDown()) {
        if (!selected_) {
            repaint();
            return;
        }
        const auto id = selected_;
        const auto clip = clip_->id;
        const auto clickedLane = lane()->id;
        juce::PopupMenu menu;
        menu.addItem(1, "Delete Breakpoint");
        const juce::Component::SafePointer<ClipControllerEditor> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [safe, id, clip, clickedLane](int choice) {
            if (choice == 1 && safe != nullptr && safe->clip_ && safe->clip_->id == clip &&
                safe->lane() && safe->lane()->id == clickedLane) {
                const std::array ids{id};
                safe->deletePoints(ids);
            }
        });
        repaint();
        return;
    }
    if (e.mods.isMiddleButtonDown()) {
        repaint();
        return;
    }
    gestureHead_ = OpJournal(panel_.root.editStore()).headSeq();
    gesture_ = point ? *point : at({}, e);
    repaint();
}
void ClipControllerEditor::mouseDrag(const juce::MouseEvent& e) {
    // A point follows the pointer once it has really moved: a click on one with a slip of a pixel moves nothing.
    pressMoved_ = pressMoved_ || movedPastSlop(e);
    if (gesture_ && pressMoved_) {
        gesture_ = at(*gesture_, e);
        repaint();
    }
}
void ClipControllerEditor::mouseUp(const juce::MouseEvent& e) {
    if (!gesture_ || !clip_)
        return;
    const bool moved = pressMoved_ || movedPastSlop(e);
    if (gesture_->id && (!moved || e.position == pressed_)) {
        cancelGesture();
        return;
    }
    auto point = moved ? at(*gesture_, e) : *gesture_;
    const auto head = gestureHead_;
    cancelGesture();
    if (point.id == 0) {
        const auto atTick = std::find_if(points_.rbegin(), points_.rend(),
                                        [&point](const auto* p) { return p->timeTicks == point.timeTicks; });
        if (atTick != points_.rend()) {
            const auto value = point.value;
            point = **atTick;
            if (point.value == value)
                return;
            point.value = value;
        }
    }
    const auto* selectedLane = lane();
    panel_.root.writeControllerPoint({selectedLane ? selectedLane->id : 0, clip_->id, channel_, controller_},
                                    point, head);
}
void ClipControllerEditor::cancelGesture() {
    pressMoved_ = false;
    if (gesture_) {
        gesture_.reset();
        repaint();
    }
}
bool ClipControllerEditor::deletePoints(std::span<const std::uint64_t> ids) {
    const auto* selectedLane = lane();
    if (!selectedLane || ids.empty())
        return false;
    cancelGesture();
    selected_ = 0;
    return panel_.root.deleteControllerPoints(*selectedLane, ids);
}
bool ClipControllerEditor::clearEnvelope() {
    std::vector<std::uint64_t> ids;
    ids.reserve(points_.size());
    for (const auto* point : points_)
        ids.push_back(point->id);
    return deletePoints(ids);
}
bool ClipControllerEditor::hasSelectedBreakpoint() const noexcept {
    return selected_ != 0 && std::any_of(points_.begin(), points_.end(),
                                         [this](const controllers::Point* p) { return p->id == selected_; });
}
bool ClipControllerEditor::deleteSelectedBreakpoint() {
    if (!hasSelectedBreakpoint())
        return false;
    const std::array ids{selected_};
    return deletePoints(ids);
}
bool ClipControllerEditor::keyPressed(const juce::KeyPress& key) {
    if (key.getKeyCode() == juce::KeyPress::escapeKey) {
        if (gesture_) {
            cancelGesture();
            return true;
        }
        if (hasSelectedBreakpoint()) {
            selected_ = 0;
            repaint();
            return true;
        }
        return false;
    }
    const bool erase =
        panel_.root.commands().manager.getKeyMappings()->findCommandForKeyPress(key) == AppCommands::DeleteTrack;
    if (erase || key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) {
        if (hasSelectedBreakpoint())
            deleteSelectedBreakpoint();
        return true;
    }
    return false;
}

} // namespace adi::ui

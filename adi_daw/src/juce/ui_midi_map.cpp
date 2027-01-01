// SPDX-License-Identifier: AGPL-3.0-or-later
// SC-59. The mapping surface and its Browser live with one document. The
// processor hands off plain MIDI values, never callbacks into this component.
#include "ui_shell.hpp"
#include "ui_look.hpp"
#include "adi/row_ids.hpp"
#include "adi/ui/controller_move.hpp"
#include "adi/ui/send_edits.hpp"
#include "adi/ui/tempo_edits.hpp"
#include <array>
#include "ui_decimal.hpp"

namespace adi::ui {
namespace {
using Rect = juce::Rectangle<int>;
using Message = engine::ParamEventKind;
using Mode = ControllerMode;
using Takeover = ControllerTakeover;

ControllerPolicy policyFor(const settings::AppSettings &settings) {
    ControllerPolicy policy;
    policy.remoteEnabled = true; // Only a live Remote opening reaches this consumer.
    const auto port = settings.get("midi.focusDialPort").get<std::string>();
    if (!port.empty())
        policy.focusDial = ControllerCc{port, settings.get("midi.focusDialChannel").get<int>(),
                                      settings.get("midi.focusDialCc").get<int>()};
    const auto mode = settings.get("midi.takeoverMode");
    policy.takeover = mode == "none" ? Takeover::Jump : mode == "valueScaling" ? Takeover::Scale : Takeover::Pickup;
    return policy;
}

bool assigned(const Payload &b, const AutomationTarget &target) {
    return b.at("target_kind") == target.ownerKind && b.at("target_id") == target.ownerId &&
           b.at("target_param") == target.paramRef;
}
juce::String address(const Payload &b) {
    return juce::String(b.at("channel").get<int>()) + (b.at("msg_type") == "note" ? "/Note " : "/CC ") +
           juce::String(b.at("msg_num").get<int>());
}

struct ControlBarBinding {
    const char *param;
    const char *name;
    bool momentary;
    bool continuous;
    bool writesStore;
};

constexpr std::array<ControlBarBinding, 13> kControlBarBindings{{
    {"transport.tap", "Tap Tempo", true, false, true},
    {"transport.tempo", "Tempo", false, true, true},
    {"transport.metronome", "Metronome", false, false, true},
    {"transport.follow", "Follow", false, false, false},
    {"transport.play", "Play", true, false, false},
    {"transport.stop", "Stop", true, false, false},
    {"transport.record", "Arrangement Record", true, false, true},
    {"transport.overdub", "MIDI Arrangement Overdub", false, false, false},
    {"transport.automationArm", "Automation Arm", false, false, false},
    {"transport.reEnable", "Re-Enable Automation", true, false, false},
    {"transport.punchIn", "Punch-In", false, false, true},
    {"transport.loop", "Arrangement Loop", false, false, true},
    {"transport.punchOut", "Punch-Out", false, false, true},
}};

const ControlBarBinding *findControlBarBinding(std::string_view param) noexcept {
    for (const auto &entry : kControlBarBindings)
        if (entry.param == param)
            return &entry;
    return nullptr;
}

AutomationTarget controlBarTarget(const ControlBarBinding &entry) {
    AutomationTarget target;
    target.ownerKind = "project";
    target.ownerId = 1;
    target.paramRef = entry.param;
    target.paramName = entry.name;
    target.device = "Control Bar";
    target.footIsSilence = false;
    if (entry.continuous) {
        target.valueDomain = "real";
        target.unit = "BPM";
        target.minimum = kMinTempo;
        target.maximum = kMaxTempo;
        target.stepped = false;
        target.stepCount = 0;
        target.defaultValue = 120.;
    } else {
        target.valueDomain = "bool";
        target.unit = {};
        target.minimum = 0.;
        target.maximum = 1.;
        target.stepped = true;
        target.stepCount = 2;
        target.defaultValue = 0.;
    }
    return target;
}
} // namespace

class MidiMapPanel final : public juce::Component, private juce::ListBoxModel {
    struct Area {
        Rect box;
        AutomationTarget target;
        bool operator==(const Area &) const = default;
    };
    struct Arm {
        AutomationTarget target;
        std::uint64_t generation;
        double since;
    };
    struct Edit {
        std::vector<OpRequest> requests;
        CommitOptions options;
    };
    // One per moving binding, settled when it rests. A mixer target's turn is
    // its own live drag, named by the binding.
    struct Turn {
        AutomationTarget target;
        double value, moved;
    };
    // The control that was just learned: its next messages refine the mode.
    struct Learning {
        std::int64_t binding;
        ControllerCc source;
        AutomationTarget target;
        std::vector<int> values;
        std::int64_t bindTxn = 0;
    };
    static constexpr std::size_t learnMessages = 8;
    AdiRootComponent &root;
    std::vector<Area> areas;
    std::vector<ControllerBinding> bindings;
    std::vector<std::int64_t> demanded;
    std::optional<Arm> armed;
    std::map<std::int64_t, Turn> turns;
    std::optional<Learning> learning;
    std::map<std::int64_t, ControllerMove> moves;
    std::map<std::int64_t, bool> triggerHigh;
    std::optional<std::int64_t> head;
    std::optional<std::uint64_t> loaded;
    juce::ListBox rows;
    juce::TextEditor field;
    Rect browser;
    static constexpr int header = 42;
    static constexpr int widthOfNumber = 42;

    void refresh() {
        const auto generation = root.view_.committedGeneration();
        if (loaded == generation)
            return;
        auto next = readControllerBindings(root.editStore());
        std::erase_if(next, [](const ControllerBinding &row) {
            const auto &b = row.binding;
            return b.at("protocol") != "midi" || (b.at("msg_type") != "cc" && b.at("msg_type") != "note") ||
                   !b.at("channel").is_number_integer() || !b.at("msg_num").is_number_integer();
        });
        const auto currentHead = OpJournal(root.editStore()).headSeq();
        if (currentHead != head) {
            armed.reset();
            learning.reset();
            field.setVisible(false);
        }
        head = currentHead;
        loaded = generation;
        // Do not carry a latched physical position to a different assignment or
        // after Undo. An ordinary gesture keeps its own pickup state.
        for (const auto &old : bindings) {
            const auto found = std::ranges::lower_bound(next, old.id, {}, &ControllerBinding::id);
            if (found == next.end() || found->id != old.id || found->binding != old.binding) {
                moves.erase(old.id);
                triggerHigh.erase(old.id);
            }
        }
        bindings = std::move(next);
        // A device mapping can be played with its panel closed. Pickup and
        // relative encoders need the live parameter, not the factory default.
        if (root.devices.parameterDemand) {
            std::vector<std::int64_t> ids;
            for (const auto &item : bindings) {
                const auto &b = item.binding;
                if (b.at("target_kind") == "device" && b.at("target_id").is_number_integer() &&
                    b.value("enabled", false))
                    ids.push_back(b.at("target_id").get<std::int64_t>());
            }
            std::ranges::sort(ids);
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
            if (demanded != ids) {
                demanded = std::move(ids);
                root.devices.parameterDemand(this, demanded);
            }
        }
        if (isVisible()) {
            rows.updateContent();
            repaint();
        }
    }

    bool commit(OpRequest request, std::optional<std::int64_t> expected) {
        Edit edit;
        edit.options.expectHead.emplace(expected);
        edit.requests.push_back(std::move(request));
        const bool ok = root.edited(root.submitter_.commitPrepared(std::move(edit), [](Store &store, Edit &change, Actor) {
            return OpJournal(store).commit(change.requests, change.options);
        }));
        loaded.reset();
        refresh();
        return ok;
    }

    void bind(const ControllerCc &source, int raw, const ControllerPolicy &policy, double timeMs) {
        if (!armed || (policy.focusDial && source == *policy.focusDial) ||
            std::remainder(timeMs - armed->since, 4294967296.) < 0)
            return;
        const auto saved = std::exchange(armed, std::nullopt);
        const auto &target = saved->target;
        if (root.projectViewGeneration() != saved->generation) {
            root.say("The project changed. Select the control again.");
            return;
        }
        auto existing = std::ranges::find_if(bindings, [&](const auto &item) {
            return assigned(item.binding, target);
        });
        const auto id = existing != bindings.end() ? existing->id : RowIds(root.editStore().db()).next("controller_maps");
        std::string error;
        auto op = learnControllerTarget(id, target.ownerKind, target.ownerId, target.paramRef, source,
                                        std::array{raw}, policy, error);
        if (!op) {
            root.say(error);
            return;
        }
        if (!source.note && target.stepCount == 2) {
            auto &data = op->payload["binding"];
            data["mode"] = static_cast<int>(Mode::Absolute);
            data["range_min"] = 64. / 127.;
        }
        if (commit(std::move(*op), head)) {
            moves.erase(id);
            triggerHigh.erase(id);
            const auto bound = std::ranges::find(bindings, id, &ControllerBinding::id);
            if (bound != bindings.end())
                rows.selectRow(static_cast<int>(bound - bindings.begin()));
            if (!source.note && target.stepCount != 2) {
                const auto step = root.submitter_.nextUndo();
                learning = Learning{id, source, target, {raw}, step ? step->txnId : 0};
            }
        }
        repaint();
    }

    // The same Learn step: the mode is judged again from every message heard so far.
    void relearn(int raw, const ControllerPolicy &policy) {
        learning->values.push_back(raw);
        const auto bindTxn = learning->bindTxn;
        const auto stored = std::ranges::find(bindings, learning->binding, &ControllerBinding::id);
        std::string error;
        auto op = stored == bindings.end()
                      ? std::nullopt
                      : learnControllerTarget(learning->binding, learning->target.ownerKind, learning->target.ownerId,
                                              learning->target.paramRef, learning->source, learning->values, policy, error);
        if (!op || learning->values.size() >= learnMessages)
            learning.reset();
        if (!op || op->payload["binding"]["mode"] == stored->binding.at("mode"))
            return;
        const auto id = stored->id;
        auto keep = learning;
        // Replace the initial provisional Absolute Learn step so one Undo removes the Learn.
        // If recording holds Undo history, commit the refined mode directly rather than dropping it.
        const auto step = root.submitter_.nextUndo();
        bool replacedProvisional = false;
        // Keep Redo for a failed replacement. Check the transaction again after plug-in editors settle,
        // without routing a user Undo through a live MIDI tool preview.
        if (step && bindTxn && step->txnId == bindTxn && root.isEnabled() && !root.editHeld() &&
            !root.recordingHoldsHistory() && root.submitter_.undo(bindTxn).ok) {
            loaded.reset();
            refresh();
            const auto provisional = root.submitter_.nextRedo();
            if (!provisional || provisional->txnId != bindTxn)
                return;
            replacedProvisional = true;
        }
        if (commit(std::move(*op), head)) {
            moves.erase(id);
            triggerHigh.erase(id);
            if (keep) {
                if (replacedProvisional) {
                    const auto replaced = root.submitter_.nextUndo();
                    keep->bindTxn = replaced ? replaced->txnId : 0;
                } else {
                    keep->bindTxn = 0;
                }
                learning = std::move(keep);
            }
        } else if (replacedProvisional) {
            if (const auto redo = root.submitter_.nextRedo(); redo && redo->txnId == bindTxn)
                // Keep the original assignment if the replacement could not be saved.
                (void)root.submitter_.redo();
        }
        repaint();
    }

    std::optional<AutomationTarget> resolve(const Payload &b) const {
        const auto snapshot = root.current();
        if (!snapshot || !b.at("target_id").is_number_integer())
            return {};
        const auto id = b.at("target_id").get<std::int64_t>();
        if (b.at("target_kind") == "project" && id == 1)
            if (const auto *entry = findControlBarBinding(b.at("target_param").get_ref<const std::string &>()))
                return controlBarTarget(*entry);
        if (b.at("target_kind") == "track" && snapshot->findTrack(id)) {
            if (b.at("target_param") == "volume") return volumeTarget(id);
            if (b.at("target_param") == "pan") return panTarget(id);
            if (b.at("target_param") == "mute") return activatorTarget(id);
        }
        if (b.at("target_kind") == "routing" && b.at("target_param") == "gain_db")
            for (const auto &send : snapshot->sends)
                if (send && send->id == id)
                    return sendTarget(id, snapshot->tracks, send->destinationId);
        if (b.at("target_kind") == "device" && root.devices.publication)
            if (const auto devices = root.devices.publication())
                if (const auto *device = publishedDevice(*devices, id)) {
                    if (b.at("target_param").get_ref<const std::string &>() == kDeviceActivatorParamRef)
                        return deviceActivatorTarget(*device);
                    for (const auto &declaration : device->declarations())
                        if (auto choice = deviceTarget(*device, declaration); choice && assigned(b, *choice))
                            return choice;
                    if (device->declarations().empty())
                        for (const auto &choice : root.deviceAutomationChoices(device->track, id))
                            if (assigned(b, choice))
                                return choice;
                }
        return {};
    }

    void moveControlBar(const ControllerBinding &binding, const AutomationTarget &target, int raw) {
        const auto *entry = findControlBarBinding(target.paramRef);
        if (!entry)
            return;
        if (entry->writesStore && root.editStore().readOnly())
            return;
        const auto &b = binding.binding;
        const auto mode = static_cast<Mode>(b.at("mode").get<int>());
        const auto takeover = static_cast<Takeover>(b.at("takeover").get<int>());
        const double rmin = b.at("range_min").get<double>();
        const double rmax = b.at("range_max").get<double>();
        const std::string_view param = target.paramRef;
        if (entry->momentary) {
            if (mode != Mode::Toggle) {
                const auto value = moves[binding.id].update(raw, mode, takeover, rmin, rmax, 0., 2, true, false);
                if (!value)
                    return;
                bool &high = triggerHigh[binding.id];
                const bool active = *value >= .5;
                const bool rising = active && !high;
                high = active;
                if (!rising)
                    return;
            }
            if (param == "transport.play")
                root.command(AppCommands::PlayStop);
            else if (param == "transport.stop")
                root.command(AppCommands::Stop);
            else if (param == "transport.record")
                root.command(AppCommands::ArrangementRecord);
            else if (param == "transport.tap")
                root.tapTempo(root.input.ms());
            else if (param == "transport.reEnable" && root.transport.reEnable.isEnabled() &&
                     root.transport.reEnable.onClick)
                root.transport.reEnable.onClick();
            return;
        }
        if (entry->continuous) {
            const auto range = automationRange(target);
            const auto live = root.current();
            const double currentBpm =
                live && live->tempo ? live->tempo->bpmAt(root.timelineTick()) : root.bpm();
            const double before = std::clamp(currentBpm, kMinTempo, kMaxTempo);
            const auto value = moves[binding.id].update(
                raw, mode, takeover, rmin, rmax, automationLevel(range, before), 0, false,
                juce::ModifierKeys::getCurrentModifiers().isShiftDown());
            if (!value)
                return;
            const double next = std::clamp(std::round(automationLevelValue(range, *value) * 100.) / 100.,
                                           kMinTempo, kMaxTempo);
            if (std::abs(next - std::round(before * 100.) / 100.) < 1e-6)
                return;
            root.setTempoAtPlay(juce::String(next, 2).toStdString(), "Change Tempo");
            return;
        }
        const auto snapshot = root.current();
        bool current = false;
        if (param == "transport.metronome")
            current = snapshot && snapshot->transport.metronome;
        else if (param == "transport.follow")
            current = root.state().follow;
        else if (param == "transport.overdub")
            current = root.midiOverdub();
        else if (param == "transport.automationArm")
            current = root.automationArmed && root.automationArmed();
        else if (param == "transport.punchIn")
            current = snapshot && snapshot->transport.punchIn;
        else if (param == "transport.loop")
            current = snapshot && snapshot->transport.loopEnabled;
        else if (param == "transport.punchOut")
            current = snapshot && snapshot->transport.punchOut;
        const auto value =
            moves[binding.id].update(raw, mode, takeover, rmin, rmax, current ? 1. : 0., 2, true, false);
        if (!value)
            return;
        const bool want = *value >= .5;
        if (want == current)
            return;
        if (param == "transport.metronome")
            root.command(AppCommands::Metronome);
        else if (param == "transport.follow")
            root.command(AppCommands::Follow);
        else if (param == "transport.overdub" && root.transport.overdub.onClick)
            root.transport.overdub.onClick();
        else if (param == "transport.automationArm" && root.transport.automationArm.isEnabled() &&
                 root.transport.automationArm.onClick)
            root.transport.automationArm.onClick();
        else if (param == "transport.punchIn")
            root.togglePunch(true);
        else if (param == "transport.loop")
            root.clickLoopSwitch();
        else if (param == "transport.punchOut")
            root.togglePunch(false);
    }

    void move(const ControllerBinding &binding, int raw) {
        const auto &b = binding.binding;
        const auto resolved = resolve(b);
        if (!resolved)
            return;
        if (resolved->ownerKind == "project") {
            moveControlBar(binding, *resolved, raw);
            return;
        }
        if (root.editStore().readOnly())
            return;
        const auto &target = *resolved;
        auto found = turns.find(binding.id);
        if (found != turns.end() && found->second.target != target) {
            settle(binding.id);
            found = turns.end();
        }
        Turn *turn = found != turns.end() ? &found->second : nullptr;
        const auto range = automationRange(target);
        const double before = turn ? turn->value : root.automationPlaying(target);
        const auto value = moves[binding.id].update(raw, static_cast<Mode>(b.at("mode").get<int>()),
            static_cast<Takeover>(b.at("takeover").get<int>()), b.at("range_min").get<double>(),
            b.at("range_max").get<double>(), automationLevel(range, before), target.stepCount, target.stepCount == 2,
            juce::ModifierKeys::getCurrentModifiers().isShiftDown());
        if (!value)
            return;
        const double next = automationLevelValue(range, *value);
        const auto id = target.ownerId;
        const auto now = juce::Time::getMillisecondCounterHiRes();
        if (writtenAutomationValue(target, next) == writtenAutomationValue(target, before))
            return;
        // A refused turn owns nothing. In particular it cannot silence the lane
        // belonging to a control that another surface is still holding.
        const auto overrideAcceptedLane = [&] {
            if (const auto snapshot = root.current(); snapshot && root.overrideLane)
                if (const auto *lane = envelopeOf(*snapshot, target).lane; lane && !lane->overridden)
                    root.overrideLane(lane->id);
        };
        if (target.ownerKind == "device") {
            if (target.paramRef == kDeviceActivatorParamRef) {
                const bool want = next >= .5;
                const auto published = root.devices.publication ? root.devices.publication() : nullptr;
                const auto *d = published ? publishedDevice(*published, id) : nullptr;
                // Returning to the saved value only needs an override. Otherwise the edit must succeed first.
                if ((d && d->enabled == want && root.overrideLane) ||
                    root.submitEdit("device.setEnabled", {{"id", id}, {"enabled", want}}, "Change Device Activator"))
                    overrideAcceptedLane();
                return;
            }
            if (!root.devices.gesture || target.nativeParamId.empty())
                return;
            if (!turn) {
                if (!root.devices.gesture(id, target.nativeParamId, Message::Begin, before))
                    return;
                turn = &turns.insert_or_assign(binding.id, Turn{target, before, now}).first->second;
            }
            if (!root.devices.gesture(id, target.nativeParamId, Message::Value, next)) {
                settle(binding.id);
                return;
            }
        } else if (target.paramRef == "mute") {
            const auto snapshot = root.current();
            const bool wantMuted = next >= .5;
            const auto *t = snapshot ? snapshot->findTrack(id) : nullptr;
            if ((t && t->muted == wantMuted && root.overrideLane) ||
                root.submitEdit("track.setMute", {{"id", id}, {"muted", wantMuted}},
                                wantMuted ? "Deactivate Track" : "Activate Track"))
                overrideAcceptedLane();
            return;
        } else {
            const bool pan = target.paramRef == "pan", send = target.ownerKind == "routing";
            const char *label = pan ? "Change Track Panning" : send ? "Change Send Level" : "Change Track Volume";
            if (!root.beginBoundDrag || !root.boundDrag || !root.endBoundDrag) {
                // A standalone window has no live document coordinator.
                if (root.submitEdit(pan ? "mixer.setPan" : send ? "routing.setGain" : "mixer.setVolume",
                                    {{"id", id}, {pan ? "pan" : "db", writtenAutomationValue(target, next)}}, label))
                    overrideAcceptedLane();
                return;
            }
            if (turn && !root.boundDrag(binding.id, next)) {
                // A save or another edit has ended the turn's drag: this message starts a new one.
                if (root.cancelBoundDrag)
                    root.cancelBoundDrag(binding.id);
                turns.erase(binding.id);
                turn = nullptr;
            }
            if (!turn) {
                for (const auto *panel : {&root.mixer, &root.mixerView})
                    for (const auto &strip : panel->strips())
                        if (strip->dragging())
                            return;
                using Kind = gesture::ScalarKind;
                const auto kind = pan ? Kind::TrackPan : send ? Kind::RoutingGain : Kind::TrackVolume;
                gesture::ScalarControlDomain domain{target.minimum, target.maximum, std::nullopt};
                if (target.footIsSilence)
                    domain.silence = kAutomationSilenceDb;
                if (!root.beginBoundDrag(binding.id, {kind, id, {}, domain}, label))
                    return;
                turn = &turns.insert_or_assign(binding.id, Turn{target, before, now}).first->second;
                if (!root.boundDrag(binding.id, next)) {
                    if (root.cancelBoundDrag)
                        root.cancelBoundDrag(binding.id);
                    turns.erase(binding.id);
                    return;
                }
            }
        }
        turn->moved = now;
        turn->value = next;
        // A bound mixer drag suspends its own lane in preview and records or overrides it on release.
        if (target.ownerKind == "device")
            overrideAcceptedLane();
    }

    // True when it ended a mixer's drag that was still open.
    bool settle(std::int64_t binding) {
        const auto found = turns.find(binding);
        if (found == turns.end())
            return false;
        const auto last = std::move(found->second);
        turns.erase(found);
        const auto &target = last.target;
        if (target.ownerKind == "device") {
            // A device deleted in mid-turn took its edit with it: there is nothing to end, and nothing to say.
            const auto devices = root.devices.publication ? root.devices.publication() : nullptr;
            if (root.devices.gesture && (!devices || publishedDevice(*devices, target.ownerId)))
                root.devices.gesture(target.ownerId, target.nativeParamId, Message::End, last.value);
        } else if (root.endBoundDrag) {
            return root.endBoundDrag(binding);
        }
        return false;
    }
    bool settleWhere(const std::function<bool(const Turn &)> &rested) {
        std::vector<std::int64_t> resting;
        for (const auto &[id, item] : turns)
            if (rested(item))
                resting.push_back(id);
        bool open = false;
        for (const auto id : resting)
            open = settle(id) || open;
        return open;
    }

    void collectAreas() {
        std::vector<Area> next;
        const auto add = [&](const juce::Component &control, const AutomationTarget &target) {
            if (!control.isEnabled() || !control.isVisible() || control.getBounds().isEmpty())
                return;
            auto rect = getLocalArea(&control, control.getLocalBounds());
            for (auto *p = control.getParentComponent(); p && p != &root; p = p->getParentComponent()) {
                if (!p->isVisible()) return;
                rect = rect.getIntersection(getLocalArea(p, p->getLocalBounds()));
            }
            if (!rect.isEmpty())
                next.push_back({rect, target});
        };
        if (root.transport.isVisible()) {
            const std::array<std::pair<const juce::Component *, const char *>, 13> controls{{
                {&root.transport.tap, "transport.tap"},
                {&root.transport.tempo, "transport.tempo"},
                {&root.transport.metronome, "transport.metronome"},
                {&root.transport.follow, "transport.follow"},
                {&root.transport.play, "transport.play"},
                {&root.transport.stop, "transport.stop"},
                {&root.transport.record, "transport.record"},
                {&root.transport.overdub, "transport.overdub"},
                {&root.transport.automationArm, "transport.automationArm"},
                {&root.transport.reEnable, "transport.reEnable"},
                {&root.transport.punchIn, "transport.punchIn"},
                {&root.transport.loop, "transport.loop"},
                {&root.transport.punchOut, "transport.punchOut"},
            }};
            for (const auto &[control, param] : controls)
                if (const auto *entry = findControlBarBinding(param))
                    add(*control, controlBarTarget(*entry));
        }
        const auto snapshot = root.current();
        for (auto *panel : {&root.mixer, &root.mixerView})
            if (panel->isVisible() && snapshot)
                for (const auto &strip : panel->strips()) {
                    const auto track = strip->track();
                    add(strip->volume, volumeTarget(track));
                    add(strip->pan, panTarget(track));
                    add(strip->active, activatorTarget(track));
                    for (std::size_t i = 0; i < strip->sendKnobs().size(); ++i)
                        if (const auto *route = findSend(snapshot->sends, track, strip->sendsTo(i)))
                            add(*strip->sendKnobs()[i], sendTarget(route->id, snapshot->tracks, strip->sendsTo(i)));
                }
        if (root.devices.isVisible())
            for (const auto &panel : root.devices.panels) {
                if (auto target = root.deviceAutomationTarget(panel->id, std::string(kDeviceActivatorParamRef)))
                    add(panel->enabled, target->second);
                for (const auto &control : panel->controls)
                    if (auto target = root.deviceAutomationTarget(control->device, control->parameter))
                        add(*control, target->second);
            }
        if (areas != next) {
            areas = std::move(next);
            repaint();
        }
    }

    bool hitTest(int x, int y) override {
        return browser.contains(x, y) || std::ranges::any_of(areas, [=](const Area &area) {
            return area.box.contains(x, y);
        });
    }
    void mouseDown(const juce::MouseEvent &e) override {
        if (!e.mods.isLeftButtonDown())
            return;
        for (const auto &area : areas)
            if (area.box.contains(e.getPosition())) {
                arm(area.target);
                return;
            }
    }
    void paint(juce::Graphics &g) override {
        g.setFont(look::font(look::fontBody));
        for (const auto &area : areas) {
            const bool selected = armed && armed->target == area.target;
            const auto item = std::ranges::find_if(bindings, [&](const auto &row) {
                return assigned(row.binding, area.target);
            });
            g.setColour((selected ? look::accent : look::focus).withAlpha(selected ? .85f : .55f));
            g.fillRect(area.box);
            if (item != bindings.end()) {
                g.setColour(look::ink);
                g.drawFittedText(address(item->binding), area.box, juce::Justification::centred, 1);
            }
        }
        if (browser.isEmpty()) return;
        g.setColour(look::panel);
        g.fillRect(browser);
        auto top = browser.withHeight(header).reduced(4, 0);
        g.setColour(look::text);
        g.drawText("MIDI Mappings", top.removeFromTop(22), juce::Justification::centredLeft);
        g.drawText("Max", top.removeFromRight(widthOfNumber), juce::Justification::centredRight);
        g.drawText("Min", top.removeFromRight(widthOfNumber), juce::Justification::centredRight);
        g.drawText("Channel / Control     Path / Name", top, juce::Justification::centredLeft);
    }

    int getNumRows() override { return static_cast<int>(bindings.size()); }
    juce::String getNameForRow(int row) override {
        if (row < 0 || row >= getNumRows()) return {};
        const auto &item = bindings[static_cast<std::size_t>(row)];
        auto result = address(item.binding);
        if (controllerBindingShadowed(item, policyFor(root.commandSettings())))
            result += " (Focus Dial)";
        if (auto target = resolve(item.binding)) {
            auto path = target->device + " / " + target->paramName;
            const auto snapshot = root.current();
            auto trackId = target->ownerKind == "track" ? target->ownerId : 0;
            if (snapshot && target->ownerKind == "routing") {
                for (const auto &send : snapshot->sends)
                    if (send && send->id == target->ownerId && send->sourceKind == "track") {
                        trackId = send->sourceId;
                        break;
                    }
            }
            if (trackId != 0)
                if (auto name = shownName(root.arrangement.geometry, root.reader(), trackId); !name.empty())
                    path = name + " / " + path;
            return result + "    " + juce::String::fromUTF8(path.c_str());
        }
        return result + "    " + juce::String(item.binding.at("target_param").get<std::string>());
    }
    juce::String getTooltipForRow(int row) override { return getNameForRow(row); }
    void paintListBoxItem(int row, juce::Graphics &g, int width, int height, bool selected) override {
        if (row < 0 || row >= getNumRows()) return;
        const auto &b = bindings[static_cast<std::size_t>(row)].binding;
        auto rect = Rect(0, 0, width, height).reduced(4, 0);
        g.fillAll(selected ? look::selection : look::panel);
        g.setColour(selected ? look::ink : look::text);
        g.setFont(look::font(look::fontBody));
        for (const auto *key : {"range_max", "range_min"})
            g.drawText(juce::String(100. * b.at(key).get<double>(), 1) + "%", rect.removeFromRight(widthOfNumber),
                       juce::Justification::centredRight);
        g.drawText(getNameForRow(row), rect, juce::Justification::centredLeft);
    }
    void updateRange(const ControllerBinding &item, Payload data, std::optional<std::int64_t> expected) {
        OpRequest request;
        request.opType = "controller.bind";
        request.label = "Edit MIDI Map";
        request.payload = {{"id", item.id}, {"binding", std::move(data)}};
        commit(std::move(request), expected);
    }
    void listBoxItemClicked(int row, const juce::MouseEvent &event) override {
        if (row < 0 || row >= getNumRows() || !event.mods.isPopupMenu()) return;
        const auto item = bindings[static_cast<std::size_t>(row)];
        juce::PopupMenu menu;
        menu.addItem("Invert Range", !root.editStore().readOnly(), false,
                     [safe = SafePointer<MidiMapPanel>(this), item, expected = head] {
            if (safe && safe->isVisible()) {
                auto b = item.binding;
                std::swap(b.at("range_min"), b.at("range_max"));
                safe->updateRange(item, std::move(b), expected);
            }
        });
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&rows));
    }
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent &event) override {
        if (row < 0 || row >= getNumRows() || root.editStore().readOnly()) return;
        auto rect = rows.getRowPosition(row, true);
        const auto right = rect.getRight() - 4;
        if (event.x < right - 2 * widthOfNumber) return;
        const bool maximum = event.x >= right - widthOfNumber;
        const auto *key = maximum ? "range_max" : "range_min";
        const auto item = bindings[static_cast<std::size_t>(row)];
        field.setTitle(maximum ? "Max" : "Min");
        field.setText(juce::String(100. * item.binding.at(key).get<double>(), 4), false);
        rect.setX(right - (maximum ? 1 : 2) * widthOfNumber);
        field.setBounds(rect.withWidth(widthOfNumber) + rows.getPosition());
        field.onReturnKey = [this, key, item, expected = head] {
            const auto text = field.getText().trim().trimCharactersAtEnd("%").trim().toStdString();
            const auto number = decimal::parseEntry(text);
            if (!number || *number < 0. || *number > 100.) {
                root.say("Enter a percentage from 0 to 100.");
                return;
            }
            auto b = item.binding;
            b[key] = *number / 100.;
            field.setVisible(false);
            updateRange(item, std::move(b), expected);
        };
        field.setVisible(true);
        field.toFront(false);
        field.selectAll();
        if (field.isShowing()) field.grabKeyboardFocus();
    }
    void deleteKeyPressed(int row) override {
        if (row < 0 || row >= getNumRows() || root.editStore().readOnly()) return;
        OpRequest request;
        request.opType = "controller.unbind";
        request.label = "Delete MIDI Mapping";
        request.payload = {{"id", bindings[static_cast<std::size_t>(row)].id}};
        commit(std::move(request), head);
    }

  public:
    explicit MidiMapPanel(AdiRootComponent &owner) : root(owner) {
        setTitle("MIDI Map Mode");
        setWantsKeyboardFocus(true);
        rows.setTitle("MIDI Mappings");
        rows.setRowHeight(20);
        rows.setModel(this);
        addAndMakeVisible(rows);
        addChildComponent(field);
        field.onFocusLost = field.onEscapeKey = [this] { field.setVisible(false); };
        root.addChildComponent(*this);
    }
    ~MidiMapPanel() override {
        rows.setModel(nullptr);
        if (!demanded.empty() && root.devices.parameterDemand)
            root.devices.parameterDemand(this, {});
    }
    bool settle() {
        return settleWhere([](const Turn &) { return true; });
    }
    bool turning() const noexcept { return !turns.empty(); }
    void sync() {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        settleWhere([now](const Turn &item) { return now - item.moved >= 250.; });
        if (!isVisible() && demanded.empty()) return;
        refresh();
        if (!isVisible()) return;
        setBounds(root.getLocalBounds());
        const auto area = root.browser.isVisible() ? root.browser.getBounds() : Rect{};
        if (browser != area) {
            browser = area;
            field.setVisible(false);
            rows.setBounds(browser.withTrimmedTop(header));
            repaint();
        }
        collectAreas();
    }
    void toggle() {
        settle();
        armed.reset();
        learning.reset();
        field.setVisible(false);
        setVisible(!isVisible());
        if (isVisible()) {
            loaded.reset();
            sync();
            toFront(false);
            if (isShowing()) grabKeyboardFocus();
        }
        root.transport.midi.setToggleState(isVisible(), juce::dontSendNotification);
        root.commands_.manager.commandStatusChanged();
    }
    bool arm(const AutomationTarget &target) {
        if (root.editStore().readOnly())
            return root.fail("MIDI mappings require a writable project.");
        if (!isVisible()) toggle();
        refresh();
        learning.reset();
        if (armed && armed->target == target)
            armed.reset();
        else
            armed = Arm{target, root.projectViewGeneration(), juce::Time::getMillisecondCounterHiRes()};
        if (isShowing()) grabKeyboardFocus();
        repaint();
        return true;
    }
    bool keyPressed(const juce::KeyPress &key) override {
        if (key == juce::KeyPress(juce::KeyPress::escapeKey)) {
            if (field.isVisible()) field.setVisible(false);
            else if (armed) armed.reset();
            else toggle();
            repaint();
            return true;
        }
        if (!field.isVisible() && (key == juce::KeyPress(juce::KeyPress::backspaceKey) ||
                                   key == juce::KeyPress(juce::KeyPress::deleteKey))) {
            deleteKeyPressed(rows.getSelectedRow());
            return true;
        }
        return false;
    }
    void receive(const ControllerCc &source, int value, double timeMs, const std::string &legacyPort = {}) {
        const auto policy = policyFor(root.commandSettings());
        refresh();
        const bool hasLegacy = !legacyPort.empty() && legacyPort != source.port;
        const ControllerCc legacySource{legacyPort, source.channel, source.number, source.note};
        // A Focus Dial reservation always wins, including one saved under the
        // legacy raw port id, during both MIDI Learn and normal dispatch.
        if (hasLegacy && policy.focusDial && *policy.focusDial == legacySource)
            return;
        if (isVisible()) {
            if (!armed && learning && learning->source == source)
                relearn(value, policy);
            else
                bind(source, value, policy, timeMs);
            return;
        }
        // A Focus Dial reservation always wins, including a conflicting
        // binding imported from another computer. No double dispatch.
        const auto dispatched = dispatchController(source, value, policy, bindings, {},
                                                   [this](const ControllerBinding &item, int raw) { move(item, raw); });
        if (dispatched != ControllerDispatch::FocusDial && hasLegacy)
            (void)dispatchController(legacySource, value, policy, bindings, {},
                                     [this](const ControllerBinding &item, int raw) { move(item, raw); });
    }
};

bool AdiRootComponent::midiMapMode() const noexcept { return midiMap_ && midiMap_->isVisible(); }
bool AdiRootComponent::toggleMidiMap() {
    if (!midiMap_) midiMap_ = std::make_shared<MidiMapPanel>(*this);
    midiMap_->toggle();
    return true;
}
bool AdiRootComponent::armMidiMap(const AutomationTarget &target) {
    if (!midiMap_) midiMap_ = std::make_shared<MidiMapPanel>(*this);
    return midiMap_->arm(target);
}
void AdiRootComponent::remoteMidi(const std::string &port, int channel, int number, int value, bool note, double timeMs,
                                  const std::string &legacyPort) {
    if (!isEnabled() || port.empty() || channel < 1 || channel > 16 || number < 0 || number > 127 ||
        value < 0 || value > 127 || (note && value == 0) || !std::isfinite(timeMs))
        return;
    try {
        if (!midiMap_) midiMap_ = std::make_shared<MidiMapPanel>(*this);
        midiMap_->receive({port, channel, number, note}, value, timeMs, legacyPort);
    } catch (const std::exception &error) {
        say(error.what());
    }
}
bool AdiRootComponent::settleRemoteMidi() {
    return midiMap_ && midiMap_->settle();
}
bool AdiRootComponent::editHeld() const {
    return (midiMap_ && midiMap_->turning()) || (editsHeld && editsHeld());
}
bool AdiRootComponent::settleHeldEdits(bool *empty) {
    const auto last = [this] {
        const auto step = submitter_.nextUndo();
        return step ? step->txnId : 0;
    };
    const auto before = empty ? last() : 0;
    const bool held = editsHeld && editsHeld();
    const bool turned = settleRemoteMidi();
    if (settleEdits && !settleEdits()) return false;
    // A drag the pointer still holds stays open, and is no empty one.
    if (empty) *empty = (held || turned) && !(editsHeld && editsHeld()) && last() == before;
    return true;
}
void AdiRootComponent::syncMidiMap() {
    if (!midiMap_) return;
    try {
        midiMap_->sync();
    } catch (const std::exception &error) {
        say(error.what());
    }
}
bool AdiRootComponent::midiMapKey(const juce::KeyPress &key) {
    return midiMap_ && midiMap_->keyPressed(key);
}
} // namespace adi::ui

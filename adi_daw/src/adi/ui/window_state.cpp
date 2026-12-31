// SPDX-License-Identifier: GPL-3.0-or-later
#include "window_state.hpp"
#include "analysis_palettes.hpp"
#include "arrangement_geometry.hpp"
#include "spectrum_slope.hpp"
#include "stack_model.hpp"
#include "adi/store.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/json_reader.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
namespace adi::ui {
std::int64_t TransportMailbox::locateSample(const engine::TempoMap &tempo, std::int64_t tick, double rate) noexcept {
    const auto sample = tempo.ticksToSeconds(tick) * rate;
    if (!std::isfinite(sample) || sample <= 0) return 0;
    constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    return sample >= static_cast<double>(limit) ? limit : static_cast<std::int64_t>(std::llround(sample));
}
std::int64_t TransportMailbox::continueTick(const engine::TempoMap &tempo, double rate) const noexcept {
    if (!(rate > 0)) return 0;
    const auto sample = continuePosition_.load(std::memory_order_relaxed);
    const auto tick = tempo.secondsToTicks(static_cast<double>(sample) / rate);
    // Choose a tick that rounds back to the saved sample, including when the inverse floors just below it.
    return tick < std::numeric_limits<std::int64_t>::max() && locateSample(tempo, tick, rate) < sample ? tick + 1 : tick;
}
namespace {
constexpr stack::Constants stackLimits{};
std::int64_t integerOr(const nlohmann::json &j, std::int64_t fallback) {
    if (!j.is_number_integer()) return fallback;
    if (j.is_number_unsigned() && j.get<std::uint64_t>() >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return fallback;
    return j.get<std::int64_t>();
}
}

ViewStateStore::ViewStateStore(Store &s) : store_(s), rackAutoSelect_(s.db()) {
    if (rackAutoSelect_.stored()) return;
    // SC-305. Without the staged table, a rack is on when a window of the song saved it on.
    try {
        SQLite::Statement windows(store_.db(), "SELECT substr(key,7) FROM ui_view WHERE scope_kind='project' "
                                               "AND scope_id IS NULL AND substr(key,1,6)='shell.'");
        while (windows.executeStep())
            for (const auto id : load(windows.getColumn(0).getString()).rackAutoSelect)
                rackAutoSelect_.set(id, true);
    } catch (const std::exception &) {
    }
}

const ViewStateStore::StackPins &ViewStateStore::stackPins() const {
    if (stackPins_) return *stackPins_;
    // Not emplace(): clang (libstdc++ and libc++) settles optional<StackPins>'s
    // default-constructibility inside ViewStateStore's definition, where a
    // nested struct with member initializers does not count as one yet.
    auto &pins = stackPins_.emplace(StackPins{});
    try {
        SQLite::Statement q(store_.db(), "SELECT value FROM ui_view WHERE scope_kind='project' AND scope_id IS NULL AND key='mixview.stack.pins'");
        if (!q.executeStep()) return pins;
        const auto j = json_reader::parse(q.getColumn(0).getString());
        if (!j.is_array()) return pins;
        std::set<std::int64_t> ordered;
        for (const auto &id : j) {
            if (const auto value = integerOr(id, 0); value > 0) ordered.insert(value);
            if (ordered.size() == static_cast<std::size_t>(stackLimits.maxPins)) break;
        }
        pins.ids.assign(ordered.begin(), ordered.end());
    } catch (const std::exception &) {
        pins.ids.clear();
    }
    return pins;
}

bool ViewStateStore::saveStackPins(std::span<const std::int64_t> before, std::span<const std::int64_t> after,
                                   std::string &error) {
    try {
        const auto &current = stackPins();
        std::set<std::int64_t> ids(current.ids.begin(), current.ids.end());
        for (auto id : before)
            if (!std::ranges::binary_search(after, id)) ids.erase(id);
        for (auto id : after)
            if (id > 0 && !std::ranges::binary_search(before, id)) ids.insert(id);
        if (ids.size() > static_cast<std::size_t>(stackLimits.maxPins)) {
            error = "Too many Stack pins";
            return false;
        }
        if (std::ranges::equal(ids, current.ids)) { error.clear(); return true; }
        if (store_.readOnly()) { error = "Project is read-only"; return false; }
        std::vector<std::int64_t> next(ids.begin(), ids.end());
        SQLite::Statement q(store_.db(), "INSERT INTO ui_view(scope_kind,scope_id,key,value) VALUES "
                                         "('project',NULL,'mixview.stack.pins',?) ON CONFLICT DO UPDATE SET value=excluded.value");
        q.bind(1, nlohmann::json(next).dump());
        q.exec();
        stackPins_->ids = std::move(next);
        ++stackPins_->revision;
        error.clear();
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
FloatingState ViewStateStore::loadFloating(const std::string& key) const {
    FloatingState s;
    SQLite::Statement q(store_.db(),"SELECT value FROM ui_view WHERE scope_kind='project' AND scope_id IS NULL AND key=?");
    q.bind(1,"floating."+key);
    if(!q.executeStep()) return s;
    try {
        const auto j=json_reader::parse(q.getColumn(0).getString());
        s.monitor=j.at("monitor").get<std::string>();s.x=j.at("x");s.y=j.at("y");s.width=j.at("width");s.height=j.at("height");s.open=j.at("open");
        if(const auto a=j.find("area");a!=j.end()&&a->is_array()&&a->size()==4)
            {s.areaX=a->at(0);s.areaY=a->at(1);s.areaWidth=a->at(2);s.areaHeight=a->at(3);}
        s.dpi=j.value("dpi",0);
        if(s.width<100 || s.width>10000 || s.height<100 || s.height>10000)return {};
    }catch(const std::exception&){return {};}
    return s;
}
bool ViewStateStore::saveFloating(const std::string& key,const FloatingState& s,std::string& error){
    try {
        if(store_.readOnly()) {error="Project is read-only";return false;}
        nlohmann::json j={{"monitor",s.monitor},{"x",s.x},{"y",s.y},{"width",s.width},{"height",s.height},{"open",s.open},
                          {"area",{s.areaX,s.areaY,s.areaWidth,s.areaHeight}},{"dpi",s.dpi}};
        SQLite::Statement q(store_.db(),"INSERT INTO ui_view(scope_kind,scope_id,key,value) VALUES('project',NULL,?,?) ON CONFLICT DO UPDATE SET value=excluded.value");
        q.bind(1,"floating."+key);q.bind(2,j.dump());q.exec();error.clear();return true;
    }catch(const std::exception& e){error=e.what();return false;}
}
WindowState ViewStateStore::load(const std::string &window, DesktopDefaults defaults) const {
    WindowState state(defaults);
    state.highlightScale = store_.db().tableExists("project_scale_mode");
    SQLite::Statement query(
        store_.db(),
        "SELECT value FROM ui_view WHERE scope_kind='project' AND scope_id IS NULL AND key=?");
    query.bind(1, "shell." + window);
    if (!query.executeStep())
        return state;
    try {
        const auto j = json_reader::parse(query.getColumn(0).getString());
        if (j.at("version") != 1)
            return state;
        const auto &slots = j.at("panels");
        if (slots.size() != 2)
            return state;
        auto panel = [&](std::size_t i) {
            const auto id = slots.at(i).at("id").get<int>();
            if (id < 0 || id > 1)
                throw std::runtime_error("panel id");
            const auto width = slots.at(i).at("width").get<int>();
            if (width < 120 || width > 10000)
                throw std::runtime_error("width");
            return PanelGeometry{static_cast<Panel>(id), width, 120,
                                 slots.at(i).at("collapsed").get<bool>()};
        };
        auto a = panel(0), b = panel(1);
        if (a.panel == b.panel)
            return state;
        const double zoom = j.at("zoom").get<double>();
        const int height = j.at("deviceHeight").get<int>();
        if (!std::isfinite(zoom) || zoom < .25 || zoom > 8 || height < 0 || height > 4000)
            return state;
        state.panels = PanelLayout(a, b, 240);
        state.zoom = zoom;
        state.setDeviceHeight(height);
        state.docked = j.at("docked").get<bool>();
        state.aiChatOpen = j.value("aiChat", false);
        state.timelineLeft = j.value("timelineLeft", 0.);
        // Windows saved before timeline zoom was persisted used the original scale.
        state.pixelsPerQuarter = j.value("pixelsPerQuarter", 48.);
        state.laneHeight = j.value("laneHeight", 88);
        state.mixerView = j.value("mixerView", false);
        state.mixerViewHeight = std::clamp(j.value("mixerViewHeight", WindowState::kMixerViewDefault),
                                           WindowState::kMixerViewMinimum, 4000);
        state.mixView = j.value("mixView", false);
        state.mixViewTab = std::clamp(j.value("mixViewTab", 1), 0, 6);
        state.mixViewDetached = j.value("mixViewDetached", false);
        if (const auto saved = j.find("mixview.stack.baseHeight"); saved != j.end())
            if (const auto base = integerOr(*saved, 0); base > 0) {
                const auto compact = stack::mixChannelGeometry(DensityId::Compact);
                const auto open = stack::mixChannelGeometry(DensityId::Open);
                state.mixStackBaseHeight = static_cast<int>(std::clamp(base,
                    static_cast<std::int64_t>(std::min(compact.baseMin, open.baseMin)),
                    static_cast<std::int64_t>(std::max(compact.baseMax, open.baseMax))));
            }
        if (const auto saved = j.find("mixview.stack.search"); saved != j.end() && saved->is_string()) {
            stack::ViewState view;
            view.window.search = saved->get<std::string>();
            state.mixStackSearch = view.normalised(stackLimits).window.search;
        }
        state.mixAnalyzerDock = j.value("mixAnalyzerDock", false);
        state.clipView = j.value("clipView", false);
        state.clipViewHeight = std::clamp(j.value("clipViewHeight", 286), 0, 4000);
        state.noteGridSnap = j.value("noteGridSnap", true);
        state.noteGridFixed = j.value("noteGridFixed", state.noteGridFixed);
        state.noteGridTriplet = j.value("noteGridTriplet", false);
        state.noteGridNarrow = std::clamp(j.value("noteGridNarrow", 0), -2, 2);
        if (const double quarters = j.value("noteGridFixedQuarters", .25); std::isfinite(quarters))
            state.noteGridFixedQuarters = std::clamp(quarters, 1. / 8, 32.);
        state.highlightScale = j.value("highlightScale", state.highlightScale);
        state.noteColours = std::clamp(j.value("noteColours", 0), 0, 4);
        // 0: the Velocity lane hidden (SC-238); otherwise as its divider left it.
        if (const int lane = j.value("noteLaneHeight", 56); lane <= 0)
            state.noteLaneHeight = 0;
        else
            state.noteLaneHeight = std::clamp(lane, 50, 2000);
        state.noteSpelling = std::clamp(j.value("noteSpelling", 0), 0, 4);
        state.clipPanelsFolded = j.value("clipPanelsFolded", false);
        // Kept under a new name since the stacked column became the default (the director's Mac test of
        // 4 December): every window saved before held the old default, side by side at this height, so
        // the old name is not read and each window starts stacked once.
        state.clipPanelsArrangement = std::clamp(j.value("clipPanels", 2), 0, 2);
        state.quantizeValue = std::clamp(j.value("quantizeValue", 0), 0, 9);
        state.quantizeAmount = std::clamp(j.value("quantizeAmount", 100), 0, 100);
        state.quantizeSwing = std::clamp(j.value("quantizeSwing", 0), 0, 100);
        state.quantizeStarts = j.value("quantizeStarts", true);
        state.quantizeEnds = j.value("quantizeEnds", false);
        state.mixAnalyzerWidth = std::clamp(j.value("mixAnalyzerWidth", 300), 240, 420);
        state.mixAnalyzerSource = std::clamp(j.value("mixAnalyzerSource", 0), 0, 1);
        state.mixAnalyzerPoint = std::clamp(j.value("mixAnalyzerPoint", 0), 0, 2);
        state.mixAnalyzerChannel = std::clamp(j.value("mixAnalyzerChannel", 0), 0, 4);
        if (const auto saved = j.find("infoAnalyserMode"); saved != j.end()) {
            const auto mode = integerOr(*saved, -1);
            if (mode >= 0 && mode <= static_cast<int>(InfoAnalyserMode::ClassicScope))
                state.infoAnalyserMode = static_cast<InfoAnalyserMode>(mode);
        }
        const auto palette = j.value("analysisPalette", std::string("adi"));
        const bool knownPalette = palettes::id(palettes::find(palette)) == palette;
        state.analysisPalette = knownPalette ? palette : "adi";
        state.analysisPaletteReverse = knownPalette && j.value("analysisPaletteReverse", false);
        const auto slope = j.value("analysisSpectrumSlope", std::string("flat"));
        state.analysisSpectrumSlope = spectrumSlopeId(spectrumSlopeFromId(slope));
        state.showReference = j.value("showReference", false);
        state.hideReturns = j.value("hideReturns", false);
        state.follow = j.value("follow", state.follow);
        state.overview = j.value("overview", true);
        state.inOut = j.value("inOut", true);
        state.sends = j.value("sends", true);
        state.trackMixer = j.value("trackMixer", true);
        state.mixerInOut = j.value("mixerInOut", false);
        state.mixerSends = j.value("mixerSends", true);
        state.trackOptions = j.value("trackOptions", false);
        state.mixerTrackOptions = j.value("mixerTrackOptions", false);
        state.performanceImpact = j.value("performanceImpact", false);
        state.autoZoom = j.value("autoZoom", false);
        state.zoomHeight = std::clamp(j.value("zoomHeight", ArrangementGeometry::kDefaultZoomHeight),
                                      ArrangementGeometry::kMinTrackHeight, ArrangementGeometry::kMaxTrackHeight);
        state.viewGroup = j.value("viewGroup", std::int64_t{0});
        state.gridSnap = j.value("gridSnap", true);
        state.gridFixed = j.value("gridFixed", false);
        state.gridTriplet = j.value("gridTriplet", false);
        // Within the widths the lanes' menu names: Widest to Narrowest, 8 Bars to 1/32.
        state.gridNarrow = std::clamp(j.value("gridNarrow", state.gridNarrow), -2, 2);
        const double fixedStep = j.value("gridFixedQuarters", .25);
        state.gridFixedQuarters = std::isfinite(fixedStep) ? std::clamp(fixedStep, 1. / 8, 32.) : .25;
        if (j.contains("folded"))
            for (const auto &id : j.at("folded"))
                state.foldedDevices.insert(id.get<std::int64_t>());
        if (j.contains("rackMixerTracks"))
            for (const auto &id : j.at("rackMixerTracks"))
                state.rackMixerTracks.insert(id.get<std::int64_t>());
        if (j.contains("rackMixerChains"))
            for (const auto &id : j.at("rackMixerChains"))
                state.rackMixerChains.insert(id.get<std::int64_t>());
        if (j.contains("rackAutoSelect"))
            for (const auto &id : j.at("rackAutoSelect"))
                state.rackAutoSelect.insert(id.get<std::int64_t>());
        if (j.contains("foldedGroups"))
            for (const auto &id : j.at("foldedGroups"))
                state.foldedGroups.insert(id.get<std::int64_t>());
        if (j.contains("foldedTracks"))
            for (const auto &id : j.at("foldedTracks"))
                state.foldedTracks.insert(id.get<std::int64_t>());
        if (j.contains("laneHeights"))
            for (const auto &pair : j.at("laneHeights")) {
                const auto id = pair.at(0).get<std::int64_t>();
                const auto h = pair.at(1).get<int>();
                if (id <= 0 || h < 24 || h > 512)
                    return WindowState(defaults);
                state.laneHeights[id] = h;
            }
        if (const auto choices = j.find("automationChoices"); choices != j.end() && choices->is_array())
            for (const auto &choice : *choices) {
                if (!choice.is_array() || choice.size() != 4 || !choice[1].is_string() || !choice[3].is_string())
                    continue;
                const auto track = integerOr(choice[0], 0);
                const auto owner = integerOr(choice[2], 0);
                const auto &kind = choice[1].get_ref<const std::string &>();
                const auto &ref = choice[3].get_ref<const std::string &>();
                if (track > 0 && owner > 0 && !ref.empty() &&
                    (kind == "track" || kind == "routing" || kind == "device"))
                    state.automationChoices.insert_or_assign(track, WindowState::AutomationChoice{kind, owner, ref});
            }
        const auto readAutomationTracks = [&](const char *key, auto &tracks) {
            if (const auto list = j.find(key); list != j.end() && list->is_array())
                for (const auto &entry : *list)
                    if (const auto id = integerOr(entry, 0); id > 0)
                        tracks.insert(id);
        };
        readAutomationTracks("hiddenAutomationOverlays", state.hiddenAutomationOverlays);
        readAutomationTracks("collapsedAutomationLanes", state.collapsedAutomationLanes);
        if (!std::isfinite(state.timelineLeft) || state.timelineLeft < 0 ||
            !std::isfinite(state.pixelsPerQuarter) || state.pixelsPerQuarter < ArrangementGeometry::kMinScale ||
            state.pixelsPerQuarter > ArrangementGeometry::kMaxScale || state.laneHeight < 24 || state.laneHeight > 512)
            return WindowState(defaults);
        return state;
    } catch (const std::exception &) {
        return WindowState(defaults);
    }
}
bool ViewStateStore::save(const std::string &window, const WindowState &state, std::string &error) {
    try {
        if (store_.readOnly()) {
            error = "Project is read-only";
            return false;
        }
        if (!std::isfinite(state.timelineLeft) || state.timelineLeft < 0 ||
            !std::isfinite(state.pixelsPerQuarter) || state.pixelsPerQuarter < ArrangementGeometry::kMinScale ||
            state.pixelsPerQuarter > ArrangementGeometry::kMaxScale || state.laneHeight < 24 || state.laneHeight > 512 ||
            !std::isfinite(state.zoom) || state.zoom < .25 || state.zoom > 8 ||
            state.deviceHeight < state.deviceFloor || state.deviceHeight > 4000 ||
            state.mixAnalyzerWidth < 240 || state.mixAnalyzerWidth > 420 ||
            state.mixAnalyzerSource < 0 || state.mixAnalyzerSource > 1 ||
            state.mixAnalyzerPoint < 0 || state.mixAnalyzerPoint > 2 ||
            state.mixAnalyzerChannel < 0 || state.mixAnalyzerChannel > 4 ||
            palettes::id(palettes::find(state.analysisPalette)) != state.analysisPalette ||
            !validSpectrumSlopeId(state.analysisSpectrumSlope)) {
            error = "Invalid view geometry";
            return false;
        }
        for (const auto &p : state.panels.slots())
            if (p.width < p.minWidth || p.width > 10000) {
                error = "Invalid panel width";
                return false;
            }
        nlohmann::json j = {{"version", 1},
                            {"zoom", state.zoom},
                            {"deviceHeight", state.deviceHeight},
                            {"docked", state.docked},
                            {"aiChat", state.aiChatOpen},
                            {"timelineLeft", state.timelineLeft},
                            {"pixelsPerQuarter", state.pixelsPerQuarter},
                            {"laneHeight", state.laneHeight},
                            {"mixerView", state.mixerView},
                            {"mixerViewHeight", state.mixerViewHeight},
                            {"mixView", state.mixView},
                            {"mixViewTab", state.mixViewTab},
                            {"mixViewDetached", state.mixViewDetached},
                            {"mixview.stack.search", state.mixStackSearch},
                            {"mixAnalyzerDock", state.mixAnalyzerDock},
                            {"infoAnalyserMode", static_cast<int>(state.infoAnalyserMode)},
                            {"clipView", state.clipView},
                            {"clipViewHeight", state.clipViewHeight},
                            {"noteGridSnap", state.noteGridSnap},
                            {"noteGridFixed", state.noteGridFixed},
                            {"noteGridTriplet", state.noteGridTriplet},
                            {"noteGridNarrow", state.noteGridNarrow},
                            {"noteGridFixedQuarters", state.noteGridFixedQuarters},
                            {"highlightScale", state.highlightScale},
                            {"noteColours", state.noteColours},
                            {"noteLaneHeight", state.noteLaneHeight},
                            {"noteSpelling", state.noteSpelling},
                            {"clipPanelsFolded", state.clipPanelsFolded},
                            {"clipPanels", state.clipPanelsArrangement},
                            {"quantizeValue", state.quantizeValue},
                            {"quantizeAmount", state.quantizeAmount},
                            {"quantizeSwing", state.quantizeSwing},
                            {"quantizeStarts", state.quantizeStarts},
                            {"quantizeEnds", state.quantizeEnds},
                            {"mixAnalyzerWidth", state.mixAnalyzerWidth},
                            {"mixAnalyzerSource", state.mixAnalyzerSource},
                            {"mixAnalyzerPoint", state.mixAnalyzerPoint},
                            {"mixAnalyzerChannel", state.mixAnalyzerChannel},
                            {"analysisPalette", state.analysisPalette},
                            {"analysisPaletteReverse", state.analysisPaletteReverse},
                            {"analysisSpectrumSlope", state.analysisSpectrumSlope},
                            {"showReference", state.showReference},
                            {"hideReturns", state.hideReturns},
                            {"follow", state.follow},
                            {"overview", state.overview},
                            {"inOut", state.inOut},
                            {"sends", state.sends},
                            {"trackMixer", state.trackMixer},
                            {"mixerInOut", state.mixerInOut},
                            {"mixerSends", state.mixerSends},
                            {"trackOptions", state.trackOptions},
                            {"mixerTrackOptions", state.mixerTrackOptions},
                            {"performanceImpact", state.performanceImpact},
                            {"autoZoom", state.autoZoom},
                            {"zoomHeight", state.zoomHeight},
                            {"viewGroup", state.viewGroup},
                            {"gridSnap", state.gridSnap},
                            {"gridFixed", state.gridFixed},
                            {"gridTriplet", state.gridTriplet},
                            {"gridNarrow", state.gridNarrow},
                            {"gridFixedQuarters", state.gridFixedQuarters},
                            {"panels", nlohmann::json::array()}};
        for (const auto &p : state.panels.slots())
            j["panels"].push_back({{"id", static_cast<int>(p.panel)},
                                   {"width", p.width},
                                   {"collapsed", p.collapsed}});
        if (state.mixStackBaseHeight) j["mixview.stack.baseHeight"] = *state.mixStackBaseHeight;
        j["folded"] = state.foldedDevices;
        j["rackMixerTracks"] = state.rackMixerTracks;
        j["rackMixerChains"] = state.rackMixerChains;
        // The song's windows share the switches, so each writes the whole set.
        if (!rackAutoSelect_.stored()) j["rackAutoSelect"] = rackAutoSelect_.enabledIds();
        j["foldedGroups"] = state.foldedGroups;
        j["foldedTracks"] = state.foldedTracks;
        j["laneHeights"] = nlohmann::json::array();
        for (const auto &[id, h] : state.laneHeights) {
            if (id <= 0 || h < 24 || h > 512) {
                error = "Invalid lane height";
                return false;
            }
            j["laneHeights"].push_back({id, h});
        }
        if (!state.automationChoices.empty()) {
            j["automationChoices"] = nlohmann::json::array();
            for (const auto &[track, choice] : state.automationChoices)
                j["automationChoices"].push_back({track, choice.ownerKind, choice.ownerId, choice.paramRef});
        }
        if (!state.hiddenAutomationOverlays.empty())
            j["hiddenAutomationOverlays"] = state.hiddenAutomationOverlays;
        if (!state.collapsedAutomationLanes.empty())
            j["collapsedAutomationLanes"] = state.collapsedAutomationLanes;
        SQLite::Transaction transaction(store_.db());
        SQLite::Statement st(store_.db(),
                             "INSERT INTO ui_view(scope_kind,scope_id,key,value) VALUES "
                             "('project',NULL,?,?) ON CONFLICT DO UPDATE SET value=excluded.value");
        st.bind(1, "shell." + window);
        st.bind(2, j.dump());
        st.exec();
        transaction.commit();
        error.clear();
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
} // namespace adi::ui

// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_control.hpp"
#include "ui_headless_peer.hpp"
#include "ui_shell.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <typeinfo>
#if !defined(_MSC_VER)
#include <cxxabi.h>
#endif

namespace adi::ui {
namespace {
using Json = nlohmann::json;
using Point = juce::Point<int>;
using Box = juce::Rectangle<int>;
using Mods = juce::ModifierKeys;
constexpr auto mouse = juce::MouseInputSource::InputSourceType::mouse;
constexpr int maxSteps = 256;

Json rect(Box box) {
    return {{"x", box.getX()}, {"y", box.getY()}, {"width", box.getWidth()}, {"height", box.getHeight()}};
}

std::string componentType(const std::type_info &type) {
    // Adapted from Melatonin Inspector's component_helpers.h (see the notice).
#if defined(_MSC_VER)
    return juce::String(type.name()).replace("class ", "").replace("struct ", "").toStdString();
#else
    int status = 0;
    const std::unique_ptr<char, decltype(&std::free)> name(
        abi::__cxa_demangle(type.name(), nullptr, nullptr, &status), &std::free);
    return name ? name.get() : type.name();
#endif
}

std::string fontOf(juce::Component &component) {
    // Adapted from Melatonin Inspector's component_helpers.h.
    std::optional<juce::Font> font;
    auto &look = component.getLookAndFeel();
    if (auto *label = dynamic_cast<juce::Label *>(&component))
        font = label->getFont();
    else if (auto *editor = dynamic_cast<juce::TextEditor *>(&component))
        font = editor->getFont();
    else if (auto *button = dynamic_cast<juce::TextButton *>(&component))
        font = look.getTextButtonFont(*button, button->getHeight());
    else if (auto *slider = dynamic_cast<juce::Slider *>(&component))
        font = look.getSliderPopupFont(*slider);
    else if (auto *combo = dynamic_cast<juce::ComboBox *>(&component))
        font = look.getComboBoxFont(*combo);
    if (!font)
        return {};
    return (font->getTypefaceName() + " " + font->getTypefaceStyle() + " " + juce::String(font->getHeight())).toStdString();
}

const char *roleName(juce::AccessibilityRole role) {
    // Melatonin Inspector's role names from component_model.h.
    switch (role) {
#define ADI_ROLE(item) case juce::AccessibilityRole::item: return #item;
        ADI_ROLE(button)
        ADI_ROLE(toggleButton)
        ADI_ROLE(radioButton)
        ADI_ROLE(comboBox)
        ADI_ROLE(image)
        ADI_ROLE(slider)
        ADI_ROLE(label)
        ADI_ROLE(staticText)
        ADI_ROLE(editableText)
        ADI_ROLE(menuItem)
        ADI_ROLE(menuBar)
        ADI_ROLE(popupMenu)
        ADI_ROLE(table)
        ADI_ROLE(tableHeader)
        ADI_ROLE(column)
        ADI_ROLE(row)
        ADI_ROLE(cell)
        ADI_ROLE(hyperlink)
        ADI_ROLE(list)
        ADI_ROLE(listItem)
        ADI_ROLE(tree)
        ADI_ROLE(treeItem)
        ADI_ROLE(progressBar)
        ADI_ROLE(group)
        ADI_ROLE(dialogWindow)
        ADI_ROLE(window)
        ADI_ROLE(scrollBar)
        ADI_ROLE(tooltip)
        ADI_ROLE(splashScreen)
        ADI_ROLE(ignored)
        ADI_ROLE(unspecified)
#undef ADI_ROLE
    }
    return "unknown";
}

std::string titleOf(juce::Component &component) {
    if (const auto *label = dynamic_cast<juce::Label *>(&component))
        return label->getText().toStdString();
    if (auto *access = component.getAccessibilityHandler())
        if (auto title = access->getTitle(); title.isNotEmpty())
            return title.toStdString();
    if (component.getTitle().isNotEmpty())
        return component.getTitle().toStdString();
    return component.getName().toStdString();
}

struct Element {
    juce::Component *component;
    std::string id;
    std::string title;
};

// JSON Pointer escaping retains literal slashes in component titles and ids.
std::string segment(const std::string &value) {
    std::string escaped;
    for (char ch : value) {
        if (ch == '~')
            escaped += "~0";
        else if (ch == '/')
            escaped += "~1";
        else if (ch == '#')
            escaped += "~2";
        else
            escaped += ch;
    }
    return escaped;
}

void collect(juce::Component &parent, const std::string &path, std::vector<Element> &out) {
    std::map<std::string, int> occurrences;
    for (auto *child : parent.getChildren()) {
        auto title = titleOf(*child);
        auto explicitId = child->getComponentID().toStdString();
        const auto base = title.empty() ? componentType(typeid(*child)) : title;
        const auto occurrence = ++occurrences[base];
        auto id = explicitId.empty() ? path + "/" + segment(base)
                                     : std::move(explicitId);
        if (child->getComponentID().isEmpty() && occurrence > 1)
            id += "#" + std::to_string(occurrence);
        out.push_back({child, id, std::move(title)});
        collect(*child, id, out);
    }
}

std::vector<Element> elements(const UiControl::Window &window) {
    std::vector<Element> out{{window.component, window.id, titleOf(*window.component)}};
    collect(*window.component, window.id, out);
    return out;
}

juce::Component &findElement(const UiControl::Window &window, const Json &params) {
    if (!params.contains("target") && !params.contains("title"))
        return *window.component;
    const auto key = params.contains("target") ? "target" : "title";
    const auto name = params.at(key).get<std::string>();
    const auto byId = params.contains("target");
    const auto found = elements(window);
    juce::Component *result = nullptr;
    for (const auto &element : found) {
        if (byId ? element.id != name : element.title != name || !element.component->isShowing())
            continue;
        if (result != nullptr)
            throw std::runtime_error("Ambiguous element: " + name);
        result = element.component;
    }
    if (result == nullptr)
        throw std::runtime_error("Element not found: " + name);
    return *result;
}

Box bounds(const UiControl::Window &window, const juce::Component &component) {
    return window.component->getLocalArea(&component, component.getLocalBounds());
}

juce::AccessibilityRole componentRole(const juce::Component &component, const juce::AccessibilityHandler *access) {
    using Role = juce::AccessibilityRole;
    if (access)
        return access->getRole();
    // A software peer may have no platform accessibility backend.
    if (!component.isAccessible()) return Role::ignored;
    if (dynamic_cast<const juce::ToggleButton *>(&component)) return Role::toggleButton;
    if (dynamic_cast<const juce::Button *>(&component)) return Role::button;
    if (dynamic_cast<const juce::Slider *>(&component)) return Role::slider;
    if (dynamic_cast<const juce::ComboBox *>(&component)) return Role::comboBox;
    if (dynamic_cast<const juce::TextEditor *>(&component)) return Role::editableText;
    if (dynamic_cast<const juce::Label *>(&component)) return Role::label;
    if (dynamic_cast<const juce::ListBox *>(&component)) return Role::list;
    if (dynamic_cast<const juce::DocumentWindow *>(&component)) return Role::window;
    return Role::unspecified;
}

Json describe(const UiControl::Window &window, const Element &element) {
    auto &component = *element.component;
    auto *access = component.getAccessibilityHandler();
    const auto &lookAndFeel = component.getLookAndFeel();
    Json description{
        {"id", element.id}, {"title", element.title}, {"type", componentType(typeid(component))},
        {"role", roleName(componentRole(component, access))}, {"bounds", rect(bounds(window, component))},
        {"visible", component.isShowing()}, {"enabled", component.isEnabled()},
        {"focused", component.hasKeyboardFocus(false)},
        {"lookAndFeel", componentType(typeid(lookAndFeel))}, {"font", fontOf(component)}};
    if (auto *value = access ? access->getValueInterface() : nullptr)
        description["value"] = value->getCurrentValueAsString().toStdString();
    return description;
}

Json lint(const UiControl::Window &window, const std::vector<Element> &found) {
    Json issues = Json::array();
    std::map<std::string, unsigned> ids;
    for (const auto &element : found) {
        auto &component = *element.component;
        if (++ids[element.id] == 2)
            issues.push_back({{"id", element.id}, {"rule", "duplicate-id"}});
        if (!component.isShowing())
            continue;
        if (component.getLocalBounds().isEmpty())
            issues.push_back({{"id", element.id}, {"rule", "zero-size"}});
        if (component.getWantsKeyboardFocus() && element.title.empty())
            issues.push_back({{"id", element.id}, {"rule", "unnamed"}});
        if (const auto *parent = component.getParentComponent(); parent && &component != window.component
            && !parent->getLocalBounds().contains(parent->getLocalArea(&component, component.getLocalBounds())))
            issues.push_back({{"id", element.id}, {"rule", "outside-parent"}});
    }
    return issues;
}

Json windowState(AdiRootComponent *root) {
    if (!root)
        return Json::object();
    Json data{{"playing", root->playing()}, {"undo", root->undoTitle(false)}, {"redo", root->undoTitle(true)},
              {"tick", root->timelineTick()}, {"clipView", root->state().clipView},
              {"mixerView", root->state().mixerView}, {"automationMode", root->automationMode()},
              {"status", root->error()}, {"tracks", Json::array()}};
    if (auto snapshot = root->current()) {
        data["generation"] = snapshot->seq;
        data["bpm"] = snapshot->tempo ? snapshot->tempo->bpmAt(0) : 0.;
        if (!snapshot->meters.empty())
            data["meter"] = {snapshot->meters.front().numerator, snapshot->meters.front().denominator};
        data["loop"] = snapshot->transport.loopEnabled;
        data["automationOverridden"] = snapshot->automationOverridden;
        data["automation"] = Json::array();
        for (const auto &lane : snapshot->automationLanes) {
            std::size_t points = 0;
            for (const auto &envelope : lane->envelopes)
                points += envelope->points.size();
            data["automation"].push_back({{"owner", lane->ownerId}, {"parameter", lane->paramRef},
                                           {"points", points}, {"overridden", lane->overridden}});
        }
        data["sends"] = Json::array();
        for (const auto &send : snapshot->sends)
            data["sends"].push_back({{"from", send->sourceId}, {"to", send->destinationId},
                                      {"volumeDb", send->gainDb}, {"enabled", send->enabled}});
        for (const auto &track : snapshot->tracks) {
            Json row{{"id", track->id}, {"kind", track->kind}, {"parent", track->parent},
                     {"name", shownName(root->arrangement.geometry, root->reader(), track->id)},
                     {"armed", track->recordArmed}, {"volumeDb", track->volumeDb}, {"clips", Json::array()}};
            for (const auto &clip : track->clips) {
                row["clips"].push_back({{"id", clip->id}, {"name", clip->name}, {"tick", clip->posTicks},
                                         {"length", clip->lengthTicks}, {"audio", clip->audio.has_value()},
                                         {"loop", clip->loopEnabled}});
            }
            data["tracks"].push_back(std::move(row));
        }
    }
    return data;
}

Point boundedPoint(Point point) {
    constexpr int limit = 32768;
    if (point.x < -limit || point.x > limit || point.y < -limit || point.y > limit)
        throw std::runtime_error("Point exceeds coordinate range");
    return point;
}

Point pointFrom(const UiControl::Window &window, const Json &point) {
    if (point.contains("target") || point.contains("title")) {
        const auto &component = findElement(window, point);
        if (!component.isShowing() || !component.isEnabled())
            throw std::runtime_error("Target is hidden or disabled");
        const auto box = bounds(window, component);
        const auto offset = boundedPoint({point.value("x", box.getWidth() / 2),
                                          point.value("y", box.getHeight() / 2)});
        return boundedPoint(box.getPosition() + offset);
    }
    const auto at = boundedPoint({point.at("x").get<int>(), point.at("y").get<int>()});
    const auto offset = boundedPoint({point.value("offsetX", 0), point.value("offsetY", 0)});
    return boundedPoint(at + offset);
}

int modifiers(const Json &params) {
    int flags = 0;
    if (const auto field = params.find("modifiers"); field != params.end()) {
        if (!field->is_array() || field->size() > 5)
            throw std::runtime_error("Expected a modifier array");
        for (const auto &modifier : *field) {
            if (modifier == "primary") flags |= Mods::commandModifier;
            else if (modifier == "ctrl") flags |= Mods::ctrlModifier;
            else if (modifier == "alt") flags |= Mods::altModifier;
            else if (modifier == "shift") flags |= Mods::shiftModifier;
            else if (modifier == "command") flags |= Mods::commandModifier;
            else throw std::runtime_error("Unknown modifier");
        }
    }
    return flags;
}

int button(const Json &params) {
    const auto name = params.value("button", std::string("left"));
    if (name == "left") return Mods::leftButtonModifier;
    if (name == "right") return Mods::rightButtonModifier;
    if (name == "middle") return Mods::middleButtonModifier;
    throw std::runtime_error("Unknown pointer button");
}

int keyCode(const Json &params) {
    const auto &value = params.at("key");
    if (value.is_number_integer()) {
        const auto code = value.get<int>();
        if (code > 0)
            return code;
        throw std::runtime_error("Invalid key code");
    }
    const auto name = juce::String(value.get<std::string>());
    if (name.length() == 1)
        return static_cast<int>(juce::CharacterFunctions::toUpperCase(name[0]));
    if (name.equalsIgnoreCase("space"))
        return juce::KeyPress::spaceKey;
    const auto parsed = juce::KeyPress::createFromDescription(name);
    if (!parsed.isValid())
        throw std::runtime_error("Unknown key");
    if ((parsed.getModifiers().getRawFlags() & Mods::allKeyboardModifiers) != 0)
        throw std::runtime_error("Specify key modifiers separately");
    return parsed.getKeyCode();
}

Json arrangement(const UiControl::Window &window, const std::string &method, const Json &params) {
    if (!window.root)
        throw std::runtime_error("This window has no arrangement");
    const auto &view = window.root->arrangement;
    if (!view.canvas.isShowing())
        throw std::runtime_error("Arrangement is hidden");
    const auto &reader = window.root->reader();
    const auto &geometry = view.geometry;
    if (method == "ui.arrangement.locate") {
        const auto track = params.at("track").get<std::int64_t>();
        if (!geometry.shown(track) || geometry.rows(reader).find(track) >= geometry.rows(reader).size())
            throw std::runtime_error("Track has no arrangement row");
        const auto tick = params.at("tick").get<std::int64_t>();
        const auto pixel = geometry.x(tick);
        if (pixel < 0 || pixel >= view.canvas.getWidth())
            throw std::runtime_error("Tick is outside the visible arrangement");
        const auto area = params.value("area", std::string("clips"));
        const auto offset = params.value("yOffset", geometry.heightFor(track) / 2);
        if (offset < 0 || offset >= geometry.heightFor(track))
            throw std::runtime_error("Track offset is outside the clip row");
        Point local{static_cast<int>(std::lround(pixel)), geometry.rowTop(reader, track) + offset};
        if (!view.canvas.getLocalBounds().contains(local) || geometry.trackAt(reader, local.y) != reader.findTrack(track))
            throw std::runtime_error("Track is outside the visible arrangement");
        const juce::Component *component = &view.canvas;
        if (area == "header") {
            component = &view.headers;
            local.x = view.headers.getWidth() / 2;
        } else if (area == "automation") {
            bool found = false;
            for (const auto &body : view.canvas.laneBodies()) {
                if (body.track->id != track)
                    continue;
                for (int y = static_cast<int>(std::ceil(body.top)); y < static_cast<int>(body.bottom); ++y)
                    if (auto line = view.canvas.automationLineAt({static_cast<float>(local.x), static_cast<float>(y)});
                        line && line->track->id == track) {
                        local.y = y;
                        found = true;
                        break;
                    }
                if (found)
                    break;
            }
            if (!found)
                throw std::runtime_error("No visible automation line at the point");
        } else if (area != "clips") {
            throw std::runtime_error("Unknown arrangement area");
        }
        const auto point = window.component->getLocalPoint(component, local);
        return {{"x", point.x}, {"y", point.y}};
    }
    const auto local = view.canvas.getLocalPoint(window.component, pointFrom(window, params));
    if (!view.canvas.getLocalBounds().contains(local))
        throw std::runtime_error("Point is outside the arrangement");
    const auto tick = geometry.tick(local.x);
    const auto *track = geometry.trackAt(reader, local.y);
    const auto *clip = track ? geometry.hit(*track, tick) : nullptr;
    return {{"tick", tick}, {"track", track ? Json(track->id) : Json(nullptr)},
            {"clip", clip ? Json(clip->id) : Json(nullptr)}};
}

Json centre(Box box) {
    auto data = rect(box);
    data["x"] = box.getCentreX();
    data["y"] = box.getCentreY();
    return data;
}

Json locate(const UiControl::Window &window, const std::string &method, const Json &params) {
    if (!window.root)
        throw std::runtime_error("Location requires the main workspace");
    auto &root = *window.root;
    if (method == "ui.browser.locate") {
        auto &browser = root.browser;
        if (!browser.isShowing())
            throw std::runtime_error("Browser is hidden");
        const auto title = params.at("name").get<std::string>();
        const auto &sidebar = browser.sidebar();
        if (params.value("sidebar", false)) {
            for (std::size_t index = 0; index < sidebar.size(); ++index)
                if (sidebar[index].name == juce::String(title)) {
                    const auto box = browser.sidebarRowBounds(static_cast<int>(index)).getIntersection(browser.sidebarArea());
                    if (!box.isEmpty())
                        return centre(window.component->getLocalArea(&browser, box));
                    break;
                }
        } else {
            const auto &rows = browser.rows();
            for (std::size_t index = 0; index < rows.size(); ++index)
                if (rows[index].device && rows[index].device->name == title) {
                    const auto box = browser.list.getRowPosition(static_cast<int>(index), true)
                                                  .getIntersection(browser.list.getLocalBounds());
                    if (!box.isEmpty())
                        return centre(window.component->getLocalArea(&browser.list, box));
                    break;
                }
        }
        throw std::runtime_error("Browser row outside view: " + title);
    }
    if (method == "ui.mixer.locate") {
        const auto track = params.at("track").get<std::int64_t>();
        const auto control = params.at("control").get<std::string>();
        auto &mixer = params.value("vertical", false) ? root.mixerView : root.mixer;
        for (auto *child : mixer.getChildren()) {
            auto *strip = dynamic_cast<MixerStrip *>(child);
            if (!strip || !strip->isShowing() || strip->track() != track)
                continue;
            const juce::Component *target = nullptr;
            if (control == "arm") target = &strip->arm;
            else if (control == "volume") target = &strip->volume;
            else if (control == "send" && !strip->sendKnobs().empty()) target = strip->sendKnobs().front().get();
            else if (control == "title" && mixer.vertical())
                return centre(window.component->getLocalArea(strip, strip->getLocalBounds().withHeight(MixerStrip::kTitleHeight)));
            if (target && target->isShowing())
                return centre(bounds(window, *target));
        }
        throw std::runtime_error("Mixer control is outside the visible area");
    }
    auto &editor = root.clipView.notes;
    if (!editor.isShowing())
        throw std::runtime_error("Note editor is hidden");
    const auto tick = params.at("tick").get<std::int64_t>();
    const auto lane = params.contains("velocity") ? editor.velocityArea() : editor.notesArea();
    const auto pixel = editor.time.x(tick);
    if (pixel < 0 || pixel >= lane.getWidth())
        throw std::runtime_error("Tick is outside the note editor");
    int y = 0;
    if (params.contains("velocity")) {
        const auto velocity = params.at("velocity").get<int>();
        if (velocity < 1 || velocity > 127)
            throw std::runtime_error("Invalid velocity");
        y = static_cast<int>(std::lround(velocityY(velocity, lane.getY() + 6, lane.getHeight() - 11)));
    } else {
        const auto key = params.at("key").get<int>();
        const auto keyTop = editor.keys.y(key);
        if (!keyTop)
            throw std::runtime_error("Key is outside the note editor");
        y = lane.getY() + *keyTop + editor.keys.keyHeight / 2;
    }
    const Point local{lane.getX() + static_cast<int>(std::lround(pixel)), y};
    if (!lane.contains(local))
        throw std::runtime_error("Location is outside the note editor");
    const auto point = window.component->getLocalPoint(&editor, local);
    return {{"x", point.x}, {"y", point.y}};
}

struct Result {
    Json data = Json::object();
    juce::Image image;
};

struct RestoreInputClock {
    juce::Component::SafePointer<AdiRootComponent> root;
    InputClock saved;
    ~RestoreInputClock() {
        if (root)
            root->input = std::move(saved);
    }
};
} // namespace

struct UiControl::State {
    Windows windows;
    Frame frame;
    Hold hold;
    bool pending = false;
    std::uint64_t frameNumber = 0;
    juce::int64 mouseTime = juce::Time::currentTimeMillis();
    juce::Component::SafePointer<juce::Component> dragWindow;
    int dragFlags = 0;
    Point dragPoint;

    void drawFrame() {
        if (frame)
            frame();
        else
            for (const auto &window : windows())
                if (window.root)
                    window.root->frame();
        ++frameNumber;
    }

    void pointer(const Window &window, Point point, int flags, juce::int64 waitMs) {
        auto &component = *window.component;
        auto *peer = component.getPeer();
        if (!peer)
            throw std::runtime_error("Window lost its peer during pointer input");
        const auto global = component.localPointToGlobal(point).toFloat();
        const juce::ScopedValueSetter<Mods> active(Mods::currentModifiers, Mods(flags));
        peer->handleMouseEvent(mouse, peer->globalToLocal(global), Mods(flags), 1.f, 0.f, mouseTime += waitMs);
    }

    bool dispatchInput(const Window &window, const std::string &method, const Json &params, Json &data) {
        auto &component = *window.component;
        auto *peer = component.getPeer();
        if (!peer)
            throw std::runtime_error("Window has no peer");
        const juce::Component::SafePointer<juce::Component> safeWindow(&component);
        const auto sendPointer = [&](Point point, int buttons, juce::int64 waitMs) {
            if (!safeWindow)
                throw std::runtime_error("Window closed during pointer input");
            pointer(window, point, buttons, waitMs);
        };
        const auto flags = modifiers(params);
        const juce::ScopedValueSetter<Mods> active(Mods::currentModifiers, Mods(flags));
        if (method == "ui.click") {
            if (dragWindow)
                throw std::runtime_error("Finish the pointer drag first");
            const auto at = pointFrom(window, params);
            const auto count = params.value("count", 1);
            if (count < 1 || count > 3)
                throw std::runtime_error("Click count must be between 1 and 3");
            const auto down = flags | button(params);
            sendPointer(at, flags, juce::MouseEvent::getDoubleClickTimeout() + 1);
            for (int clickIndex = 0; clickIndex < count; ++clickIndex) {
                sendPointer(at, down, 20);
                sendPointer(at, flags, 20);
            }
        } else if (method == "ui.drag") {
            const auto phase = params.value("phase", std::string("complete"));
            const bool starts = phase == "begin" || phase == "complete";
            const bool ends = phase == "end" || phase == "complete";
            if (!starts && !ends && phase != "move")
                throw std::runtime_error("Unknown drag phase");
            if (starts ? static_cast<bool>(dragWindow) : dragWindow.getComponent() != &component)
                throw std::runtime_error("Drag phase does not match the active pointer");
            const auto from = starts ? pointFrom(window, params.at("from")) : dragPoint;
            const auto to = params.contains("to") ? pointFrom(window, params.at("to")) : from;
            const auto steps = params.value("steps", phase == "complete" ? 8 : 1);
            if (steps < 1 || steps > maxSteps)
                throw std::runtime_error("Drag step cap exceeded");
            if (starts) {
                dragWindow = &component;
                dragFlags = flags | button(params);
                sendPointer(from, flags, juce::MouseEvent::getDoubleClickTimeout() + 1);
                sendPointer(from, dragFlags, 20);
            }
            for (int step = 1; step <= steps; ++step) {
                const auto at = from.toFloat() + (to - from).toFloat() * (static_cast<float>(step) / static_cast<float>(steps));
                sendPointer(at.roundToInt(), dragFlags, 16);
            }
            dragPoint = to;
            if (ends) {
                dragWindow = nullptr;
                sendPointer(to, flags, 16);
            }
        } else if (method == "ui.move") {
            if (dragWindow)
                throw std::runtime_error("Use the move drag phase while the button is held");
            sendPointer(pointFrom(window, params), flags, 16);
        } else if (method == "ui.scroll" || method == "ui.magnify") {
            const auto global = component.localPointToGlobal(pointFrom(window, params)).toFloat();
            const auto position = peer->globalToLocal(global);
            if (method == "ui.scroll") {
                const auto dx = params.value("dx", 0.f);
                const auto dy = params.value("dy", 0.f);
                if (!std::isfinite(dx) || !std::isfinite(dy) || std::abs(dx) > 8 || std::abs(dy) > 8)
                    throw std::runtime_error("Invalid wheel delta");
                peer->handleMouseWheel(mouse, position, mouseTime += 16, {dx, dy, false, true, false});
            } else {
                const auto scale = params.at("scale").get<float>();
                if (!std::isfinite(scale) || scale < 0.1f || scale > 10.f)
                    throw std::runtime_error("Invalid magnification");
                peer->handleMagnifyGesture(mouse, position, mouseTime += 16, scale);
            }
        } else if (method == "ui.drop") {
            juce::ComponentPeer::DragInfo drop;
            drop.position = peer->globalToLocal(component.localPointToGlobal(pointFrom(window, params)));
            if (const auto paths = params.find("files"); paths != params.end()) {
                if (!paths->is_array() || paths->size() > maxSteps)
                    throw std::runtime_error("Drop file cap exceeded");
                for (const auto &path : *paths)
                    drop.files.add(juce::String(path.get<std::string>()));
            } else {
                drop.text = juce::String(params.at("text").get<std::string>());
            }
            if (drop.isEmpty() || !peer->handleDragMove(drop) || !peer->handleDragDrop(drop))
                throw std::runtime_error("No drop target accepted the input");
        } else if (method == "ui.key") {
            const auto code = keyCode(params);
            const auto holdMs = params.value("holdMs", 0);
            if (holdMs < 0 || holdMs > 5000)
                throw std::runtime_error("Key hold cap exceeded");
            auto *root = window.root;
            RestoreInputClock original{root, root ? root->input : InputClock{}};
            auto releaseTime = original.saved.ms();
            bool down = true;
            if (root) {
                root->input.now = [&releaseTime] { return releaseTime; };
                root->input.keyDown = [&down, code, &original](int candidate) {
                    return (candidate == code && down) ||
                           (original.saved.keyDown && original.saved.keyDown(candidate));
                };
            }
            const auto usedDown = peer->handleKeyUpOrDown(true);
            const auto textCharacter = code >= 32 && code < 127 ? static_cast<juce::juce_wchar>(code) : 0;
            const auto usedPress = safeWindow && safeWindow->getPeer() == peer &&
                                   peer->handleKeyPress(juce::KeyPress(code, Mods(flags), textCharacter));
            if (hold && holdMs > 0)
                hold(holdMs);
            down = false;
            releaseTime += holdMs;
            const auto usedUp = safeWindow && safeWindow->getPeer() == peer && peer->handleKeyUpOrDown(false);
            data["handled"] = usedDown || usedPress || usedUp;
        } else if (method == "ui.text") {
            const auto text = juce::String(params.at("text").get<std::string>());
            if (text.length() > maxSteps || !peer->findCurrentTextInputTarget())
                throw std::runtime_error("Text needs a focused editor and must fit the step cap");
            bool handled = true;
            for (auto ch : text) {
                if (!safeWindow || safeWindow->getPeer() != peer)
                    throw std::runtime_error("Window closed while typing");
                handled = peer->handleKeyPress(juce::KeyPress(static_cast<int>(ch), {}, ch)) && handled;
            }
            data["handled"] = handled;
        } else {
            return false;
        }
        return true;
    }

    static Window select(const std::vector<Window> &open, const Json &params) {
        if (open.empty())
            throw std::runtime_error("No windows are open");
        const auto id = params.value("window", open.front().id);
        const auto it = std::find_if(open.begin(), open.end(), [&id](const Window &window) { return window.id == id; });
        if (it == open.end())
            throw std::runtime_error("Unknown window: " + id);
        return *it;
    }

    void apply(const std::string &method, const Json &params, Json &data) {
        if (method == "ui.windows" || method == "ui.elements" || method == "ui.inspect" ||
            method == "ui.lint" || method == "ui.screenshot" || method == "ui.frames" ||
            method == "ui.arrangement.hit" || method == "ui.arrangement.locate" ||
            method == "ui.browser.locate" || method == "ui.mixer.locate" || method == "ui.notes.locate")
            return;

        const auto window = select(windows(), params);
        if (method == "ui.focus") {
            auto &target = findElement(window, params);
            target.grabKeyboardFocus();
            data["focused"] = target.hasKeyboardFocus(true);
        } else if (method == "ui.invoke") {
            auto &target = findElement(window, params);
            auto *access = target.getAccessibilityHandler();
            if (!target.isShowing() || !target.isEnabled())
                throw std::runtime_error("Element has no available accessibility action");
            const auto action = params.value("action", std::string("press"));
            using Action = juce::AccessibilityActionType;
            auto actionType = Action::press;
            if (action == "toggle") actionType = Action::toggle;
            else if (action == "showMenu") actionType = Action::showMenu;
            else if (action != "press") throw std::runtime_error("Unknown accessibility action");
            if (access && access->getActions().invoke(actionType)) {
                data["handled"] = true;
            } else if (dynamic_cast<juce::Button *>(&target) || dynamic_cast<juce::ComboBox *>(&target)) {
                auto click = params;
                if (actionType == Action::showMenu)
                    click["button"] = "right";
                data["handled"] = dispatchInput(window, "ui.click", click, data);
            } else {
                data["handled"] = false;
            }
        } else if (method == "ui.command") {
            if (!window.root)
                throw std::runtime_error("This window has no command target");
            data["handled"] = window.root->command(params.at("command").get<int>());
        } else if (!dispatchInput(window, method, params, data)) {
            throw std::runtime_error("Unknown UI method: " + method);
        }
    }

    void read(const std::string &method, const Json &params, Result &result) {
        if (method == "ui.frames") {
            result.data["frame"] = frameNumber;
            Json dirty = Json::array();
            for (const auto &window : windows())
                if (auto *peer = dynamic_cast<UiHeadlessPeer *>(window.component->getPeer()))
                    for (const auto &area : peer->takeDirty())
                        dirty.push_back({{"window", window.id}, {"bounds", rect(area)}});
            result.data["dirty"] = std::move(dirty);
        } else if (method == "ui.windows") {
            result.data["windows"] = Json::array();
            for (const auto &window : windows())
                result.data["windows"].push_back({{"id", window.id}, {"title", titleOf(*window.component)},
                    {"bounds", rect(window.component->getBounds())}, {"visible", window.component->isShowing()}});
        } else if (method == "ui.elements" || method == "ui.inspect" || method == "ui.lint" ||
                   method == "ui.screenshot" || method == "ui.arrangement.hit" || method == "ui.arrangement.locate" ||
                   method == "ui.browser.locate" || method == "ui.mixer.locate" || method == "ui.notes.locate") {
            const auto window = select(windows(), params);
            if (method == "ui.inspect") {
                if (params.contains("target") || params.contains("title")) {
                    auto &selected = findElement(window, params);
                    for (const auto &element : elements(window))
                        if (element.component == &selected) {
                            result.data = describe(window, element);
                            break;
                        }
                } else {
                    result.data = windowState(window.root);
                }
            } else if (method == "ui.elements") {
                result.data["elements"] = Json::array();
                for (const auto &element : elements(window))
                    result.data["elements"].push_back(describe(window, element));
            } else if (method == "ui.lint") {
                result.data["issues"] = lint(window, elements(window));
            } else if (method == "ui.screenshot") {
                result.image = window.component->createComponentSnapshot(window.component->getLocalBounds(),
                                                                        true, 1.f, juce::SoftwareImageType{});
                if (!result.image.isValid())
                    throw std::runtime_error("Window has no capturable area");
                result.data["width"] = result.image.getWidth();
                result.data["height"] = result.image.getHeight();
                result.data["uncaptured"] = Json::array();
                for (const auto &element : elements(window))
                    if (auto *peer = element.component->getPeer();
                        element.component->getProperties().contains("ui.nativeContent") ||
                        (peer && peer != window.component->getPeer() && peer->getNativeHandle()))
                        result.data["uncaptured"].push_back(element.id);
            } else if (method.starts_with("ui.arrangement.")) {
                result.data = arrangement(window, method, params);
            } else {
                result.data = locate(window, method, params);
            }
        }
        result.data["frame"] = frameNumber;
    }
};

UiControl::UiControl(Windows windows, Frame frame, Hold hold) : state_(std::make_shared<State>()) {
    state_->windows = std::move(windows);
    state_->frame = std::move(frame);
    state_->hold = std::move(hold);
}

UiControl::~UiControl() = default;

bool UiControl::request(std::string method, Json params, Reply reply, Wanted wanted) {
    jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
    if (state_->pending || !reply)
        return false;
    state_->pending = true;
    const std::weak_ptr<State> weak = state_;
    const auto queued = juce::MessageManager::callAsync(
        [weak, method = std::move(method), params = std::move(params),
         reply = std::move(reply), wanted = std::move(wanted)]() mutable {
            const auto state = weak.lock();
            if (!state)
                return;
            if (wanted && !wanted()) {
                state->pending = false;
                return;
            }
            Result result;
            int frames = 1;
            try {
                if (!params.is_object())
                    throw std::runtime_error("Expected a UI parameter object");
                if (method == "ui.frames") {
                    frames = params.value("count", 1);
                    if (frames < 1 || frames > maxSteps)
                        throw std::runtime_error("Frame step cap exceeded");
                }
                state->apply(method, params, result.data);
            } catch (const std::exception &error) {
                frames = 1;
                result.data = {{"error", error.what()}};
            }
            // JUCE posts filesDropped and asynchronous button listeners. They run
            // before this continuation draws the frame and reports the new state.
            if (!juce::MessageManager::callAsync(
                    [weak, method = std::move(method), params = std::move(params), frames,
                     result = std::move(result), reply = std::move(reply), wanted = std::move(wanted)]() mutable {
                        const auto finishing = weak.lock();
                        if (!finishing)
                            return;
                        finishing->pending = false;
                        try {
                            for (int frameIndex = 0; frameIndex < frames; ++frameIndex)
                                finishing->drawFrame();
                            if (!result.data.contains("error"))
                                finishing->read(method, params, result);
                        } catch (const std::exception &error) {
                            result = {{{"error", error.what()}}, {}};
                        }
                        if (!wanted || wanted())
                            reply(std::move(result.data), std::move(result.image));
                    }))
                state->pending = false;
        });
    if (!queued)
        state_->pending = false;
    return queued;
}
} // namespace adi::ui

// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_arrangement.hpp"
#include "adi/ui/time_ruler.hpp"
#include "adi/automation_shapes.hpp"
#include "adi/automation_splice_store.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_image.hpp"
#include "adi/clip_volume.hpp"
#include "adi/history.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/ui/automation_override.hpp"
#include "adi/engine/audio_recording.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/clip_fade.hpp"
#include "adi/engine/curves.hpp"
#include "adi/ui/clip_edits.hpp"
#include "adi/ui/fade_edits.hpp"
#include "adi/edit_plan.hpp"
#include "adi/edit_time.hpp"
#include "adi/row_ids.hpp"
#include "adi/take_lane_ops.hpp"
#include "adi/ui/meter_edits.hpp"
#include "adi/ui/meters.hpp"
#include "adi/ui/midi_tracks.hpp"
#include "adi/ui/range_edits.hpp"
#include "adi/ui/recording_edits.hpp"
#include "adi/warp_commands.hpp"
#include "ui_browser.hpp"
#include "ui_computer_midi_keys.hpp"
#include "ui_controls.hpp"
#include "ui_decimal.hpp"
#include "ui_shell.hpp"
#include "ui_time_navigation.hpp"
#include "ui_value_entry.hpp"
#include <array>
#include <ranges>
#include <cmath>
#include <iterator>
#include <algorithm>
#include <numeric>
#include <limits>
#include <map>
#include <span>
#include <string_view>
namespace adi::ui {
namespace {
#if JUCE_MAC
constexpr auto clipCopyModifier = juce::ModifierKeys::altModifier;
#else
constexpr auto clipCopyModifier = juce::ModifierKeys::ctrlModifier;
#endif
juce::Rectangle<float> clipVolumeCurveButtonBounds(float left, float right, float top, bool problem) {
    constexpr float width = 13.f;
    const float edge = right - ArrangementCanvas::kClipEdge - 1.f - (problem ? kPlaybackProblemMarkSize : 0.f);
    if (edge - left < width + ArrangementCanvas::kClipEdge)
        return {};
    return {edge - width, top + 1.f, width, ArrangementCanvas::kClipBarHeight - 2.f};
}

void paintClipVolumeCurveButton(juce::Graphics &g, juce::Rectangle<float> bounds, bool shown, bool edited) {
    g.setColour(shown ? look::handleChosen : look::ink.withAlpha(.14f));
    g.fillRoundedRectangle(bounds, 1.5f);
    g.setColour(look::ink);
    const float x = bounds.getX() + 3.f, y = bounds.getY() + 3.f;
    juce::Path glyph;
    glyph.startNewSubPath(x, y + 2.f);
    glyph.lineTo(x + 3.f, y);
    glyph.lineTo(x + 6.f, y + 2.f);
    g.strokePath(glyph, juce::PathStrokeType(1.f));
    if (edited)
        g.fillEllipse(bounds.getRight() - 3.f, bounds.getY() + 1.f, 2.f, 2.f);
}

void paintLoopTurn(juce::Graphics &g, int x, float top, float bottom, bool muted) {
    g.setColour(look::ink.withAlpha(muted ? .22f : .47f));
    g.drawVerticalLine(x, top, bottom);
}
const juce::MouseCursor &arrangementZoomCursor() {
    static const juce::MouseCursor cursor = [] {
        constexpr int size = 18, scale = 2;
        juce::Image image(juce::Image::ARGB, size * scale, size * scale, true, juce::SoftwareImageType{});
        {
            juce::Graphics g(image);
            g.addTransform(juce::AffineTransform::scale(static_cast<float>(scale)));
            const juce::Rectangle<float> lens{2.f, 2.f, 10.f, 10.f};
            const juce::Line<float> handle{11.f, 11.f, 15.5f, 15.5f};
            g.setColour(juce::Colours::white);
            g.drawEllipse(lens, 3.5f);
            g.drawLine(handle, 4.f);
            g.setColour(juce::Colours::black);
            g.drawEllipse(lens, 1.5f);
            g.drawLine(handle, 2.f);
        }
        return juce::MouseCursor(image, 7, 7, static_cast<float>(scale));
    }();
    return cursor;
}
class ColourChooser final : public juce::PopupMenu::CustomComponent {
  public:
    static constexpr int kSwatch = 14, kPitch = 17, kColumns = 14, kInset = 4;
    static constexpr int kRows = static_cast<int>(kPaletteColours) / kColumns;
    static_assert(kRows * kColumns == kPaletteColours);
    ColourChooser(std::function<void(int)> pick, std::int64_t current)
        : juce::PopupMenu::CustomComponent(false), pick_(std::move(pick)), current_(current) {}
    void getIdealSize(int &width, int &height) override {
        width = 2 * kInset + kColumns * kPitch;
        height = 2 * kInset + (kRows - 1) * kPitch + kSwatch;
    }
    void paint(juce::Graphics &g) override {
        for (int i = 0; i < kRows * kColumns; ++i) {
            const juce::Rectangle<int> r(kInset + (i % kColumns) * kPitch, kInset + (i / kColumns) * kPitch,
                                         kSwatch, kSwatch);
            g.setColour(look::paletteColour(i));
            g.fillRect(r);
            if (i == current_ || i == hover_) {
                g.setColour(i == current_ ? look::menuBack.contrasting() : look::menuBack.contrasting().withAlpha(.6f));
                g.drawRect(r.toFloat().expanded(1.5f), 1.5f);
            }
        }
    }
    void mouseMove(const juce::MouseEvent &e) override {
        if (const int at = swatchAt(e.getPosition()); at != hover_) {
            hover_ = at;
            repaint();
        }
    }
    void mouseExit(const juce::MouseEvent &) override {
        hover_ = -1;
        repaint();
    }
    void mouseUp(const juce::MouseEvent &e) override {
        if (const int at = swatchAt(e.getPosition()); at >= 0) {
            pick_(at);
            if (getParentComponent() != nullptr)
                triggerMenuItem();
        }
    }

  private:
    static int swatchAt(juce::Point<int> point) noexcept {
        const int x = point.x - kInset, y = point.y - kInset;
        if (x < 0 || y < 0 || x / kPitch >= kColumns || y / kPitch >= kRows ||
            x % kPitch >= kSwatch || y % kPitch >= kSwatch)
            return -1;
        return (y / kPitch) * kColumns + x / kPitch;
    }
    std::function<void(int)> pick_;
    std::int64_t current_;
    int hover_ = -1;
};
} // namespace
void addPalette(juce::PopupMenu &menu, std::int64_t current, std::function<void(int)> pick) {
    menu.addCustomItem(1, std::make_unique<ColourChooser>(std::move(pick), current));
}
void paintPlaybackProblemMark(juce::Graphics &g, juce::Rectangle<float> bounds) {
    g.setColour(look::error);
    g.fillRect(bounds);
    if (bounds.getWidth() < 5.f)
        return;
    g.setColour(look::error.contrasting());
    const auto centre = bounds.getCentreX();
    g.fillRect(centre - .75f, bounds.getY() + 1.5f, 1.5f, 3.5f);
    g.fillRect(centre - .75f, bounds.getY() + 6.f, 1.5f, 1.5f);
}
ArrangementOverview::ArrangementOverview(ArrangementView &v) : view(v) {
    setTitle("Overview");
    setMouseCursor(arrangementZoomCursor());
    setTooltip("The whole arrangement. Drag sideways to scroll, up or down to zoom; "
               "double-click to see all of it.");
}
namespace {
constexpr auto kAssignClipColour = "Assign Track Color to Clips";
constexpr auto kAssignGroupedClipColour = "Assign Track Color to Grouped Tracks and Clips";

struct ClipVolumeGainRange {
    float minimum = 1.f, maximum = 1.f;

    media::PeakBin scale(media::PeakBin peak) const {
        return {peak.minimum * (peak.minimum < 0.f ? maximum : minimum),
                peak.maximum * (peak.maximum > 0.f ? maximum : minimum)};
    }
};

ClipVolumeGainRange clipVolumeGainRange(std::span<const clip_volume::Point> curve, ClipSourceMap::FrameSpan frames) {
    if (curve.empty() || frames.to <= frames.from)
        return {};
    const double last = std::nextafter(frames.to, frames.from);
    const double firstDb = clip_volume::decibels(curve, frames.from), lastDb = clip_volume::decibels(curve, last);
    double lowDb = std::min(firstDb, lastDb), highDb = std::max(firstDb, lastDb);
    auto point = std::upper_bound(curve.begin(), curve.end(), frames.from,
                                  [](double frame, const clip_volume::Point &p) { return frame < p.sourceFrame; });
    // A segment is monotone. The bounds come from its two ends or any interior knots.
    for (; point != curve.end() && point->sourceFrame < last; ++point) {
        lowDb = std::min(lowDb, point->db);
        highDb = std::max(highDb, point->db);
    }
    const auto amplitude = [](double db) { return db <= clip_volume::kMinDb ? 0.f : static_cast<float>(std::pow(10., db / 20.)); };
    return {amplitude(lowDb), amplitude(highDb)};
}

void paintPeakColumn(juce::Graphics &g, int x, std::uint32_t channel, float top, float band, media::PeakBin peak, float gain) {
    const float mid = top + band * (static_cast<float>(channel) + .5f), half = band * .5f;
    const float y0 = mid - std::clamp(peak.maximum * gain, -1.f, 1.f) * half,
                y1 = mid - std::clamp(peak.minimum * gain, -1.f, 1.f) * half;
    g.fillRect(static_cast<float>(x), y0, 1.f, std::max(1.f, y1 - y0));
}

template <typename Peaks, typename FrameAt>
void paintPeakColumns(juce::Graphics &g, const Peaks &peaks, int from, int to, float top, float bottom,
                      std::uint32_t sourceChannels, std::span<const std::uint32_t> channelMap, FrameAt frameAt,
                      double sourceEnd = std::numeric_limits<double>::infinity(), float gain = 1.f) {
    const auto channels = channelMap.empty() ? sourceChannels : static_cast<std::uint32_t>(channelMap.size());
    if (channels == 0 || bottom - top < 4.f)
        return;
    const float band = (bottom - top) / static_cast<float>(channels);
    for (int x = from; x < to; ++x) {
        const auto frame = frameAt(x);
        if (!frame || *frame >= sourceEnd)
            continue;
        const double end = frameAt(x + 1).value_or(*frame + 1.);
        for (std::uint32_t ch = 0; ch < channels; ++ch) {
            const auto source = channelMap.empty() ? ch : channelMap[ch];
            const auto peak = peakSpan(peaks, std::min(*frame, end), std::min(sourceEnd, std::max(*frame + 1., end)),
                                       source);
            if (peak)
                paintPeakColumn(g, x, ch, top, band, *peak, gain);
        }
    }
}

// Keep long offscreen spans inside the renderer's pixel range. An outline or a
// handle can extend past the viewport so its clipped edge stays offscreen.
std::pair<float, float> visibleTimeSpan(const ArrangementGeometry &geometry, std::int64_t start,
                                       std::int64_t end, int width, double margin = 0.) noexcept {
    const auto x = [&](std::int64_t tick) {
        return static_cast<float>(std::clamp(geometry.x(tick), -margin, width + margin));
    };
    return {x(start), x(end)};
}

// Live's lanes alternate shades every sixteen grid steps. Bar lines have more contrast
// than beat lines against the underlying lane in both selected and unselected tracks.
void paintLanes(juce::Graphics &g, const ArrangementGeometry &geo, int width, int top, int height,
                bool selected) {
    // The shading follows the plain step, so triplets keep it on the bars.
    const double grid = geo.gridQuarters();
    const double group = geo.plainGridQuarters() * 16;
    const bool metered = geo.metered();
    const auto shade = [selected](bool alternate) {
        return selected ? (alternate ? look::laneSelectedAlt : look::laneSelected)
                        : (alternate ? look::laneAlt : look::lane);
    };
    for (double q = std::floor(geo.left / group) * group; q < geo.left + width / geo.scale; q += group) {
        const bool alt = static_cast<std::int64_t>(std::llround(q / group)) % 2 != 0;
        const double x = (q - geo.left) * geo.scale;
        const double left = std::max(0., x), right = std::min(static_cast<double>(width), x + group * geo.scale);
        const auto lane = shade(alt);
        g.setColour(lane);
        g.fillRect(static_cast<float>(left), static_cast<float>(top), static_cast<float>(right - left),
                   static_cast<float>(height));
        if (metered)
            continue;
        const auto barInk = lane.darker(.66f), beatInk = lane.darker(.33f);
        for (double line = q; line < q + group && line < geo.left + width / geo.scale; line += grid)
            if (line >= geo.left) {
                const bool bar = std::llround(line * textproj::kPPQ) % textproj::kWhole == 0;
                g.setColour(bar ? barInk : beatInk);
                g.fillRect(static_cast<int>((line - geo.left) * geo.scale), top, 1, height);
            }
    }
    if (metered)
        geo.forEachGridLine(geo.tick(0.), geo.tick(static_cast<double>(width)), [&](std::int64_t line) {
            const double q = static_cast<double>(line) / textproj::kPPQ;
            const bool alt = static_cast<std::int64_t>(std::floor(q / group)) % 2 != 0;
            const bool bar = geo.barHolding(line).start == line;
            g.setColour(shade(alt).darker(bar ? .66f : .33f));
            g.fillRect(static_cast<int>(geo.x(line)), top, 1, height);
        });
}
} // namespace
std::int64_t ArrangementOverview::span() const noexcept {
    const auto &g = view.geometry;
    const auto visibleEnd = g.tick(static_cast<double>(view.canvas.getWidth()));
    return std::max<std::int64_t>({g.end(view.reader()), visibleEnd, textproj::kPPQ});
}
juce::Rectangle<float> ArrangementOverview::outline() const noexcept {
    const auto &g = view.geometry;
    const double total = static_cast<double>(span()), w = getWidth();
    const double from = g.left * textproj::kPPQ;
    const double to = static_cast<double>(g.tick(static_cast<double>(view.canvas.getWidth())));
    return {static_cast<float>(from / total * w), 0.f,
            static_cast<float>(std::max(2., (to - from) / total * w)),
            static_cast<float>(getHeight())};
}
void ArrangementOverview::paint(juce::Graphics &g) {
    // Live's Overview: a grey line per track on the dark band, its clips in the
    // clip's colour, and a black outline around what is on screen.
    g.fillAll(look::band);
    const auto rows = view.geometry.rows(view.reader());
    const double total = static_cast<double>(span()), w = getWidth();
    // The tracks the lanes show, in their order.
    std::size_t shown = 0;
    for (const auto r : rows)
        if (view.geometry.shown(r.track->id))
            ++shown;
    const float row = std::max(2.f, static_cast<float>(getHeight() - 4) /
                                        static_cast<float>(std::max<std::size_t>(4, shown)));
    float y = 2;
    for (const auto r : rows) {
        if (!view.geometry.shown(r.track->id))
            continue;
        const float line = std::max(1.f, row - 1);
        g.setColour(look::panel);
        g.fillRect(0.f, y, static_cast<float>(w), line);
        const auto trackColour = view.colourFor(r.position);
        for (const auto &c : r.track->clips) {
            const auto colour = c->color ? look::paletteColour(*c->color) : trackColour;
            g.setColour(r.track->muted || c->muted ? look::mutedClip : colour);
            g.fillRect(static_cast<float>(static_cast<double>(c->posTicks) / total * w), y,
                       std::max(1.f, static_cast<float>(static_cast<double>(c->lengthTicks) / total * w)),
                       line);
        }
        y += row;
    }
    g.setColour(look::overviewFrame);
    g.drawRect(outline(), look::heavyLine);
}
void ArrangementOverview::mouseDown(const juce::MouseEvent &e) {
    view.dismissInlineEditors();
    last = e.position;
    pressMoved_ = false;
}
void ArrangementOverview::mouseDrag(const juce::MouseEvent &e) {
    // Nothing pans or zooms until the pointer has really moved: a slip on a double-click's first click does not.
    pressMoved_ = pressMoved_ || movedPastSlop(e);
    if (!pressMoved_)
        return;
    const auto d = e.position - last;
    last = e.position;
    view.followPaused = true; // a sideways scroll
    // Sideways moves the outline: the overview's pixels are the whole span's.
    const double quarters = d.x * static_cast<double>(span()) / textproj::kPPQ /
                            std::max(1, getWidth());
    view.geometry.pan(quarters * view.geometry.scale);
    // Vertically zooms around what is in the middle of the screen.
    view.geometry.zoom(std::exp(-d.y * .02), view.canvas.getWidth() / 2.);
    view.changed(ArrangementView::Persist::OnRelease);
}
void ArrangementOverview::mouseUp(const juce::MouseEvent &e) {
    if (e.position != last)
        mouseDrag(e);
    if (std::exchange(pressMoved_, false))
        view.root.flushPersist();
}
void ArrangementOverview::mouseDoubleClick(const juce::MouseEvent &) { view.fit(false); }
void ArrangementOverview::mouseMagnify(const juce::MouseEvent &e, float factor) {
    // The root places the Overview beside the Arrangement rather than inside it.
    view.mouseMagnify(e, factor);
}
void ArrangementOverview::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    view.mouseWheelMove(e, w);
}
ScrubArea::ScrubArea(ArrangementView &v) : view(v) {
    setTitle("Scrub area");
    setTooltip("Click to play from that point. Click a time signature marker to select it; "
               "right-click for Insert Time Signature Change.");
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    addChildComponent(editor);
    editor.setTitle("Time signature");
    editor.setJustification(juce::Justification::centredLeft);
    editor.onCommit = [this] {
        if (locatorEditing_ != 0) {
            const auto id = locatorEditing_;
            const auto text = editor.getText().toStdString();
            if (editingInfo_ ? view.root.setLocatorInfo(id, text) : view.root.renameLocator(id, text))
                endMeterEdit();
            else if (editor.isShowing())
                editor.selectAll();
            return;
        }
        if (editing_ < 0)
            return;
        const auto pos = editing_;
        const auto text = editor.getText().toStdString();
        // A value refused keeps the field open to type again; the Status Bar says why.
        if (inserting_ ? view.root.insertMeter(pos, text) : view.root.editMeter(pos, text))
            endMeterEdit();
        else if (editor.isShowing())
            editor.selectAll();
    };
    editor.onCancel = [this] { endMeterEdit(); };
    editor.onFocusLost = [this] {
        const auto id = std::exchange(locatorEditing_, 0);
        const bool info = editingInfo_;
        const bool open = id != 0 || editing_ >= 0 || editor.isVisible();
        editing_ = -1;
        editor.setVisible(false);
        if (id != 0) {
            const auto text = editor.getText().toStdString();
            if (info)
                view.root.setLocatorInfo(id, text);
            else
                view.root.renameLocator(id, text);
        }
        if (open)
            repaint();
    };
}
juce::Rectangle<float> ScrubArea::markerBox(const textproj::Meter &m) const {
    const auto text = juce::String(m.numerator) + "/" + juce::String(m.denominator);
    const float x = static_cast<float>(view.geometry.x(m.start_ticks));
    const float w = 18.f + juce::GlyphArrangement::getStringWidth(look::font(look::fontBody), text);
    return {x, kBraceHeight, w, 15.f}; // under the loop brace
}
juce::Rectangle<float> ScrubArea::locatorBox(const Locator &l) const {
    constexpr float kMaxLocatorWidth = 220.f;
    const float x = static_cast<float>(view.geometry.x(l.pos));
    const float w = std::min(kMaxLocatorWidth,
                             18.f + juce::GlyphArrangement::getStringWidth(look::font(look::fontBody),
                                                                           juce::String::fromUTF8(l.name.c_str())));
    return {x, kBraceHeight, w, 15.f};
}
std::int64_t ScrubArea::locatorAt(float x) const {
    const auto *snapshot = view.reader().get();
    if (snapshot == nullptr)
        return 0;
    const auto locators = locatorsOf(*snapshot);
    // The later one is drawn over the earlier where two touch.
    for (auto it = locators.rbegin(); it != locators.rend(); ++it)
        if (const auto box = locatorBox(*it); x >= box.getX() && x < box.getRight())
            return it->id;
    return 0;
}
bool ScrubArea::beginLocatorEdit(std::int64_t id, bool info) {
    const auto *snapshot = view.reader().get();
    const auto locators = snapshot != nullptr ? locatorsOf(*snapshot) : std::vector<Locator>{};
    const auto *l = locatorById(locators, id);
    if (l == nullptr)
        return false;
    if (const auto x = view.geometry.x(l->pos); x < 0 || x > getWidth() - 120) {
        view.geometry.left = std::max(0., static_cast<double>(l->pos) / textproj::kPPQ -
                                              static_cast<double>(getWidth()) / 4. / std::max(view.geometry.scale, 1.));
        view.changed();
    }
    editing_ = -1;
    locatorEditing_ = id;
    editingInfo_ = info;
    const int x = std::clamp(static_cast<int>(view.geometry.x(l->pos)) + 12, 0, std::max(0, getWidth() - 120));
    editor.setTitle(info ? "Locator info text" : "Locator name");
    editor.setBounds(x, 2, 120, std::max(0, getHeight() - 4));
    editor.setText(juce::String::fromUTF8((info ? l->note : l->name).c_str()), false);
    editor.setVisible(true);
    editor.selectAll();
    if (editor.isShowing())
        focusIfShowing(editor);
    repaint();
    return true;
}
std::int64_t ScrubArea::markerAt(float x) const {
    const auto &meters = view.reader().meters();
    // The later one is drawn over the earlier where two touch.
    for (std::size_t i = meters.size(); i-- > 1;)
        if (const auto box = markerBox(meters[i]); x >= box.getX() && x < box.getRight())
            return meters[i].start_ticks;
    return -1;
}
juce::Rectangle<float> ScrubArea::braceBox(LoopRange r) const {
    constexpr double margin = kBraceHeight + kBraceEdge + 2.;
    const auto [left, right] = visibleTimeSpan(view.geometry, r.start, r.end, getWidth(), margin);
    return {left, 0.f, std::max(2.f, right - left), kBraceHeight};
}
ScrubArea::BracePart ScrubArea::bracePart(juce::Point<float> at) const {
    if (at.y < 0 || at.y >= kBraceHeight)
        return BracePart::None;
    const auto box = braceBox(loopOf(view.reader().transport()));
    // An edge within kBraceEdge of the mouse, the nearer one where a short brace puts both there.
    const float toStart = std::abs(at.x - box.getX()), toEnd = std::abs(at.x - box.getRight());
    if (std::min(toStart, toEnd) <= kBraceEdge)
        return toStart < toEnd ? BracePart::Start : BracePart::End;
    return at.x > box.getX() && at.x < box.getRight() ? BracePart::Bar : BracePart::None;
}
void ScrubArea::paint(juce::Graphics &g) {
    // Live's locator band: the lanes' grey and grid, where the loop brace and the
    // locators sit.
    paintLanes(g, view.geometry, getWidth(), 0, getHeight(), false);
    // A marker at each change of time signature (Live 12 manual 6.4.1, its figure): a grey box
    // with a dark edge, a notch at its top left, the signature in it. The first signature is the
    // control bar's and has none. The selected one is lit (its colour to be measured on Live).
    const auto &meters = view.reader().meters();
    // Live's fragmentary bars (manual 6.5, its figure): a crosshatched band in the markers' row, from
    // the bar line before a change placed too early to the change.
    forEachFragmentaryBar(meters, [&](std::int64_t start, std::int64_t end) {
        constexpr float bandHeight = 15.f;
        constexpr double hatchSpacing = 6.;
        const auto [left, right] = visibleTimeSpan(view.geometry, start, end, getWidth(), 2.);
        if (right <= 0.f || left >= static_cast<float>(getWidth()))
            return;
        const juce::Rectangle<float> band(left, kBraceHeight, right - left, bandHeight);
        g.setColour(look::loopBand);
        g.fillRect(band);
        {
            juce::Graphics::ScopedSaveState clip(g);
            g.reduceClipRegion(band.getSmallestIntegerContainer());
            g.setColour(look::gridLine);
            const double origin = view.geometry.x(start) - bandHeight;
            const double visibleStart = -bandHeight;
            const double first = origin >= visibleStart ? origin :
                visibleStart - std::fmod(visibleStart - origin, hatchSpacing);
            for (double x = first; x < right; x += hatchSpacing)
                g.drawLine(static_cast<float>(x), band.getBottom(), static_cast<float>(x + bandHeight), band.getY(), 1.5f);
        }
        g.setColour(look::separator);
        g.drawRect(band, 1.5f);
    });
    // Live's loop brace (manual 6.6, its figure): a bar along the band's top over the loop, with a
    // light triangle at each end pointing in; dark while the loop is on, light while it is off. Its
    // colours and the selected brace's outline are ADI's until they are measured on Live 11.
    {
        const auto &t = view.reader().transport();
        const auto range = braceMoving().value_or(loopOf(t));
        if (const auto box = braceBox(range); box.getRight() >= 0 && box.getX() <= static_cast<float>(getWidth())) {
            g.setColour(t.loopEnabled ? look::loopOn : look::loopOff);
            g.fillRect(box);
            juce::Path ends;
            const float h = box.getHeight(), mid = box.getCentreY();
            ends.addTriangle(box.getX() + 1.f, box.getY() + 1.f, box.getX() + 1.f, box.getBottom() - 1.f,
                             box.getX() + h - 1.f, mid);
            ends.addTriangle(box.getRight() - 1.f, box.getY() + 1.f, box.getRight() - 1.f, box.getBottom() - 1.f,
                             box.getRight() - h + 1.f, mid);
            g.setColour(look::markerText);
            g.fillPath(ends);
            if (view.loopSelected) {
                g.setColour(look::selection);
                g.drawRect(box, 1.5f);
            }
        }
    }
    g.setFont(look::font(look::fontBody));
    for (std::size_t i = 1; i < meters.size(); ++i) {
        auto m = meters[i];
        if (m.start_ticks == dragged_ && movingTo_ >= 0)
            m.start_ticks = movingTo_; // drawn where the drag would put it
        const auto box = markerBox(m);
        if (box.getRight() < 0 || box.getX() > static_cast<float>(getWidth()))
            continue;
        const float x = box.getX();
        g.setColour(meters[i].start_ticks == view.selectedMeter ? look::selection : look::marker);
        g.fillRect(box);
        g.setColour(look::separator);
        g.drawRect(box, 1.5f);
        juce::Path notch;
        notch.addTriangle(x + 2.f, box.getBottom() - 3.f, x + 2.f, box.getY() + 2.f, x + 10.f, box.getY() + 2.f);
        g.setColour(look::markerText);
        g.fillPath(notch);
        g.setColour(look::text);
        g.drawText(juce::String(meterText(m)), box.withTrimmedLeft(12.f), juce::Justification::centredLeft, false);
    }
    // Live's locators (manual 6.4, its figures): a light box with a dark edge from each, a triangle
    // pointing right at its start, its name after it; the selected one lit. Its colours are ADI's
    // until measured on Live 11.
    if (const auto *snapshot = view.reader().get())
        for (auto l : locatorsOf(*snapshot)) {
            if (l.id == locatorDragged_ && locatorTo_ >= 0)
                l.pos = locatorTo_; // drawn where the drag would put it
            const auto box = locatorBox(l);
            if (box.getRight() < 0 || box.getX() > static_cast<float>(getWidth()))
                continue;
            // The selected one is lit in the selection's colour, whatever colour it has of its own.
            const bool lit = l.id == view.selectedLocator;
            g.setColour(lit ? look::selection : l.colour ? look::paletteColour(*l.colour) : look::marker);
            g.fillRect(box);
            g.setColour(look::separator);
            g.drawRect(box, 1.5f);
            juce::Path mark;
            mark.addTriangle(box.getX() + 2.f, box.getY() + 2.f, box.getX() + 2.f, box.getBottom() - 2.f,
                             box.getX() + 10.f, box.getCentreY());
            g.setColour(look::markerText);
            g.fillPath(mark);
            g.setColour(look::separator);
            g.strokePath(mark, juce::PathStrokeType(1.f));
            g.setColour(look::text);
            g.drawText(juce::String::fromUTF8(l.name.c_str()), box.withTrimmedLeft(13.f).withTrimmedRight(3.f),
                       juce::Justification::centredLeft, true);
        }
}
void ScrubArea::mouseEnter(const juce::MouseEvent &e) { mouseMove(e); }
void ScrubArea::mouseMove(const juce::MouseEvent &e) {
    const auto part = bracePart(e.position);
    const bool resizes = part == BracePart::Start || part == BracePart::End;
    setMouseCursor(resizes ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::PointingHandCursor);
}
void ScrubArea::mouseExit(const juce::MouseEvent &) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
void ScrubArea::mouseDown(const juce::MouseEvent &e) {
    view.dismissInlineEditors();
    pressMoved_ = false;
    lastDragX_ = e.position.x;
    view.canvas.clearAutomationSelection();
    // The loop brace pressed is selected, and the material in the loop with it (manual 6.6: "Clicking
    // on the loop brace is a shortcut for executing the Edit menu's Select Loop command"); it plays
    // nothing, and a drag moves an edge or the whole brace.
    brace_ = BracePart::None;
    if (const auto part = bracePart(e.position); part != BracePart::None) {
        if (e.mods.isPopupMenu()) {
            menu(-1, true).showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
            return;
        }
        brace_ = part;
        braceGrab_ = view.geometry.tick(e.position.x);
        braceFrom_ = braceTo_ = loopOf(view.reader().transport());
        view.selectedMeter = -1;
        view.selectedLocator = 0; // one thing selected: Delete and the arrows must not reach a locator
        view.selectLoop();
        view.loopSelected = true;
        focusIfShowing(view.canvas); // the arrows go to the lanes, which act on the brace
        beginDragAutoRepeat(ArrangementView::kAutoRepeatMs);
        repaint();
        return;
    }
    if (view.loopSelected) {
        view.loopSelected = false; // anything else pressed here lets the brace go
        repaint();
    }
    // A marker clicked is selected, and plays nothing; its menu acts on it; a drag moves it.
    const auto marker = e.position.y >= kBraceHeight ? markerAt(e.position.x) : -1;
    // A locator pressed is selected (manual 6.4): let go without a drag, it jumps there; a drag moves
    // it; its menu acts on it. A time signature marker drawn over it is pressed first.
    locatorDragged_ = 0;
    if (const auto locator = marker < 0 && e.position.y >= kBraceHeight ? locatorAt(e.position.x) : 0; locator != 0) {
        view.selectedLocator = locator;
        view.selectedMeter = -1;
        const auto *snapshot = view.reader().get();
        const auto locators = snapshot != nullptr ? locatorsOf(*snapshot) : std::vector<Locator>{};
        const auto pos = locatorById(locators, locator) != nullptr ? locatorById(locators, locator)->pos : 0;
        if (e.mods.isPopupMenu()) {
            repaint();
            menu(view.geometry.tick(e.position.x))
                .showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
            return;
        }
        locatorDragged_ = locator;
        locatorGrab_ = view.geometry.tick(e.position.x) - pos;
        locatorTo_ = pos;
        locatorMoved_ = false;
        focusIfShowing(view.canvas); // Delete and the arrows go to the lanes, which act on it
        beginDragAutoRepeat(ArrangementView::kAutoRepeatMs);
        repaint();
        return;
    }
    if (view.selectedLocator != 0) {
        view.selectedLocator = 0; // anything else pressed here lets the locator go
        repaint();
    }
    dragged_ = e.mods.isPopupMenu() ? -1 : marker;
    movingTo_ = marker;
    grabbed_ = marker >= 0 ? view.geometry.tick(e.position.x) - marker : 0;
    if (marker >= 0 || view.selectedMeter >= 0) {
        view.selectedMeter = marker;
        if (marker >= 0) {
            // Delete and the arrows go to the lanes, which act on the marker while it is selected.
            auto &sel = view.geometry.selection;
            sel.clip = 0;
            sel.pickedClips.clear();
            focusIfShowing(view.canvas);
        }
        repaint();
    }
    if (e.mods.isPopupMenu()) {
        menu(view.geometry.tick(e.position.x))
            .showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
        return;
    }
    if (marker >= 0)
        return;
    view.followPaused = false;
    // From the point clicked; Live's global launch quantization arrives with Session
    // View's launch settings (ADR-0203 d10), so nothing is quantized yet.
    view.root.playFrom(view.geometry.tick(e.position.x));
}
bool ScrubArea::cancelDrag() {
    if (brace_ == BracePart::None && locatorDragged_ == 0 && dragged_ < 0)
        return false;
    brace_ = BracePart::None;
    locatorDragged_ = 0;
    locatorTo_ = -1;
    locatorMoved_ = false;
    dragged_ = movingTo_ = -1;
    repaint();
    return true;
}
void ScrubArea::mouseDrag(const juce::MouseEvent &e) {
    lastDragX_ = e.position.x;
    updateDrag(e, true);
}
void ScrubArea::updateDrag(const juce::MouseEvent &e, bool scroll) {
    const auto pan = [&] {
        if (scroll && pressMoved(e) && view.edgeScroll(e.x, e.y, true, false))
            view.frame(true);
    };
    if (locatorDragged_ != 0) {
        if (!pressMoved(e))
            return; // a click, not a drag
        locatorMoved_ = true;
        pan();
        const auto raw = view.geometry.tick(e.position.x) - locatorGrab_;
        const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
        locatorTo_ = std::max<std::int64_t>(0, !view.snaps(e.mods) ? raw : (raw - down <= up - raw ? down : up));
        repaint();
        return;
    }
    if (brace_ != BracePart::None) {
        if (!pressMoved(e))
            return; // a click selects the loop; an off-grid brace stays where it is
        pan();
        // To the nearest grid line while snapping (manual 6.6: "dragging from the left or right edge
        // adjusts the loop start/end points, while dragging the brace bar horizontally moves the loop
        // without changing its length"); never before the start, never shorter than a grid step.
        const bool snap = view.snaps(e.mods);
        const auto nearest = [this, snap](std::int64_t raw) {
            if (!snap)
                return raw;
            const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
            return raw - down <= up - raw ? down : up;
        };
        const auto delta = view.geometry.tick(e.position.x) - braceGrab_;
        auto to = braceFrom_;
        switch (brace_) {
        case BracePart::Start: {
            const auto limit = snap ? view.geometry.nextGridLine(braceFrom_.end, false)
                                    : std::max<std::int64_t>(0, braceFrom_.end - 1);
            to.start = std::clamp<std::int64_t>(nearest(braceFrom_.start + delta), 0, limit);
            break;
        }
        case BracePart::End: {
            const auto limit = snap ? view.geometry.nextGridLine(braceFrom_.start, true)
                                    : braceFrom_.start + 1;
            to.end = std::max(nearest(braceFrom_.end + delta), limit);
            break;
        }
        case BracePart::Bar:
            to.start = std::max<std::int64_t>(0, nearest(braceFrom_.start + delta));
            to.end = to.start + braceFrom_.length();
            break;
        case BracePart::None:
            break;
        }
        if (to.end <= to.start)
            return;
        braceTo_ = to;
        repaint();
        return;
    }
    if (dragged_ < 0 || !pressMoved(e))
        return;
    const auto raw = view.geometry.tick(e.position.x) - grabbed_;
    const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
    const auto snapped = !view.snaps(e.mods) ? raw : (raw - down <= up - raw ? down : up);
    // Never onto the start, which is the control bar's: at the first grid line at the earliest.
    movingTo_ = std::max(snapped, view.snaps(e.mods) ? view.geometry.nextGridLine(0, true) : std::int64_t{1});
    repaint();
}
void ScrubArea::mouseUp(const juce::MouseEvent &e) {
    if (e.position.x != lastDragX_)
        updateDrag(e, false);
    if (locatorDragged_ != 0) {
        const auto id = locatorDragged_, to = locatorTo_;
        const bool moved = locatorMoved_;
        locatorDragged_ = 0;
        locatorTo_ = -1;
        locatorMoved_ = false;
        if (moved)
            view.root.moveLocator(id, to);
        else if (const auto *snapshot = view.reader().get())
            if (const auto locators = locatorsOf(*snapshot); const auto *l = locatorById(locators, id))
                view.root.jumpTo(l->pos); // "You can jump to locators by clicking on them"
        repaint();
        return;
    }
    if (brace_ != BracePart::None) {
        brace_ = BracePart::None;
        if (braceTo_ != braceFrom_ && view.root.setLoopRange(braceTo_))
            view.selectLoop(); // the selection follows the brace it selected
        repaint();
        return;
    }
    const auto from = dragged_, to = movingTo_;
    dragged_ = -1;
    movingTo_ = -1;
    if (from >= 0 && to >= 0 && to != from)
        view.root.moveMeter(from, to);
    repaint();
}
void ScrubArea::mouseDoubleClick(const juce::MouseEvent &e) {
    // "If the transport is stopped, double-clicking on a locator will select it and start playback
    // from that point" (manual 6.4).
    if (view.root.playing() || e.position.y < kBraceHeight)
        return;
    const auto id = locatorAt(e.position.x);
    const auto *snapshot = view.reader().get();
    if (id == 0 || snapshot == nullptr)
        return;
    const auto locators = locatorsOf(*snapshot);
    if (const auto *l = locatorById(locators, id)) {
        view.selectedLocator = id;
        view.root.playFrom(l->pos);
        repaint();
    }
}
juce::PopupMenu ScrubArea::menu(std::int64_t at, bool loopBrace) {
    // The scrub area inserts signature changes. A marker edits its signature, repairs a cut bar
    // and operates on the time up to the next change (Live 12 manual 6.5).
    auto &commands = view.root.commands();
    commands.activate(view.root);
    juce::PopupMenu out;
    const auto current = view.root.current();
    const auto addSongStart = [&](std::int64_t tick) {
        const juce::Component::SafePointer<ScrubArea> safe(this);
        out.addItem("Set Song Start Time Here", true, current->transport.songStartTicks == tick, [safe, tick] {
            if (safe != nullptr)
                safe->view.root.toggleSongStart(tick);
        });
    };
    if (loopBrace) {
        if (current)
            addSongStart(loopOf(current->transport).start);
        return out;
    }
    const juce::Component::SafePointer<ScrubArea> safe(this);
    const auto addRepairs = [&](std::int64_t tick) {
        if (tick < 0 || fragmentAt(tick, view.reader().meters()).first < 0)
            return;
        out.addSeparator();
        out.addItem("Delete Fragmentary Bar Time", [safe, tick] {
            if (safe) safe->repairFragmentaryBar(tick, false);
        });
        out.addItem("Complete Fragmentary Bar (Insert Time)", [safe, tick] {
            if (safe) safe->repairFragmentaryBar(tick, true);
        });
    };
    const auto pos = view.selectedMeter;
    if (current && ::adi::ui::markerAt(current->meters, pos) != 0) {
        out.addItem("Edit Time Signature", [safe, pos] { if (safe) safe->beginMeterEdit(pos, false); });
        out.addItem("Delete", [safe, pos] { if (safe) safe->view.root.deleteMeter(pos); });
        out.addItem("Delete All Time Signature Changes", [safe] {
            const auto snapshot = safe ? safe->view.root.current() : nullptr;
            if (!snapshot) return;
            std::vector<OpRequest> changes;
            for (const auto &meter : snapshot->meters)
                if (meter.start_ticks > 0)
                    changes.push_back(meter_edits_detail::remove(meter.start_ticks, "Delete All Time Signature Changes"));
            if (safe->view.root.submitEdits(std::move(changes))) {
                safe->view.selectedMeter = -1;
                safe->view.changed();
            }
        });
        addRepairs(pos - 1); // the change ends the preceding bar
        const auto nextRange = [safe, pos]() -> std::optional<LoopRange> {
            const auto snapshot = safe ? safe->view.root.current() : nullptr;
            if (!snapshot) return std::nullopt;
            const auto i = ::adi::ui::markerAt(snapshot->meters, pos);
            if (i == 0 || i + 1 >= snapshot->meters.size()) return std::nullopt;
            return LoopRange{pos, snapshot->meters[i + 1].start_ticks};
        };
        const bool hasNext = nextRange().has_value();
        out.addSeparator();
        out.addItem("Loop to Next Time Signature Change", hasNext, false, [safe, nextRange] {
            if (const auto range = nextRange()) safe->view.root.setLoopRange(*range, true);
        });
        out.addItem("Select to Next Time Signature Change", hasNext, false, [safe, nextRange] {
            if (const auto range = nextRange()) {
                safe->view.selectedMeter = -1;
                safe->view.geometry.selection.picked.clear();
                safe->view.selectTimeRange(*range);
            }
        });
        return out;
    }
    // Add Locator (manual 6.4: "the Add Locator option in the scrub area's context menu"); on a
    // locator, Rename, Edit Info Text, Delete Locator and Loop to Next Locator.
    out.addCommandItem(&commands.manager, AppCommands::AddLocator);
    if (view.selectedLocator != 0) {
        out.addCommandItem(&commands.manager, AppCommands::RenameTrack);
        out.addCommandItem(&commands.manager, AppCommands::EditInfoText);
        out.addCommandItem(&commands.manager, AppCommands::DeleteLocator);
        const juce::Component::SafePointer<ScrubArea> safeLoop(this);
        out.addItem("Loop to Next Locator", [safeLoop, id = view.selectedLocator] {
            if (safeLoop != nullptr)
                safeLoop->view.root.loopToNextLocator(id);
        });
        if (current) {
            const auto locators = locatorsOf(*current);
            if (const auto *locator = locatorById(locators, view.selectedLocator)) {
                addSongStart(locator->pos);
                out.addCustomItem(1, std::make_unique<ColourChooser>([safe, id = locator->id](int colour) {
                    if (safe != nullptr)
                        safe->recolourLocator(id, colour);
                }, locator->colour.value_or(-1)), nullptr, "Colour");
                out.addItem("No Colour", locator->colour.has_value(), false, [safe, id = locator->id] {
                    if (safe != nullptr)
                        safe->recolourLocator(id, -1);
                });
            }
        }
    }
    out.addSeparator();
    out.addCommandItem(&commands.manager, AppCommands::InsertTimeSignatureChange);
    addRepairs(at);
    return out;
}
void ScrubArea::recolourLocator(std::int64_t id, std::int64_t colour) {
    if (const auto current = view.root.current()) {
        const auto locators = locatorsOf(*current);
        // A colour below zero takes the locator's colour away: the op without one clears it.
        const auto *locator = locatorById(locators, id);
        if (locator == nullptr || (colour < 0 ? !locator->colour.has_value() : locator->colour == colour))
            return;
        Payload payload{{"id", id}};
        if (colour >= 0)
            payload["color"] = colour;
        if (view.root.submitEdit("marker.setColor", std::move(payload), "Change Locator Color"))
            repaint();
    }
}
void ScrubArea::repairFragmentaryBar(std::int64_t at, bool complete) {
    const auto current = view.root.current();
    if (!current)
        return;
    const auto [start, end] = fragmentAt(at, current->meters);
    if (start < 0) {
        view.root.say("The fragmentary bar is no longer there.");
        return;
    }
    // Completion inserts the missing portion at the beginning of the fragment (Live 12 manual 6.5).
    const auto missing = meterAt(start, current->meters).barTicks() - (end - start);
    auto &store = view.root.editStore();
    const auto rate = view.root.editRate();
    const auto policy = edit_plan::capturePolicy(view.root.commandSettings());
    auto edit = complete ? clip_edit::prepareCompleteFragmentaryBar(store, start, missing, rate, policy.edgeFades)
                         : clip_edit::prepareDeleteTime(store, start, end, {rate, policy});
    if (!edit.requests.empty())
        edit.requests.front().label = complete ? "Complete Fragmentary Bar" : "Delete Fragmentary Bar Time";
    if (view.root.commitEdit(std::move(edit))) {
        view.selectedMeter = -1;
        view.changed();
    }
}
bool ScrubArea::beginMeterEdit(std::int64_t pos, bool inserting) {
    if (pos < 0)
        return false;
    // The marker's place on screen: the lanes scroll to it first when it is off them.
    if (const auto x = view.geometry.x(pos); x < 0 || x > getWidth() - 64) {
        view.geometry.left = static_cast<double>(pos) / textproj::kPPQ -
                             static_cast<double>(getWidth()) / 4. / std::max(view.geometry.scale, 1.);
        view.geometry.left = std::max(0., view.geometry.left);
        view.changed();
    }
    editing_ = pos;
    inserting_ = inserting;
    locatorEditing_ = 0;
    editor.setTitle("Time signature");
    const int x = std::clamp(static_cast<int>(view.geometry.x(pos)), 0, std::max(0, getWidth() - 64));
    editor.setBounds(x, 2, 64, std::max(0, getHeight() - 4));
    editor.setText(juce::String(meterText(meterAt(pos, view.reader().meters()))), false);
    editor.setVisible(true);
    editor.selectAll();
    if (editor.isShowing())
        focusIfShowing(editor);
    repaint();
    return true;
}
void ScrubArea::endMeterEdit() {
    editing_ = -1;
    locatorEditing_ = 0;
    editor.setVisible(false);
    if (view.canvas.isShowing())
        focusIfShowing(view.canvas);
    repaint();
}
TimelineRuler::TimelineRuler(ArrangementView &v) : view(v) {
    setTitle("Beat-time ruler");
    setMouseCursor(arrangementZoomCursor());
    setTooltip("Drag sideways to scroll, up or down to zoom. Double-click to zoom to the selection. "
               "Right-click to insert or edit a tempo change.");
    addChildComponent(tempoEditor);
    tempoEditor.setTitle("Tempo in BPM");
    tempoEditor.onCommit = [this] {
        if (view.root.setTempoChange(tempoEditing_, tempoEditor.getText().toStdString()))
            tempoEditor.setVisible(false);
        else
            tempoEditor.selectAll();
    };
    tempoEditor.onCancel = [this] { tempoEditor.setVisible(false); };
    tempoEditor.onFocusLost = [this] {
        if (tempoEditor.isVisible())
            tempoEditor.setVisible(false);
    };
}
bool RenameEditor::keyPressed(const juce::KeyPress &k) {
    if (k == juce::KeyPress::returnKey) {
        if (onCommit)
            onCommit();
        return true;
    }
    if (k == juce::KeyPress::escapeKey) {
        if (onCancel)
            onCancel();
        return true;
    }
    if (k.getKeyCode() == juce::KeyPress::tabKey) {
        if (onTab)
            onTab(!k.getModifiers().isShiftDown());
        return true;
    }
    return juce::TextEditor::keyPressed(k);
}
TrackHeaderList::TrackHeaderList(ArrangementView &v) : view(v) {
    addChildComponent(editor);
    editor.setTitle("Track name");
    editor.onCommit = [this] {
        commitRename();
        endRename();
    };
    editor.onCancel = [this] { endRename(); };
    editor.onTab = [this](bool forward) {
        // Commit, then move to the neighbouring title bar shown to rename a series.
        const auto from = renaming_;
        commitRename();
        const auto rows = view.geometry.rows(view.reader());
        if (const auto at = rows.find(from); at < rows.size())
            for (auto i = at; forward ? i + 1 < rows.size() : i > 0;) {
                i = forward ? i + 1 : i - 1;
                if (view.geometry.shown(rows[i].track->id)) {
                    beginRename(rows[i].track->id);
                    return;
                }
            }
        endRename();
    };
    editor.onFocusLost = [this] {
        if (renaming_ != 0) {
            commitRename();
            endRename();
        }
    };
    setTitle("Track headers");
    setWantsKeyboardFocus(true);
    setMouseClickGrabsKeyboardFocus(false);
    setTooltip("Click to select a track. Drag its edge to resize, with Alt to resize all. "
               "Main and Returns at the foot resize from the top. Right-click for track commands.");
}
ArrangementCanvas::ArrangementCanvas(ArrangementView &v) : view(v) {
    addChildComponent(clipEditor);
    clipEditor.setTitle("Clip name");
    clipEditor.onCommit = [this] {
        commitClipRename();
        endClipRename();
    };
    clipEditor.onCancel = [this] { endClipRename(); };
    clipEditor.onTab = [this](bool) {
        commitClipRename();
        endClipRename();
    };
    clipEditor.onFocusLost = [this] {
        if (renamingClip_ != 0) {
            commitClipRename();
            endClipRename();
        }
    };
    addChildComponent(automationValueEditor_);
    automationValueEditor_.setTitle("Automation breakpoint value");
    automationValueEditor_.setInputRestrictions(64);
    automationValueEditor_.onCommit=[this] {commitAutomationValue();};
    automationValueEditor_.onCancel=[this] {endAutomationValueEdit();};
    automationValueEditor_.onTab=[this](bool) {commitAutomationValue();};
    automationValueEditor_.onFocusLost=[this] {endAutomationValueEdit(false);};
    setWantsKeyboardFocus(true);
    setTitle("Arrangement");
    setDescription("Clips on a timeline. Up and down move between tracks; left and right move the "
                   "insert marker or the selection by the grid, or to a clip's edge with Ctrl "
                   "(Option on the Mac); Shift selects.");
    // In the Info View's shape: what it is, then its keys in brackets, as Live's.
    setTooltip("Shows every track's clips in time. Click to place the insert marker or "
               "select a clip; drag to select time, drag a clip's bar to move it, or its right "
               "edge to change its length.\n\n"
               "[Ctrl/Cmd + Scroll Wheel] Zoom In/Out\n"
               "[Alt + Scroll Wheel] Adjust Track Height\n"
               "[Up/Down] Move Between Tracks\n"
               "[Left/Right] Move Insert Marker or Selection\n"
               "[Ctrl/Option + Left/Right] Previous/Next Clip Edge\n"
               "[Shift + Left/Right] Select\n"
               "[Enter] at a Clip's Edge: Resize Clip\n"
               "[Delete] Delete Clip\n"
               "[0] Deactivate/Activate Clip");
}
void ArrangementCanvas::setPlaybackProblemIds(std::vector<std::int64_t> ids) {
    if (playbackProblemIds_ == ids)
        return;
    playbackProblemIds_ = std::move(ids);
    repaint();
}
bool ArrangementCanvas::hasPlaybackProblem(std::int64_t id) const noexcept {
    return std::binary_search(playbackProblemIds_.begin(), playbackProblemIds_.end(), id);
}
bool ArrangementCanvas::hasInfoAt(juce::Point<int> point) const {
    if (!getLocalBounds().contains(point))
        return false;
    const auto &geo = view.geometry;
    const auto &reader = view.reader();
    const auto tick = geo.tick(point.x);
    if (const auto *track = geo.trackAt(reader, point.y))
        return geo.hit(*track, tick) != nullptr;
    if (const auto take = geo.takeLaneAt(reader, point.y))
        return std::ranges::any_of(take->track->takeClips, [&](const auto &clip) {
            return clip->laneId == take->lane->id && tick >= clip->posTicks && tick - clip->posTicks < clip->lengthTicks;
        });
    return false;
}
juce::String ArrangementCanvas::getTooltip() {
    const auto mouse = getMouseXYRelative();
    if (const auto *clip = clipVolumeCurveButtonAt(mouse))
        return clipVolumeCurveVisible(clip->id) ? "Hide Clip Volume Curve" : "Show Clip Volume Curve";
    if (!playbackProblemIds_.empty()) {
        std::int64_t track = 0;
        ResizeEdge edge = ResizeEdge::None;
        if (const auto *clip = barAt(mouse.x, mouse.y, track, edge); clip && hasPlaybackProblem(clip->id))
            return "This clip has a playback problem. See Playback Problems in the Status Bar.";
    }
    return juce::SettableTooltipClient::getTooltip();
}
std::unique_ptr<juce::AccessibilityHandler> ArrangementCanvas::createAccessibilityHandler() {
    return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::list);
}
ClipAccessible::ClipAccessible(ArrangementView &v) : view(v) {
    setInterceptsMouseClicks(false, false);
    setWantsKeyboardFocus(false);
}
void ClipAccessible::bind(std::int64_t t, std::int64_t c) {
    track = t;
    clip = c;
}
namespace {
// The title is built when a screen reader asks, never in the frame: a frame with no
// reader listening allocates nothing for accessibility.
class ClipHandler final : public juce::AccessibilityHandler {
  public:
    ClipHandler(ClipAccessible &c, ArrangementView &v)
        : AccessibilityHandler(c, juce::AccessibilityRole::listItem,
                               juce::AccessibilityActions().addAction(
                                   juce::AccessibilityActionType::press,
                                   [&c, &v] { v.selectClip(c.track, c.clip); })),
          clip_(c), view_(v) {}
    juce::String getTitle() const override { return view_.canvas.describe(clip_.track, clip_.clip); }

  private:
    ClipAccessible &clip_;
    ArrangementView &view_;
};
} // namespace
std::unique_ptr<juce::AccessibilityHandler> ClipAccessible::createAccessibilityHandler() {
    return std::make_unique<ClipHandler>(*this, view);
}
juce::String ArrangementCanvas::describe(std::int64_t trackId, std::int64_t clipId) const {
    const auto rows = view.geometry.rows(view.reader());
    if (const auto i = rows.find(trackId); i < rows.size()) {
        const auto *t = rows[i].track;
        for (const auto &c : t->clips) {
            if (c->id != clipId)
                continue;
            // Bar and beat in the project's meters (#299).
            const auto at = barPosition(c->posTicks, view.reader().meters());
            const auto beats = static_cast<double>(c->lengthTicks) / textproj::kPPQ;
            // The clip's name when it has one: "2 Audio, Verse, at bar 9 beat 1, 16.00 beats".
            const auto clip = c->name.empty() ? juce::String("clip") : juce::String::fromUTF8(c->name.c_str()) + ",";
            auto timing = " at bar " + juce::String(at.bar) + " beat " + juce::String(at.beat) + ", " +
                          juce::String(beats, 2) + " beats";
            if (const auto *tempo = view.reader().tempo(); tempo && view.root.commands().speaks(AppCommands::SpeakSeconds)) {
                const auto start = tempo->ticksToSeconds(c->posTicks);
                const auto end = tempo->ticksToSeconds(c->posTicks + c->lengthTicks);
                timing = " at " + juce::String(start, 3) + " seconds, " + juce::String(end - start, 3) + " seconds";
            }
            return juce::String::fromUTF8(trackHeaderName(*t, rows[i].number()).c_str()) + ", " + clip + timing +
                   (c->muted ? ", muted" : "") + (hasPlaybackProblem(clipId) ? ", playback problem" : "") +
                   (c->volumeCurve ? ", edited volume curve" : "");
        }
    }
    return {};
}
void ArrangementCanvas::realiseAccessible() {
    std::size_t used = 0;
    const auto rows = view.geometry.rows(view.reader());
    const auto foot = view.geometry.footStart(rows);
    const int footY = view.geometry.footTop(view.reader());
    int y = -view.geometry.scrollY;
    for (const auto row : rows) {
        if (row.position == foot)
            y = footY;
        const auto *t = row.track;
        const int h = view.geometry.heightFor(t->id);
        // A track scrolled under the foot is out of sight.
        const int below = row.position < foot ? std::min(footY, getHeight()) : getHeight();
        if (h > 0 && y + h > 0 && y < below)
            for (const auto &c : t->clips) {
                const double x = view.geometry.x(c->posTicks),
                             end = view.geometry.x(c->posTicks + c->lengthTicks);
                if (end < 0 || x > getWidth())
                    continue;
                if (used == accessible_.size()) {
                    accessible_.push_back(std::make_unique<ClipAccessible>(view));
                    addChildComponent(*accessible_.back());
                }
                auto &a = *accessible_[used++];
                a.bind(t->id, c->id);
                const int left = static_cast<int>(std::max(0., x));
                a.setBounds(left, y + 3, std::max(1, static_cast<int>(std::min(
                                                         end, static_cast<double>(getWidth()))) -
                                                         left),
                            std::max(1, h - 7));
                a.setVisible(true);
            }
        y += view.geometry.rowHeight(*t);
    }
    for (std::size_t i = used; i < accessible_.size(); ++i)
        accessible_[i]->setVisible(false);
}
juce::String ArrangementCanvas::spokenSelection() const {
    const auto *tempo = view.reader().tempo();
    if (!tempo || !view.root.commands().speaks(AppCommands::SpeakSeconds))
        return view.root.selectionText();
    const auto seconds = [tempo](std::int64_t tick) {
        return juce::String(tempo->ticksToSeconds(tick), 3) + " seconds";
    };
    const auto &s = view.geometry.selection;
    if (s.start != s.end)
        return "Time Selection " + seconds(std::min(s.start, s.end)) + " to " + seconds(std::max(s.start, s.end));
    return "Insert Mark " + seconds(s.marked ? s.insert : 0);
}
void ArrangementCanvas::announce(const juce::String &words) {
    // The keyboard moves the selection; a screen reader says where it landed.
    lastAnnouncement = words;
    if (words.isNotEmpty())
        juce::AccessibilityHandler::postAnnouncement(words,
                                                     juce::AccessibilityHandler::AnnouncementPriority::medium);
}
ArrangementView::ArrangementView(AdiRootComponent &r)
    : root(r), overview(*this), ruler(*this), scrub(*this), headers(*this), canvas(*this) {
    for (auto *c : std::array<juce::Component *, 6>{&overview, &ruler, &scrub, &headers, &canvas, &playhead})
        addAndMakeVisible(c);
    for (auto *button : {&setLocator_, &previousLocator_, &nextLocator_, &loopRegion_})
        addAndMakeVisible(button);
    setLocator_.onClick = [this] { root.setLocator(); };
    previousLocator_.onClick = [this] { root.jumpLocator(false); };
    nextLocator_.onClick = [this] { root.jumpLocator(true); };
    loopRegion_.onClick = [this] {
        selectedMeter = -1;
        selectedLocator = 0;
        selectLoop();
        loopSelected = true;
        focusIfShowing(canvas);
        scrub.repaint();
    };
    waveformZoom_.setComponentID("waveformVerticalZoom");
    waveformZoom_.setName("Waveform Vertical Zoom");
    waveformZoom_.setTitle("Waveform Vertical Zoom");
    waveformZoom_.setTooltip("Waveform Vertical Zoom for all audio clips in the Arrangement");
    waveformZoom_.setSliderStyle(juce::Slider::LinearHorizontal);
    waveformZoom_.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 35, 15);
    setSliderRange(waveformZoom_, 0., 36., .1);
    waveformZoom_.enableValueEdits(0., 1.);
    waveformZoom_.textFromValueFunction = [](double db) {
        return juce::String(db, std::abs(db - std::round(db)) < 1e-9 ? 0 : 1) + " dB";
    };
    waveformZoom_.valueFromTextFunction = [](juce::String input) {
        input = input.trim();
        if (input.endsWithIgnoreCase("dB"))
            input = input.dropLastCharacters(2);
        return valueNumber(input).value_or(std::numeric_limits<double>::quiet_NaN());
    };
    waveformZoom_.setInputSettingsSource([this]() -> const settings::AppSettings & { return root.commandSettings(); });
    waveformZoom_.onValueChange = [this] { canvas.repaint(); };
    addAndMakeVisible(waveformZoom_);
    // The tree the snapshot carries (#299).
    trackRows_ = rowsFromSnapshot;
    auto &show = root.namesBar.show;
    show.onClick = [this, &show] {
        projectViewMenu().showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&show));
    };
}
ArrangementView::~ArrangementView() {
    dismissPopups();
}
void ArrangementView::dismissPopups() {
    juce::PopupMenu::dismissAllActiveMenus();
    if (auto *panel = autoFades_.getComponent()) {
        if (auto *box = panel->findParentComponentOfClass<juce::CallOutBox>()) {
            box->exitModalState(0);
            box->setVisible(false);
        }
    }
    autoFades_ = nullptr;
    heldAutoFades_.reset();
    if (auto *panel = fadeEditor_.getComponent()) {
        panel->bendSlider.setInputSettingsSource({});
        if (auto *box = panel->findParentComponentOfClass<juce::CallOutBox>()) {
            box->exitModalState(0);
            box->setVisible(false);
        }
    }
    fadeEditor_ = nullptr;
    heldFadeEditor_.reset();
    if (auto *prompt = fadeLengthPrompt_.getComponent()) {
        fadeLengthPrompt_ = nullptr;
        delete prompt;
    }
}
namespace {
// Bitwig's project view menu, as the director's screenshot shows it (28 October 2026): a dark
// menu with a thin light edge, large rows, the view in use on a light grey row.
class ProjectViewMenuLook final : public juce::LookAndFeel_V4 {
  public:
    void drawPopupMenuBackground(juce::Graphics &g, int width, int height) override {
        g.fillAll(look::menuBack);
        g.setColour(look::menuEdge);
        g.drawRect(0, 0, width, height, 1);
    }
    int getPopupMenuBorderSize() override { return 3; }
};
// One entry: indented by how deep it sits, a folder in its group's colour, its name.
class ViewMenuItem final : public juce::PopupMenu::CustomComponent {
  public:
    static constexpr int kIndent = 14, kRow = 26;
    ViewMenuItem(juce::String name, int depth, juce::Colour colour, bool current)
        : name_(std::move(name)), depth_(depth), colour_(colour), current_(current) {}
    void getIdealSize(int &width, int &height) override {
        width = 56 + depth_ * kIndent + juce::roundToInt(juce::GlyphArrangement::getStringWidth(look::font(look::fontTitle), name_));
        height = kRow;
    }
    void paint(juce::Graphics &g) override {
        if (current_ || isItemHighlighted()) {
            g.setColour(current_ ? look::menuRowCurrent : look::menuRowHover);
            g.fillRect(getLocalBounds());
        }
        // A folder: its body and the tab on its top left.
        const float x = 10.f + static_cast<float>(depth_ * kIndent);
        juce::Path folder;
        folder.addRoundedRectangle(x, 8.f, 16.f, 12.f, 1.5f);
        folder.addRoundedRectangle(x, 6.f, 7.f, 4.f, 1.f);
        g.setColour(colour_);
        g.fillPath(folder);
        g.setColour(current_ ? look::menuTextCurrent : look::menuText);
        g.setFont(look::font(look::fontTitle));
        const int textX = juce::roundToInt(x) + 25;
        g.drawText(name_, textX, 0, std::max(0, getWidth() - textX - 8), getHeight(),
                   juce::Justification::centredLeft);
    }

  private:
    juce::String name_;
    int depth_;
    juce::Colour colour_;
    bool current_;
};
} // namespace
ProjectViewButton::ProjectViewButton() : juce::Button("Project View") {
    setTitle("Project View");
    setButtonText(kAllGroups);
    setTooltip("Show: see the whole project, or only a group and what is inside it.");
    // A view command, as Bitwig's: it takes no keyboard focus.
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}
void ProjectViewButton::paintButton(juce::Graphics &g, bool over, bool down) {
    // The shared chooser (language.png part D) with its arrow; in it "Show", dim, then the view.
    const auto r = getLocalBounds().toFloat();
    controls::chooser(g, r, {}, look::fontCaption);
    const auto font = look::font(look::fontCaption);
    constexpr const char *kShow = "Show";
    // Narrower than the bar's least (the names alone), the view's name alone, with the arrow.
    const bool labelled = getWidth() >= NamesBar::kShowMin;
    const float label = labelled ? juce::GlyphArrangement::getStringWidth(font, kShow) : -4.f;
    const float left = r.getX() + 5.f, arrow = 13.f;
    g.setFont(font);
    g.setColour(over || down ? look::text : look::textDim);
    if (labelled)
        g.drawText(kShow, juce::Rectangle<float>(left, r.getY(), label + 1.f, r.getHeight()),
                   juce::Justification::centredLeft, false);
    // The view chosen, cut plain before the arrow as the shared chooser cuts its text (Live 12
    // manual, Figure 6.1).
    const float from = left + label + 4.f;
    const auto room = juce::Rectangle<float>(from, r.getY(), std::max(0.f, r.getRight() - arrow - from), r.getHeight());
    g.setFont(look::font(look::fontCaption, true));
    g.setColour(getToggleState() ? look::accent : look::text);
    juce::Graphics::ScopedSaveState keep(g);
    g.reduceClipRegion(room.getSmallestIntegerContainer());
    g.drawText(getButtonText(), room.withWidth(1000.f), juce::Justification::centredLeft, false);
}
BarButton::BarButton(const juce::String &name, const juce::String &tooltip, bool isCell, Glyph glyph)
    : juce::Button(name), cell(isCell), glyph_(std::move(glyph)) {
    setTitle(name);
    setTooltip(tooltip);
    setClickingTogglesState(false);
    // NamesBar opts the four controls in the Arrangement Tab order into keyboard focus.
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}
void BarButton::paintButton(juce::Graphics &g, bool over, bool down) {
    const auto r = getLocalBounds().toFloat();
    const bool on = getToggleState();
    juce::Colour ink;
    if (cell) {
        // A cell of its group (part B): lit in the accent while on, its letters in the ink; off, dim,
        // brighter under the pointer.
        if (on) {
            g.setColour(look::accent);
            g.fillRoundedRectangle(r.reduced(1.f, 2.f), look::radiusBox);
        }
        ink = on ? look::ink : over || down ? look::text : look::textDim;
    } else {
        const auto state = controls::stateOf(on, over, down, isEnabled());
        controls::button(g, r, state);
        ink = controls::labelColour(state);
    }
    if (hasKeyboardFocus(false)) {
        g.setColour(look::focus);
        g.drawRect(getLocalBounds());
    }
    if (glyph_) {
        glyph_(g, r, ink);
        return;
    }
    g.setColour(ink);
    g.setFont(look::font(look::fontTiny, true));
    g.drawText(getButtonText(), r, juce::Justification::centred, false);
}
namespace {
// The bar's glyphs, as the sheet draws them: Flip Sides' two arrows, one each way; Automation Mode's
// envelope, a line between two breakpoints; Lock Envelopes' padlock.
void flipGlyph(juce::Graphics &g, juce::Rectangle<float> r, juce::Colour ink) {
    g.setColour(ink);
    const auto c = r.getCentre();
    juce::Path arrows;
    arrows.addArrow({c.x - 6.f, c.y - 2.5f, c.x + 6.f, c.y - 2.5f}, 1.4f, 5.f, 3.5f);
    arrows.addArrow({c.x + 6.f, c.y + 2.5f, c.x - 6.f, c.y + 2.5f}, 1.4f, 5.f, 3.5f);
    g.fillPath(arrows);
}
void automationGlyph(juce::Graphics &g, juce::Rectangle<float> r, juce::Colour ink) {
    g.setColour(ink);
    const auto c = r.getCentre();
    juce::Path curve;
    curve.startNewSubPath(c.x - 6.f, c.y + 5.f);
    curve.cubicTo(c.x - 1.f, c.y + 5.f, c.x - 1.f, c.y - 4.f, c.x + 4.f, c.y - 4.f);
    g.strokePath(curve, juce::PathStrokeType(1.5f));
    g.fillEllipse(c.x + 2.5f, c.y - 6.f, 4.f, 4.f);
}
void lockGlyph(juce::Graphics &g, juce::Rectangle<float> r, juce::Colour ink) {
    g.setColour(ink);
    const auto c = r.getCentre();
    g.drawRoundedRectangle(c.x - 4.5f, c.y - 0.5f, 9.f, 6.5f, 1.5f, 1.3f);
    juce::Path shackle;
    shackle.addCentredArc(c.x, c.y - 2.5f, 2.5f, 2.5f, 0.f, -juce::MathConstants<float>::halfPi,
                          juce::MathConstants<float>::halfPi, true);
    shackle.lineTo(c.x + 2.5f, c.y - 0.5f);
    shackle.startNewSubPath(c.x - 2.5f, c.y - 2.5f);
    shackle.lineTo(c.x - 2.5f, c.y - 0.5f);
    g.strokePath(shackle, juce::PathStrokeType(1.4f));
}
// Auto-zoom's icon, as the strip down the window's edge drew it: two columns of three bars.
void autoZoomGlyph(juce::Graphics &g, juce::Rectangle<float> r, juce::Colour ink) {
    g.setColour(ink);
    const auto box = r.withSizeKeepingCentre(12.f, 10.f);
    const float w = (box.getWidth() - 2.f) / 2.f, pitch = box.getHeight() / 3.f;
    for (int column = 0; column < 2; ++column)
        for (int bar = 0; bar < 3; ++bar)
            g.fillRect(box.getX() + static_cast<float>(column) * (w + 2.f), box.getY() + static_cast<float>(bar) * pitch, w,
                       std::max(1.f, pitch - 1.5f));
}
} // namespace
NamesBar::NamesBar()
    : flip("Flip Sides", "Flip sides", false, flipGlyph),
      inOut(juce::String::fromUTF8("I\xc2\xb7O"), "In/Out: show or hide the track controls' In/Out (Ctrl/Cmd+Alt+I).", true),
      sends("S", "Sends: show or hide the Mixer's sends.", true),
      returns("R", "Return Tracks: show or hide the return tracks (Ctrl/Cmd+Alt+R).", true),
      mixer("M", "Mixer: show or hide volume, pan and meters in the track controls.", true),
      delay("D", "Track Delay: show or hide the track controls' Track Delay (Live's Track Options).", true),
      height("H", "Optimize Arrangement Height (H).", true), width("W", "Optimize Arrangement Width (W).", true),
      autoZoom("Auto-zoom", "Auto-zoom (Shift+Z)", true, autoZoomGlyph),
      automation("Automation Mode", "Automation Mode", false, automationGlyph),
      lock("Lock Envelopes", "Lock Envelopes", false, lockGlyph) {
    setOpaque(true);
    for (juce::Component *c : std::initializer_list<juce::Component *>{
             &flip, &show, &inOut, &sends, &returns, &mixer, &delay, &height, &width, &autoZoom, &automation, &lock})
        addAndMakeVisible(c);
    for (auto *b : {&inOut, &sends, &returns, &mixer})
        b->setToggleState(true, juce::dontSendNotification);
    for (auto *button : {&automation, &lock, &height, &width})
        button->setWantsKeyboardFocus(true);
    height.setTitle("Optimize Arrangement Height");
    width.setTitle("Optimize Arrangement Width");
}
void NamesBar::resized() {
    // The sheet's buttons (arrangement.png; its source, arrangement.html), 20 high and level in the
    // ruler's row, each a little narrower than drawn there, as the window's names and track controls
    // are Live's width, narrower than the sheet's; Show takes what is left. A bar too narrow for every
    // part (the track controls hidden, a small window) keeps Flip and Show, Show at least kShowMin wide,
    // and leaves out from the end: Automation Mode and Lock Envelopes, then H and W, then the sections.
    constexpr int kEdge = 2, kGap = 3, kPad = 2, kFlip = 22, kCell = 18, kSize = 18, kAutomation = 22, kLock = 20;
    const int h = std::min(20, std::max(0, getHeight() - 4));
    const int y = (getHeight() - h) / 2;
    const int sectionsW = 5 * kCell + 2 * kPad, sizesW = 3 * kSize + 2 * kPad;
    const int base = kEdge + kFlip + kGap + kEdge;
    const std::array<int, 3> extra{kGap + sectionsW, kGap + sizesW, kGap + kAutomation + kGap + kLock};
    int parts = 3, fixed = base + extra[0] + extra[1] + extra[2];
    while (parts > 0 && getWidth() - fixed < kShowMin) {
        --parts;
        fixed -= extra[static_cast<std::size_t>(parts)];
    }
    const int showW = std::max(0, getWidth() - fixed);
    int x = kEdge;
    flip.setBounds(x, y, kFlip, h);
    x += kFlip + kGap;
    show.setBounds(x, y, showW, h);
    x += showW;
    for (auto *b : {&inOut, &sends, &returns, &mixer, &delay})
        b->setVisible(parts >= 1);
    for (auto *b : {&height, &width, &autoZoom})
        b->setVisible(parts >= 2);
    for (auto *b : {&automation, &lock})
        b->setVisible(parts >= 3);
    sections_ = sizes_ = {};
    if (parts >= 1) {
        x += kGap;
        sections_ = juce::Rectangle<int>(x, y, sectionsW, h).toFloat();
        x += kPad;
        for (auto *b : {&inOut, &sends, &returns, &mixer, &delay}) {
            b->setBounds(x, y, kCell, h);
            x += kCell;
        }
        x += kPad;
    }
    if (parts >= 2) {
        x += kGap;
        sizes_ = juce::Rectangle<int>(x, y, sizesW, h).toFloat();
        height.setBounds(x + kPad, y, kSize, h);
        width.setBounds(x + kPad + kSize, y, kSize, h);
        autoZoom.setBounds(x + kPad + 2 * kSize, y, kSize, h);
        x += sizesW;
    }
    if (parts >= 3) {
        x += kGap;
        automation.setBounds(x, y, kAutomation, h);
        x += kAutomation + kGap;
        lock.setBounds(x, y, kLock, h);
    }
}
void NamesBar::paint(juce::Graphics &g) {
    // The ruler's band, and the two groups' boxes (part B: related buttons share one), H, W and
    // Auto-zoom with a line between each two.
    g.fillAll(look::band);
    if (!sections_.isEmpty())
        controls::group(g, sections_);
    if (!sizes_.isEmpty()) {
        controls::group(g, sizes_);
        controls::separator(g, static_cast<float>(height.getRight()), sizes_.getY() + 3.f, sizes_.getHeight() - 6.f);
        controls::separator(g, static_cast<float>(width.getRight()), sizes_.getY() + 3.f, sizes_.getHeight() - 6.f);
    }
}
void ArrangementView::setTrackRows(TrackRows rows) {
    trackRows_ = std::move(rows);
    // Rows the last way filled are not this one's: it starts from none.
    tree_.rows().clear();
    applyView();
    // Drawn again on the next frame; nothing of the view changed, so nothing is saved.
    root.mark(DirtySet::All);
}
void ArrangementView::refreshTree() {
    if (trackRows_)
        trackRows_(reader(), tree_.rows());
    else
        tree_.rows().clear();
    geometry.order.build(reader(), tree_.rows());
}
void ArrangementView::applyView() {
    // The grid follows the project's meters (manual 6.10), from this snapshot's.
    geometry.meters = &reader().meters();
    refreshTree();
    leaveOut();
    clearHiddenTakeState();
    // A title being renamed stays on its track, wherever the new rows put it.
    if (headers.renaming() != 0)
        headers.beginRename(headers.renaming(), false);
}
void ArrangementView::leaveOut() {
    auto &group = root.state().viewGroup;
    geometry.hidden.clear();
    if (group != 0) {
        if (!tree_.isGroup(group))
            group = 0;
        else
            for (const auto &row : tree_.rows())
                if (!tree_.shows(group, row))
                    geometry.hidden.push_back(row.id);
    }
    // Hide/Show Return Tracks (§18.4): the returns left out, as Live leaves them out of the
    // Arrangement and the Mixer.
    if (root.state().hideReturns)
        for (const auto &t : reader().tracks())
            if (t->kind == "return" && std::find(geometry.hidden.begin(), geometry.hidden.end(), t->id) == geometry.hidden.end())
                geometry.hidden.push_back(t->id);
    // The ★ Reference track, hidden until the project view's [Reference Track] shows it (ADR-0209
    // §4, d11); its strip in the Mix View shows it either way.
    if (const auto reference = root.referenceTrack(); reference != 0 && !root.state().showReference &&
                                                      std::find(geometry.hidden.begin(), geometry.hidden.end(),
                                                                reference) == geometry.hidden.end())
        geometry.hidden.push_back(reference);
    std::sort(geometry.hidden.begin(), geometry.hidden.end());
    // Show says the view chosen: All groups, or the group's name as the tree has it, lit. Its text is
    // set only when it changes, so a frame with the same view allocates nothing.
    auto &show = root.namesBar.show;
    show.setToggleState(group != 0, juce::dontSendNotification);
    const TrackRow *chosen = nullptr;
    for (const auto &row : tree_.rows())
        if (group != 0 && row.id == group)
            chosen = &row;
    if (chosen == nullptr) {
        if (show.getButtonText() != ProjectViewButton::kAllGroups)
            show.setButtonText(ProjectViewButton::kAllGroups);
    } else if (chosen->name.empty() || chosen->name.front() != '#') {
        if (show.getButtonText() != juce::CharPointer_UTF8(chosen->name.c_str()))
            show.setButtonText(juce::String::fromUTF8(chosen->name.c_str()));
    } else
        // A name beginning with # shows the group's number, as its title and the menu show it (Live 12
        // manual 18.2).
        for (const auto row : geometry.rows(reader()))
            if (row.track->id == group) {
                const auto shown = juce::String::fromUTF8(displayName(chosen->name, row.number()).c_str());
                if (show.getButtonText() != shown)
                    show.setButtonText(shown);
            }
    // Live's folded groups: what each holds, at any depth, down to the next row as shallow as
    // it. A group the project view leaves out folds nothing, so a view inside it still shows.
    geometry.foldedAway.clear();
    const auto &folded = root.state().foldedGroups;
    if (folded.empty())
        return;
    std::uint32_t foldDepth = 0;
    bool inFold = false;
    for (const auto row : geometry.rows(reader())) {
        if (inFold && row.place.depth > foldDepth) {
            geometry.foldedAway.push_back(row.track->id);
            continue;
        }
        inFold = row.place.group && folded.count(row.track->id) != 0 && geometry.inView(row.track->id);
        foldDepth = row.place.depth;
    }
    std::sort(geometry.foldedAway.begin(), geometry.foldedAway.end());
}
void ArrangementView::cancelDrags() {
    scrub.cancelDrag();
    headers.cancelDrags();
    canvas.cancelDrags();
}
void ArrangementView::firstShownIfHidden() {
    auto &sel = geometry.selection;
    const auto rows = geometry.rows(reader());
    // A track range keeps only the tracks inside it that stay shown.
    if (sel.toTrack != 0 && (!geometry.shown(sel.track) || !geometry.shown(sel.toTrack))) {
        const auto from = rows.find(sel.track), to = rows.find(sel.toTrack);
        std::int64_t firstShown = 0, lastShown = 0;
        if (from < rows.size() && to < rows.size()) {
            if (from <= to) {
                for (std::size_t i = from; i <= to; ++i)
                    if (geometry.shown(rows[i].track->id)) {
                        if (firstShown == 0)
                            firstShown = rows[i].track->id;
                        lastShown = rows[i].track->id;
                    }
            } else {
                for (std::size_t i = from;; --i) {
                    if (geometry.shown(rows[i].track->id)) {
                        if (firstShown == 0)
                            firstShown = rows[i].track->id;
                        lastShown = rows[i].track->id;
                    }
                    if (i == to)
                        break;
                }
            }
        }
        if (firstShown != 0) {
            sel.track = firstShown;
            sel.toTrack = lastShown == firstShown ? 0 : lastShown;
        } else {
            sel.toTrack = 0;
        }
    }
    std::erase_if(sel.picked, [&](std::int64_t id) { return !geometry.shown(id); });
    if (!geometry.shown(sel.track)) {
        sel.track = 0;
        sel.toTrack = 0;
        if (!sel.picked.empty()) {
            sel.track = sel.picked.front();
            sel.picked.erase(sel.picked.begin());
        } else {
            for (const auto row : rows)
                if (geometry.shown(row.track->id)) {
                    sel.track = row.track->id;
                    break;
                }
        }
    }
    if (sel.toTrack == sel.track)
        sel.toTrack = 0;
    std::erase(sel.picked, sel.track);
    if (sel.clip != 0 || !sel.pickedClips.empty()) {
        const auto clipShown = [&](std::int64_t clipId) {
            for (const auto &t : reader().tracks())
                if (t && geometry.shown(t->id))
                    for (const auto &c : t->clips)
                        if (c && c->id == clipId)
                            return true;
            return false;
        };
        std::erase_if(sel.pickedClips, [&](std::int64_t id) { return !clipShown(id); });
        if (sel.clip != 0 && !clipShown(sel.clip)) {
            if (!sel.pickedClips.empty()) {
                sel.clip = sel.pickedClips.front();
                sel.pickedClips.erase(sel.pickedClips.begin());
            } else {
                sel.clearMaterial();
            }
        }
    }
}
void ArrangementView::clearHiddenTakeState() {
    const bool arrangementHidden = root.state().mixView && !root.state().mixViewDetached;
    const auto open = [this, arrangementHidden](std::int64_t track) {
        if (arrangementHidden)
            return false;
        const auto *target = reader().findTrack(track);
        return target != nullptr && geometry.takeLanesOpen(*target);
    };
    if (takeSelection && !open(takeSelection->track))
        takeSelection.reset();
    if (takeHeaderTarget && !open(takeHeaderTarget->track))
        takeHeaderTarget.reset();
    // This runs on every project generation. A toggle may refresh the view
    // and invalidate iterators, so resume by key even if the toggle refused.
    for (auto it = auditionedTakes.begin(); it != auditionedTakes.end();) {
        const auto [track, lane] = *it;
        if (open(track)) {
            ++it;
        } else if (reader().findTrack(track) == nullptr) {
            it = auditionedTakes.erase(it);
        } else {
            toggleTakeAudition(track, lane);
            it = auditionedTakes.upper_bound(track);
        }
    }
}
void ArrangementView::chooseView(std::int64_t group) {
    root.state().viewGroup = group;
    applyView();
    firstShownIfHidden();
    geometry.scrollY = 0;
    changed();
}
void ArrangementView::selectAutomationLane(std::int64_t track, const AutomationTarget &target) {
    // As a track's title chooses its track: the clips, the time and the tracks picked before go.
    geometry.selection.track = track;
    geometry.selection.toTrack = 0;
    geometry.selection.picked.clear();
    geometry.selection.clearMaterial();
    zoomLane_.emplace(track, target);
    syncLaneZoom();
    changed();
}
void ArrangementView::clearLaneZoom() {
    if (!zoomLane_)
        return;
    zoomLane_.reset();
    syncLaneZoom();
}
int ArrangementView::laneHeight(std::int64_t track, const AutomationTarget &target, int height) const {
    return geometry.autoZoom && geometry.zoomedLaneTrack == track && zoomLane_ && zoomLane_->first == track &&
                   zoomLane_->second == target
               ? geometry.zoomHeight
               : height;
}
std::optional<juce::Range<int>> ArrangementView::zoomedLaneSpan() const {
    const auto track = geometry.zoomedLaneTrack;
    if (track == 0 || !geometry.autoZoom || !zoomLane_ || zoomLane_->first != track || !geometry.shown(track) ||
        geometry.foldedTracks.contains(track))
        return std::nullopt;
    int top = geometry.rowTop(reader(), track) + geometry.heightFor(track);
    for (const auto &lane : root.additionalAutomationLanes(track)) {
        const int height = laneHeight(track, lane.target, lane.height);
        if (lane.target == zoomLane_->second)
            return juce::Range<int>(top, top + height);
        top += height;
    }
    return std::nullopt;
}
void ArrangementView::syncLaneZoom() {
    geometry.zoomedLaneTrack = 0;
    geometry.zoomedLaneExtra = 0;
    // Another track chosen since (by the keyboard, say): the zoom is the track's again.
    if (zoomLane_ && zoomLane_->first != geometry.selection.track)
        zoomLane_.reset();
    if (!zoomLane_)
        return;
    // The lane gone from sight (Automation Mode off, its track's lanes hidden or folded, the lane
    // removed) is chosen no longer: shown again later, it does not take the zoom back.
    const auto &lanes = root.additionalAutomationLanes(zoomLane_->first);
    const auto lane = std::find_if(lanes.begin(), lanes.end(),
                                   [&](const auto &candidate) { return candidate.target == zoomLane_->second; });
    if (!root.automationLanesExpanded(zoomLane_->first) || geometry.foldedTracks.contains(zoomLane_->first) ||
        lane == lanes.end()) {
        zoomLane_.reset();
        return;
    }
    if (!geometry.autoZoom)
        return;
    geometry.zoomedLaneTrack = zoomLane_->first;
    geometry.zoomedLaneExtra = geometry.zoomHeight - lane->height;
}
bool ArrangementView::reveal(std::int64_t track, bool fully) {
    syncLaneZoom();
    return geometry.reveal(reader(), track, fully);
}
void ArrangementView::toggleFold(std::int64_t track) {
    if (!tree_.isGroup(track)) {
        if (reader().findTrack(track) == nullptr)
            return;
        auto &folded = geometry.foldedTracks;
        if (folded.erase(track) == 0)
            folded.insert(track);
        clearHiddenTakeState();
        geometry.scrollY = std::min(geometry.scrollY, geometry.maxScroll(reader()));
        changed();
        return;
    }
    auto &folded = root.state().foldedGroups;
    if (folded.erase(track) == 0)
        folded.insert(track);
    leaveOut();
    clearHiddenTakeState();
    // Live keeps the selection in sight: a selection wholly folded away gives it to its group,
    // while a range or multi-selection reaching outside keeps its remaining shown tracks and clips.
    auto &sel = geometry.selection;
    const bool hadShownInRange = [&] {
        if (sel.toTrack == 0)
            return false;
        const auto rows = geometry.rows(reader());
        const auto from = rows.find(sel.track), to = rows.find(sel.toTrack);
        if (from >= rows.size() || to >= rows.size())
            return false;
        const auto lo = std::min(from, to), hi = std::max(from, to);
        for (std::size_t i = lo; i <= hi; ++i)
            if (geometry.shown(rows[i].track->id))
                return true;
        return false;
    }();
    const bool hadShownPicked = std::any_of(sel.picked.begin(), sel.picked.end(),
                                            [&](std::int64_t id) { return geometry.shown(id); });
    if (!geometry.shown(sel.track) && !hadShownInRange && !hadShownPicked && geometry.shown(track)) {
        sel.track = track;
        sel.toTrack = 0;
    }
    firstShownIfHidden();
    changed();
}
void ArrangementView::unfoldAll() {
    root.state().foldedGroups.clear();
    geometry.foldedTracks.clear();
    leaveOut();
    changed();
}
juce::PopupMenu ArrangementView::projectViewMenu() {
    refreshTree();
    juce::PopupMenu menu;
    if (menuLook_ == nullptr)
        menuLook_ = std::make_unique<ProjectViewMenuLook>();
    menu.setLookAndFeel(menuLook_.get());
    const auto chosen = root.state().viewGroup;
    int itemId = 0;
    auto add = [&](std::int64_t group, int depth, const juce::String &name, juce::Colour colour) {
        juce::PopupMenu::Item item(name);
        item.itemID = ++itemId;
        item.isTicked = group == chosen;
        item.customComponent = new ViewMenuItem(name, depth, colour, item.isTicked);
        item.action = [safe = juce::Component::SafePointer<ArrangementView>(this), group] {
            if (safe)
                safe->chooseView(group);
        };
        menu.addItem(std::move(item));
    };
    // Project's folder is grey, as Bitwig's; a group's is its track's colour as the window draws
    // it, unless the project gives one. The groups in the arrangement's order.
    add(0, 0, "Project", look::neutral);
    for (const auto row : geometry.rows(reader()))
        if (row.place.group) {
            // Its name as its title shows it (a # is its number).
            const auto *stored = tree_.find(row.track->id);
            const auto &name = stored != nullptr ? stored->name : row.track->name;
            add(row.track->id, static_cast<int>(row.place.depth) + 1,
                juce::String::fromUTF8(displayName(name, row.number()).c_str()), colourFor(row.position));
        }
    // The ★ Reference track's toggle (ADR-0209 §4, d11), hidden by default.
    menu.addSeparator();
    root.commands().activate(root);
    root.addReferenceCommand(menu, AppCommands::ToggleReferenceTrack);
    return menu;
}
const SnapshotReader &ArrangementView::reader() const { return root.reader(); }
float ArrangementView::waveformZoomScale() const noexcept {
    return std::pow(10.f, static_cast<float>(waveformZoom_.getValue()) / 20.f);
}
int ArrangementView::overviewHeight() const noexcept { return root.state().overview ? kOverviewHeight : 0; }
void ArrangementView::setNamesFirst(bool first, int controls) {
    if (first == namesFirst_ && controls == controlsGap_)
        return;
    namesFirst_ = first;
    controlsGap_ = first ? controls : 0;
    resized();
}
// SC-590 (14 December): one cycle across three sibling panels. Build the
// visible order on demand so a resize or a track change affects both directions.
bool ArrangementView::moveTabFocus(bool backwards, bool wrap) {
    auto *focused = juce::Component::getCurrentlyFocusedComponent();
    auto &bar = root.namesBar;
    if (!focused || !isShowing() ||
        !(isParentOf(focused) || bar.isParentOf(focused) || root.mixer.isParentOf(focused)))
        return false;
    const auto id = geometry.selection.track;
    const auto *track = reader().findTrack(id);
    if (!track || (track->kind != "midi" && track->kind != "audio") || !geometry.shown(id))
        return false;
    std::vector<juce::Component *> stops{&canvas, &setLocator_, &previousLocator_, &nextLocator_,
                                         &bar.automation, &bar.lock, &headers};
    for (const auto &strip : root.mixer.strips())
        if (strip->isShowing() && strip->track() == id) {
            strip->appendArrangementStops(stops);
            break;
        }
    stops.push_back(&waveformZoom_);
    // JUCE replaces the value label when the look and feel changes.
    for (auto *child : waveformZoom_.getChildren())
        if (auto *level = dynamic_cast<juce::Label *>(child)) {
            level->setTitle("Waveform Vertical Zoom Level");
            level->setWantsKeyboardFocus(true);
            stops.push_back(level);
            break;
        }
    stops.insert(stops.end(), {&bar.height, &bar.width, &loopRegion_});
    std::erase_if(stops, [](const auto *control) {
        return !control->isShowing() || !control->isEnabled() || control->getLocalBounds().isEmpty() ||
               !control->getWantsKeyboardFocus();
    });
    if (backwards)
        std::reverse(stops.begin(), stops.end());
    const auto current = std::find(stops.begin(), stops.end(), focused);
    if (current == stops.end())
        return false; // text entry, rename and unrelated controls keep their own navigation
    auto next = std::next(current);
    if (next == stops.end()) {
        if (!wrap)
            return true;
        next = stops.begin();
    }
    root.keyboardMovedFocus();
    if (*next == &headers)
        headers.focusSelected();
    else
        (*next)->grabKeyboardFocus();
    return true;
}
void ArrangementView::resized() {
    const int headerW = headerWidth(std::max(0, getWidth() - controlsGap_));
    const int clipsW = std::max(0, getWidth() - headerW - controlsGap_ - kLeftMargin);
    const int top = topHeight(), above = overviewHeight();
    const int body = std::max(0, getHeight() - top - kTimeRulerHeight);
    // Live's order: the lanes, then the names. Swapped: the names, the track controls' gap,
    // then the lanes.
    const int lanesX = namesFirst_ ? headerW + controlsGap_ + kLeftMargin : kLeftMargin;
    ruler.setBounds(lanesX, above, clipsW, kRulerHeight);
    scrub.setBounds(lanesX, above + kRulerHeight, clipsW, kScrubHeight);
    canvas.setBounds(lanesX, top, clipsW, body);
    geometry.lanesHeight = body;
    headers.setBounds(namesFirst_ ? 0 : kLeftMargin + clipsW, top, headerW, body);
    waveformZoom_.setBounds(headers.getX() + 2, canvas.getBottom(), std::max(0, headerW - 4), kTimeRulerHeight);
    waveformZoom_.setVisible(headerW >= 52);
    setLocator_.setBounds(topButton(TopButton::Set).toNearestInt());
    previousLocator_.setBounds(topButton(TopButton::Previous).toNearestInt());
    nextLocator_.setBounds(topButton(TopButton::Next).toNearestInt());
    loopRegion_.setBounds(scrub.getBounds().withHeight(static_cast<int>(ScrubArea::kBraceHeight)));
    frame(true);
}
juce::Colour ArrangementView::colourFor(std::size_t position) const {
    const auto rows = geometry.rows(reader());
    if (position < rows.size())
        if (const auto &own = rows[position].track->color; own && *own >= 0 && *own < kPaletteColours)
            return look::paletteColour(*own);
    return look::trackColour(position);
}
juce::Rectangle<float> ArrangementView::topButton(TopButton which) const noexcept {
    const float hx = static_cast<float>(headers.getX());
    const float top = static_cast<float>(overviewHeight() + kRulerHeight) - 2.f;
    switch (which) {
    case TopButton::Set:
        return {hx + 5, top, 28, 12};
    case TopButton::Previous:
        return {hx + 4, top + 15, 12, 12};
    case TopButton::Next:
        break;
    }
    return {hx + 21, top + 15, 12, 12};
}
juce::Rectangle<int> ArrangementView::elapsedTimeRulerBounds() const noexcept {
    return {canvas.getX(), canvas.getBottom(), canvas.getWidth(), kTimeRulerHeight};
}
void ArrangementView::dismissInlineEditors() {
    if (scrub.editor.isVisible() && scrub.editor.onFocusLost)
        scrub.editor.onFocusLost();
    if (ruler.tempoEditor.isVisible() && ruler.tempoEditor.onFocusLost)
        ruler.tempoEditor.onFocusLost();
}
void ArrangementView::mouseDown(const juce::MouseEvent &e) {
    dismissInlineEditors();
    elapsedTimeRulerDragX_.reset();
    if (e.mods.isLeftButtonDown() && !e.mods.isPopupMenu() && elapsedTimeRulerBounds().contains(e.getPosition())) {
        elapsedTimeRulerDragX_ = e.position.x;
        elapsedTimeRulerMoved_ = false;
        return;
    }
    // Live's locator controls (manual 6.4) act on mouse-down.
    for (const auto which : {TopButton::Set, TopButton::Previous, TopButton::Next}) {
        const auto box = topButton(which);
        if (!box.expanded(1.f).contains(e.position))
            continue;
        pressedTopButton_ = which;
        repaint(box.toNearestInt());
        if (which == TopButton::Set)
            root.setLocator();
        else
            root.jumpLocator(which == TopButton::Next);
        return;
    }
}
void ArrangementView::mouseDrag(const juce::MouseEvent &e) {
    elapsedTimeRulerMoved_ = elapsedTimeRulerMoved_ || movedPastSlop(e);
    if (elapsedTimeRulerDragX_ && elapsedTimeRulerMoved_ && *elapsedTimeRulerDragX_ != e.position.x) {
        geometry.pan(*elapsedTimeRulerDragX_ - e.position.x);
        elapsedTimeRulerDragX_ = e.position.x;
        followPaused = true;
        changed(Persist::OnRelease);
    }
}
void ArrangementView::mouseUp(const juce::MouseEvent &e) {
    if (const auto held = std::exchange(pressedTopButton_, std::nullopt))
        repaint(topButton(*held).toNearestInt());
    if (elapsedTimeRulerDragX_ && *elapsedTimeRulerDragX_ != e.position.x)
        mouseDrag(e);
    const bool flush = elapsedTimeRulerDragX_.has_value() && std::exchange(elapsedTimeRulerMoved_, false);
    elapsedTimeRulerDragX_.reset();
    if (flush)
        root.flushPersist();
}
void ArrangementView::paint(juce::Graphics &g) {
    // The arrangement's frame is Live's dark band; the rulers and the header column's
    // top sit on it.
    g.fillAll(look::band);
    // Under the bar over the headers: Live's locator buttons ("Set", previous, next).
    const auto buttonState = [this](TopButton which) {
        return pressedTopButton_ == which ? controls::ButtonState::Pressed : controls::ButtonState::Rest;
    };
    controls::button(g, topButton(TopButton::Set), buttonState(TopButton::Set),
                     root.setLocatorDeletes() ? "Del" : "Set", look::fontLabel);
    for (const auto which : {TopButton::Previous, TopButton::Next}) {
        const auto c = topButton(which);
        controls::roundButton(g, c, buttonState(which));
        // Live's arrows: back to the previous locator, on to the next.
        const float dir = which == TopButton::Previous ? -1.f : 1.f, cy = c.getCentreY(), cx = c.getCentreX();
        g.setColour(controls::labelColour(buttonState(which)));
        g.drawLine(cx - 3.f * dir, cy, cx + 3.f * dir, cy, 1.5f);
        g.drawLine(cx + 3.f * dir, cy, cx, cy - 3.f, 1.5f);
        g.drawLine(cx + 3.f * dir, cy, cx, cy + 3.f, 1.5f);
    }
    // The time ruler under the lanes follows the Set. The beat ruler above stays in bars.
    const auto time = elapsedTimeRulerBounds();
    g.setColour(look::band);
    g.fillRect(time);
    juce::Graphics::ScopedSaveState clip(g);
    g.reduceClipRegion(time);
    if (const auto *tempo = reader().tempo()) {
        const double from = tempo->ticksToSeconds(geometry.tick(0));
        const double to = tempo->ticksToSeconds(geometry.tick(static_cast<double>(time.getWidth())));
        const double span = std::max(1e-3, to - from);
        const int format = reader().get()->timeRulerFormat.value_or(0);
        const int width = format ? 86 : 50;
        double step = 900;
        for (double s : {1., 5., 10., 15., 30., 60., 300., 900.})
            if (span / s <= std::clamp(time.getWidth() / width, 1, 10)) {
                step = s;
                break;
            }
        g.setFont(look::font(look::fontBody));
        for (double t = std::ceil(from / step) * step; t <= to; t += step) {
            const int x = canvas.getX() + static_cast<int>(geometry.x(tempo->secondsToTicks(t)));
            g.setColour(look::textOnBand);
            g.fillRect(x, time.getY(), 1, 5);
            if (x + 3 + (format ? width : 32) <= time.getRight())
                g.drawText(juce::String(timeRulerText(t, format)), x + 3, time.getY() + 2,
                           width, 14, juce::Justification::centredLeft);
        }
    }
}
void ArrangementView::frame(bool modelChanged) noexcept {
    canvas.stepAutomationPulse();
    if (const bool deleting = root.setLocatorDeletes(); deleting != deleteLocator_) {
        deleteLocator_ = deleting;
        setLocator_.setTitle(deleteLocator_ ? "Delete Locator" : "Set Locator");
    }
    syncLaneZoom();
    const int x = static_cast<int>(geometry.drawableX(root.timelineTick()));
    // Live draws the playhead only while it plays.
    playhead.setVisible(root.playing() && x >= 0 && x < canvas.getWidth());
    playhead.setBounds(canvas.getX() + x, canvas.getY(), 1, canvas.getHeight());
    playhead.toFront(false);
    // The waveforms follow the document; peaks that have landed since the last frame are drawn.
    if (waveforms != nullptr) {
        if (modelChanged)
            if (const auto *snapshot = reader().get())
                waveforms->follow(*snapshot, root.generation());
        if (const auto landed = waveforms->delivered(); landed != waveformsSeen) {
            waveformsSeen = landed;
            canvas.repaint();
            if (root.clipView.audio())
                root.status.repaint(root.status.clipToggle.getBounds());
        }
    }
    // Keep the capture visible until the document has finished adding it.
    if (liveTake_) {
        if (!root.isRecording() && !liveTake_->landing)
            liveTake_.reset();
        canvas.repaint();
    }
    const bool hasLiveMidiTake = root.liveMidiTakes && !root.liveMidiTakes().empty();
    if (hasLiveMidiTake || hadLiveMidiTake_)
        canvas.repaint();
    hadLiveMidiTake_ = hasLiveMidiTake;
    if (modelChanged) {
        const auto hasLane = [this](std::int64_t track, std::int64_t lane, bool canAudition) {
            const auto *target = reader().findTrack(track);
            return target && (!canAudition || !target->frozen) &&
                   std::ranges::any_of(target->takeLanes, [lane, canAudition](const auto &candidate) {
                       return candidate.id == lane && (!canAudition || !candidate.muted);
                   });
        };
        std::erase_if(auditionedTakes, [&](const auto &entry) { return !hasLane(entry.first, entry.second, true); });
        if (takeSelection && !hasLane(takeSelection->track, takeSelection->lane, false))
            takeSelection.reset();
        if (takeHeaderTarget && takeHeaderTarget->lane != 0 &&
            !hasLane(takeHeaderTarget->track, takeHeaderTarget->lane, false))
            takeHeaderTarget->lane = 0;
        canvas.realiseAccessible();
        overview.repaint();
        canvas.repaint();
        headers.repaint();
        ruler.repaint();
    }
}
void ArrangementView::beginLiveTake(std::int64_t start, std::vector<std::int64_t> tracks) {
    if (tracks.empty())
        liveTake_.reset();
    else
        liveTake_ = LiveTake{start, std::move(tracks), {}, 0, false};
    canvas.repaint();
}
void ArrangementView::setRecordingPreview(std::shared_ptr<const engine::AudioRecordingPreview> preview,
                                           std::uint64_t capturedFrames,
                                           bool landing) noexcept {
    if (liveTake_) {
        if (preview)
            liveTake_->preview = std::move(preview);
        liveTake_->capturedFrames = capturedFrames;
        liveTake_->landing = landing;
    }
}
bool ArrangementView::follow(std::int64_t tick, bool page) noexcept {
    const double width = canvas.getWidth();
    if (width <= 0)
        return false;
    const double at = static_cast<double>(tick) / textproj::kPPQ;
    double left = geometry.left;
    if (!page)
        left = std::max(0., at - width / 2 / geometry.scale);
    else if (const double x = geometry.x(tick); x < 0 || x >= width)
        left = at;
    if (left == geometry.left)
        return false;
    geometry.left = left;
    return true;
}
int ArrangementView::dragTrackHeight(std::int64_t track, int height, bool all) {
    geometry.resizeTrack(track, height, all);
    frame(true);
    if (root.mixer.isVisible()) {
        root.mixer.frame(true);
        root.mixer.repaint();
    }
    // A folded zoomed track the drag unfolded stands at the zoom size, not where the mouse is.
    if (geometry.foldedTracks.contains(track) || !geometry.shown(track))
        return 0;
    return geometry.heightFor(track) -
           std::clamp(height, ArrangementGeometry::kMinTrackHeight, ArrangementGeometry::kMaxTrackHeight);
}
void ArrangementView::dragZoomedLane(int height) {
    geometry.resizeZoomedLane(height);
    frame(true);
    if (root.mixer.isVisible()) {
        root.mixer.frame(true);
        root.mixer.repaint();
    }
}
void ArrangementView::changed(Persist persist) {
    auto &state = root.state();
    state.timelineLeft = geometry.left;
    state.pixelsPerQuarter = geometry.scale;
    state.laneHeight = geometry.height;
    state.laneHeights = geometry.heights;
    state.foldedTracks = geometry.foldedTracks;
    state.autoZoom = geometry.autoZoom;
    state.zoomHeight = geometry.zoomHeight;
    state.gridSnap = geometry.grid.snap;
    state.gridFixed = geometry.grid.fixed;
    state.gridTriplet = geometry.grid.triplet;
    state.gridNarrow = geometry.grid.narrow;
    state.gridFixedQuarters = geometry.grid.fixedQuarters;
    if (persist == Persist::Now)
        root.persist();
    else
        root.deferPersist(persist == Persist::OnRelease);
    root.publishSelection(AdiRootComponent::SelectionOrigin::Arrangement);
    // The mixer's rows follow these lanes: re-place them on the next frame.
    root.mark(DirtySet::Layout);
    frame(true);
}
void ArrangementView::fit(bool selection) {
    geometry.fit(selection ? std::min(geometry.selection.start, geometry.selection.end) : 0,
                 selection ? std::max(geometry.selection.start, geometry.selection.end)
                           : geometry.end(reader()),
                 canvas.getWidth(), true, selection ? 1. / textproj::kPPQ : 1.);
    changed();
}
bool ArrangementView::command(int id) {
    switch (id) {
    case AppCommands::TimeZoomIn:
        geometry.zoomAround(ArrangementGeometry::kTimeZoomStep, geometry.anchor(root.timelineTick()));
        break;
    case AppCommands::TimeZoomOut:
        geometry.zoomAround(1. / ArrangementGeometry::kTimeZoomStep, geometry.anchor(root.timelineTick()));
        break;
    case AppCommands::ZoomToSelection:
        fit(geometry.selection.start != geometry.selection.end);
        return true;
    case AppCommands::ZoomBack:
        geometry.back();
        break;
    case AppCommands::OptimizeWidth:
        fit(false);
        return true;
    case AppCommands::OptimizeHeight: {
        // Live's H fits "all tracks into the current height" (manual 6.1). With Auto-zoom on, the
        // zoomed track keeps the zoom size and is counted: the others share what it leaves, and the
        // zoom size gives way when it leaves them less than their smallest (alone, it fills them).
        int count = 0;
        for (const auto &t : reader().tracks())
            if (geometry.shown(t->id))
                ++count;
        const int lanes = canvas.getHeight();
        if (const auto zoomed = geometry.zoomedTrack();
            zoomed != 0 && geometry.shown(zoomed) && !geometry.foldedTracks.contains(zoomed) && count > 0) {
            const int others = count - 1;
            const int room = lanes - others * ArrangementGeometry::kMinTrackHeight;
            geometry.zoomHeight = std::clamp(others > 0 ? std::min(geometry.zoomHeight, room) : lanes,
                                             ArrangementGeometry::kMinTrackHeight, ArrangementGeometry::kMaxTrackHeight);
            if (others > 0)
                geometry.resizeTrack(0, (lanes - geometry.zoomHeight) / others, true);
        } else {
            geometry.resizeTrack(0, lanes / std::max(1, count), true);
        }
        geometry.scrollY = 0;
        break;
    }
    case AppCommands::GoStart:
        placeInsertMarker(0);
        return true;
    case AppCommands::InsertMarkerToPlayhead: {
        // Ctrl/Cmd+Shift+Space (§42.16): the insert marker, a point, where the playhead is;
        // Space then plays from there.
        const auto at = root.timelineTick();
        releaseTakeSelection();
        geometry.selection.insert = geometry.selection.start = geometry.selection.end = at;
        follow(at, true);
        geometry.selection.clip = 0;
        geometry.selection.pickedClips.clear();
        geometry.selection.marked = true;
        break;
    }
    case AppCommands::NarrowGrid:
    case AppCommands::WidenGrid: {
        // Narrowing doubles the lines' density, widening halves it (§6.10), within Live's range.
        const bool narrower = id == AppCommands::NarrowGrid;
        if (geometry.grid.fixed)
            geometry.grid.fixedQuarters =
                std::clamp(geometry.grid.fixedQuarters * (narrower ? .5 : 2.), ArrangementGeometry::kFinestGrid,
                           ArrangementGeometry::kWidestGrid);
        else
            geometry.grid.narrow = std::clamp(geometry.grid.narrow + (narrower ? 1 : -1),
                                              -ArrangementGeometry::kGridNarrowest, ArrangementGeometry::kGridNarrowest);
        break;
    }
    case AppCommands::TripletGrid:
        if (!geometry.tripletsAvailable())
            return false;
        geometry.grid.triplet = !geometry.grid.triplet;
        break;
    case AppCommands::SnapToGrid:
        geometry.grid.snap = !geometry.grid.snap;
        break;
    case AppCommands::FixedGrid:
        // Fixed keeps the spacing on screen when it is switched on, as Live's.
        if (!geometry.grid.fixed)
            geometry.grid.fixedQuarters = std::max(ArrangementGeometry::kFinestGrid, geometry.plainGridQuarters());
        geometry.grid.fixed = !geometry.grid.fixed;
        break;
    case AppCommands::AutoZoom:
        // Auto-zoom, as Bitwig 6 does it: the selected track or automation lane at the zoom size.
        geometry.autoZoom = !geometry.autoZoom;
        syncLaneZoom();
        break;
    case AppCommands::GrowTracks:
    case AppCommands::ShrinkTracks: {
        const int direction = id == AppCommands::GrowTracks ? 1 : -1;
        if (zoomedLaneSpan() && geometry.zoomedLaneTrack == geometry.selection.track) {
            geometry.resizeZoomedLane(geometry.zoomHeight + direction * kHeightStep);
            break;
        }
        const int step = direction * 17;
        if (geometry.selection.pickedClips.empty()) {
            geometry.wheelHeight(reader(), geometry.selection.track, step);
        } else {
            for (const auto &track : reader().tracks())
                if (geometry.shown(track->id) && std::any_of(track->clips.begin(), track->clips.end(),
                        [this](const auto &clip) { return clip && geometry.clipSelected(clip->id); }))
                    geometry.resizeTrack(track->id, geometry.heightFor(track->id) + step);
        }
        break;
    }
    default:
        return false;
    }
    changed();
    return true;
}
void ArrangementView::placeInsertMarker(std::int64_t tick, bool fromInsertMarker) {
    root.locate(tick, fromInsertMarker);
    showInsertMarkerAt(tick);
}
void ArrangementView::releaseTakeSelection() {
    if (!takeSelection)
        return;
    takeSelection.reset();
    root.mark(DirtySet::Status);
    canvas.repaint();
}
void ArrangementView::showInsertMarkerAt(std::int64_t tick) {
    releaseTakeSelection();
    auto &selection = geometry.selection;
    selection.insert = tick;
    selection.clearMaterial();
    selection.marked = true;
    follow(tick, true); // Reveal an explicit jump even when playback Follow is off.
    changed();
}
std::int64_t ArrangementView::playStart() const {
    const auto &sel = geometry.selection;
    std::optional<std::int64_t> earliest;
    // Only clips in sight: one picked on a track a folded group or the project view now hides is not
    // where Play starts.
    if (sel.clip != 0 || !sel.pickedClips.empty())
        for (const auto &t : reader().tracks())
            if (geometry.shown(t->id))
                for (const auto &c : t->clips)
                    if (c && geometry.clipSelected(c->id))
                        earliest = std::min(earliest.value_or(c->posTicks), c->posTicks);
    if (earliest)
        return *earliest;
    return sel.start != sel.end ? std::min(sel.start, sel.end) : sel.insert;
}
void ArrangementView::locate() { root.locate(playStart(), true); }
void ArrangementView::select(int x, int y, bool snapToGrid, SelectionPurpose purpose) {
    if (purpose == SelectionPurpose::Edit)
        canvas.clearAutomationSelection();
    if (purpose != SelectionPurpose::ContextMenu)
        clearLaneZoom();
    if (const auto *t = geometry.trackAt(reader(), y)) {
        const auto at = geometry.tick(x);
        // The clip under the mouse is hit where it is; the insert marker snaps (§6.10).
        const auto *c = purpose == SelectionPurpose::InsertMarker ? nullptr : geometry.hit(*t, at);
        auto tick = snapToGrid ? geometry.snap(at, false) : at;
        if (snapToGrid && purpose == SelectionPurpose::InsertMarker) {
            const auto next = geometry.snap(at, true);
            if (next - at < at - tick)
                tick = next;
        }
        if (purpose == SelectionPurpose::ContextMenu) {
            auto &sel = geometry.selection;
            if (c != nullptr && geometry.clipSelected(c->id)) {
                if (sel.pickedClips.empty()) {
                    // Split from a single clip's menu uses the point where it was opened.
                    sel.insert = tick;
                    sel.marked = true;
                    changed();
                }
                return;
            }
            const auto [start, end] = std::minmax(sel.start, sel.end);
            if (sel.clip == 0 && sel.pickedClips.empty() && at >= start && at < end &&
                geometry.inSelection(reader(), t->id))
                return;
            canvas.clearAutomationSelection();
        }
        geometry.selection.track = t->id;
        geometry.selection.toTrack = 0;
        geometry.selection.picked.clear();
        geometry.selection.clip = c ? c->id : 0;
        geometry.selection.pickedClips.clear();
        geometry.selection.insert = tick;
        geometry.selection.marked = true;
        geometry.selection.start = c ? c->posTicks : tick;
        geometry.selection.end = c ? c->posTicks + c->lengthTicks : tick;
        if (purpose != SelectionPurpose::ContextMenu)
            locate();
        changed();
    }
}
bool ArrangementView::snaps(const juce::ModifierKeys &mods) const noexcept {
    // Alt (Cmd on the Mac) bypasses snapping; with the grid off, it snaps while held.
#if JUCE_MAC
    const bool bypass = mods.isCommandDown();
#else
    const bool bypass = mods.isAltDown();
#endif
    return geometry.grid.snap != bypass;
}
void ArrangementView::selectClip(std::int64_t track, std::int64_t clip) {
    canvas.clearAutomationSelection();
    const auto *t = reader().findTrack(track);
    if (t == nullptr)
        return;
    for (const auto &c : t->clips)
        if (c->id == clip) {
            releaseTakeSelection();
            geometry.selection.track = track;
            geometry.selection.toTrack = 0;
            geometry.selection.picked.clear();
            geometry.selection.clip = clip;
            geometry.selection.pickedClips.clear();
            geometry.selection.start = c->posTicks;
            geometry.selection.end = c->posTicks + c->lengthTicks;
            locate(); // the stopped transport's readout follows, as a click on the clip moves it
            changed();
            return;
        }
}
bool ArrangementView::selectAll() {
    canvas.clearAutomationSelection();
    releaseTakeSelection();
    const auto tracks = geometry.rows(reader());
    auto &sel = geometry.selection;
    std::int64_t from = sel.insert, to = sel.insert;
    bool content = false;
    const auto include = [&](std::int64_t begin, std::int64_t end) {
        from = content ? std::min(from, begin) : begin;
        to = content ? std::max(to, end) : end;
        content = true;
    };
    sel.track = sel.toTrack = 0;
    std::set<std::int64_t> hiddenLanes;
    for (const auto row : tracks) {
        if (!geometry.shown(row.track->id)) {
            for (const auto id : root.trackAutomationLanes(row.track->id))
                hiddenLanes.insert(id);
            continue;
        }
        (sel.track == 0 ? sel.track : sel.toTrack) = row.track->id;
        for (const auto &clip : row.track->clips)
            include(clip->posTicks, clip->posTicks + clip->lengthTicks);
    }
    // Count envelopes even with Automation Mode off, but only on tracks in view.
    if (const auto *snapshot = reader().get()) {
        for (const auto &lane : snapshot->automationLanes) {
            if (hiddenLanes.contains(lane->id)) continue;
            const auto tick = [&](std::int64_t time) {
                return lane->timeBase == 0 ? time : snapshot->tempo->secondsToTicks(static_cast<double>(time) / 1.e9);
            };
            for (const auto &env : lane->envelopes)
                if (!env->clipId && !env->points.empty())
                    include(tick(env->points.front().time), tick(env->points.back().time));
        }
    }
    sel.picked.clear();
    sel.clip = 0;
    sel.pickedClips.clear();
    const bool roundEdges = from < to && geometry.grid.snap;
    sel.start = roundEdges ? geometry.snap(from, false) : from;
    sel.end = roundEdges ? geometry.snap(to, true) : to;
    if (tracks.size() == 1 && tracks[0].track->clips.size() == 1) {
        const auto &clip = tracks[0].track->clips.front();
        if (sel.start == clip->posTicks && sel.end == sel.start + clip->lengthTicks)
            sel.clip = clip->id;
    }
    sel.insert = sel.start;
    sel.marked = true;
    locate();
    // Only the selection changed. Saving the window state would clear the status message.
    root.publishSelection(AdiRootComponent::SelectionOrigin::Arrangement);
    root.mark(DirtySet::Layout);
    frame(true);
    return true;
}
bool ArrangementView::selectLoop() {
    // A brace just moved is in the current snapshot before the next frame presents it.
    const auto current = root.current();
    return selectTimeRange(loopOf(current ? current->transport : reader().transport()));
}
bool ArrangementView::selectTimeRange(LoopRange loop) {
    canvas.clearAutomationSelection();
    releaseTakeSelection();
    std::int64_t first = 0, last = 0;
    for (const auto row : geometry.rows(reader())) {
        if (!geometry.shown(row.track->id))
            continue;
        if (first == 0)
            first = row.track->id;
        last = row.track->id;
    }
    auto &sel = geometry.selection;
    sel.track = first;
    sel.toTrack = last == first ? 0 : last;
    sel.picked.clear();
    sel.clip = 0;
    sel.pickedClips.clear();
    sel.start = loop.start;
    sel.end = loop.end;
    sel.insert = loop.start;
    sel.marked = true;
    locate();
    changed();
    return true;
}
bool ArrangementView::supportsTakeLanes(const engine::TrackNode *track) {
    return track && ArrangementGeometry::supportsTakeLanes(*track);
}
bool ArrangementView::toggleTakeLanes(std::int64_t track) {
    const auto *target = reader().findTrack(track);
    if (!supportsTakeLanes(target))
        return false;
    if (geometry.foldedTracks.contains(track) || !geometry.shownTakeLanes.contains(track)) {
        if (target->takeLanes.empty()) {
            root.say("This track has no take lanes yet. Insert Take Lane adds one.");
            return false;
        }
        geometry.shownTakeLanes.insert(track);
        geometry.foldedTracks.erase(track);
        // The switch can be visible while the first pass lies entirely behind the pinned tracks.
        if (geometry.lanesHeight > 0) {
            const int bottom = geometry.rowTop(reader(), track) + geometry.stackHeightFor(track) +
                               ArrangementGeometry::takeLaneHeight;
            geometry.scrollY += std::max(0, bottom - geometry.footTop(reader()));
        }
    } else {
        geometry.shownTakeLanes.erase(track);
        if (takeSelection && takeSelection->track == track)
            takeSelection.reset();
        if (takeHeaderTarget && takeHeaderTarget->track == track)
            takeHeaderTarget.reset();
        const auto audition = auditionedTakes.find(track);
        if (audition != auditionedTakes.end())
            toggleTakeAudition(track, audition->second);
    }
    geometry.scrollY = std::min(geometry.scrollY, geometry.maxScroll(reader()));
    changed();
    return true;
}
bool ArrangementView::insertTakeLane(std::int64_t track) {
    const auto *target = reader().findTrack(track);
    if (!supportsTakeLanes(target) || target->frozen)
        return false;
    try {
        auto &store = root.editStore();
        auto request = createTakeLane(store, RowIds(store.db()).next("lanes"), track);
        request.label = "Insert Take Lane";
        if (!root.submitEdits({std::move(request)}))
            return false;
        geometry.shownTakeLanes.insert(track);
        geometry.foldedTracks.erase(track);
        changed();
        return true;
    } catch (const std::exception &error) {
        root.say(error.what());
        return false;
    }
}
bool ArrangementView::takeAuditioned(std::int64_t track, std::int64_t lane) const noexcept {
    const auto found = auditionedTakes.find(track);
    return found != auditionedTakes.end() && found->second == lane;
}
bool ArrangementView::toggleTakeAudition(std::int64_t track, std::int64_t lane) {
    const auto next = takeAuditioned(track, lane) ? 0 : lane;
    if (!root.setTakeLaneAudition || !root.setTakeLaneAudition(track, next)) {
        root.say("The take lane could not be auditioned.");
        return false;
    }
    if (next == 0)
        auditionedTakes.erase(track);
    else
        auditionedTakes[track] = next;
    frame(true);
    return true;
}
bool ArrangementView::copyTakeSelectionToMain(std::optional<std::int64_t> wholeAudioClip) {
    if (!takeSelection)
        return false;
    const auto selected = *takeSelection;
    if (selected.start == selected.end)
        return false;
    const bool edgeFades = edit_plan::capturePolicy(root.commandSettings()).edgeFades;
    auto prepared = wholeAudioClip
        ? clip_edit::prepareChooseTake(root.editStore(), *wholeAudioClip, root.editRate(), edgeFades)
        : clip_edit::prepareTakeToMain(root.editStore(), selected.track, selected.lane,
              {0, selected.start}, {0, selected.end}, root.editRate(), edgeFades);
    if (!root.commitEdit(std::move(prepared)))
        return false;
    if (const auto active = auditionedTakes.find(selected.track); active != auditionedTakes.end())
        toggleTakeAudition(selected.track, active->second);
    return true;
}
namespace {
// An Auto Fades length as its field shows it: as typed, to a thousandth of a millisecond, without
// trailing zeros, so the text read back is the value kept.
juce::String autoFadeLengthText(double milliseconds) {
    auto text = juce::String(milliseconds, 3);
    while (text.endsWithChar('0'))
        text = text.dropLastCharacters(1);
    if (text.endsWithChar('.'))
        text = text.dropLastCharacters(1);
    return text + " ms";
}
} // namespace
AutoFadesPanel::AutoFadesPanel(AdiRootComponent &root, std::optional<std::int64_t> scope)
    : root_(&root), track_(scope) {
    const auto applyPending = [this](AutoFadeSettings &next) {
        const auto take = [this, &next](const juce::TextEditor &field, double AutoFadeSettings::*length) {
            if (field.getText() == autoFadeLengthText(settings_.*length))
                return;
            const auto typed = field.getText().retainCharacters("0123456789.").getDoubleValue();
            if (typed > 0. && std::isfinite(typed))
                next.*length = std::min(typed, 10000.);
        };
        take(in, &AutoFadeSettings::inMilliseconds);
        take(out, &AutoFadeSettings::outMilliseconds);
    };
    // Each switch writes its own field and leaves the other two as they are.
    const auto wire = [this, applyPending](juce::ToggleButton &button, bool AutoFadeSettings::*field) {
        button.onClick = [this, applyPending, &button, field] {
            auto next = settings_;
            applyPending(next);
            next.*field = button.getToggleState();
            commit(next);
        };
        addAndMakeVisible(button);
    };
    wire(fadeInSwitch, &AutoFadeSettings::fadeIn);
    wire(fadeOutSwitch, &AutoFadeSettings::fadeOut);
    wire(crossfadeSwitch, &AutoFadeSettings::crossfade);
    for (auto *box : {&in, &out}) {
        box->setJustification(juce::Justification::centred);
        box->setSelectAllWhenFocused(true);
        addAndMakeVisible(*box);
    }
    in.onReturnKey = in.onFocusLost = [this] { commitLength(in, &AutoFadeSettings::inMilliseconds); };
    out.onReturnKey = out.onFocusLost = [this] { commitLength(out, &AutoFadeSettings::outMilliseconds); };
    law.addItem("Equal power", 1);
    law.addItem("Equal gain", 2);
    law.onChange = [this, applyPending] {
        auto next = settings_;
        applyPending(next);
        next.law = law.getSelectedId() == 2 ? AutoFadeLaw::EqualGain : AutoFadeLaw::EqualPower;
        commit(next);
    };
    addAndMakeVisible(law);
    // A track back to the song's setting: its own row cleared, one step of Undo.
    useSong.onClick = [this] {
        if (auto *r = root_.getComponent(); r != nullptr && track_ && own_)
            r->submitEdits({setAutoFades(track_, std::nullopt)});
        refresh();
    };
    addChildComponent(useSong);
    useSong.setVisible(track_.has_value());
    setSize(kWidth, kHeight);
    refresh();
}
void AutoFadesPanel::refresh() {
    auto *r = root_.getComponent();
    if (r == nullptr)
        return;
    try {
        const auto configuration = readAutoFades(r->editStore());
        settings_ = track_ ? configuration.forTrack(*track_) : configuration.project;
        own_ = track_ && configuration.tracks.contains(*track_);
    } catch (const std::exception &) {
        settings_ = {};
        own_ = false;
    }
    fadeInSwitch.setToggleState(settings_.fadeIn, juce::dontSendNotification);
    fadeOutSwitch.setToggleState(settings_.fadeOut, juce::dontSendNotification);
    crossfadeSwitch.setToggleState(settings_.crossfade, juce::dontSendNotification);
    in.setText(autoFadeLengthText(settings_.inMilliseconds), false);
    out.setText(autoFadeLengthText(settings_.outMilliseconds), false);
    law.setSelectedId(settings_.law == AutoFadeLaw::EqualGain ? 2 : 1, juce::dontSendNotification);
    useSong.setEnabled(own_);
    repaint();
}
void AutoFadesPanel::commit(AutoFadeSettings next) {
    auto *r = root_.getComponent();
    if (r == nullptr)
        return;
    if (next != settings_)
        r->submitEdits({setAutoFades(track_, next)});
    refresh();
}
void AutoFadesPanel::commitLength(juce::TextEditor &field, double AutoFadeSettings::*length) {
    // The field still showing the value kept (Return, then the focus leaving it): nothing to commit.
    if (field.getText() == autoFadeLengthText(settings_.*length))
        return;
    auto raw = field.getText().trim();
    if (raw.endsWithIgnoreCase("ms"))
        raw = raw.dropLastCharacters(2).trimEnd();
    const auto typed = valueNumber(raw);
    auto next = settings_;
    if (typed && *typed > 0. && std::isfinite(*typed))
        next.*length = std::min(*typed, 10000.);
    commit(next);
}
void AutoFadesPanel::paint(juce::Graphics &g) {
    // The box: its title, the three switches, then the lengths and the law. The sheet's own marks (the
    // dot of an addition, its grey notes) are the sheet's, not the product's.
    const auto r = getLocalBounds().toFloat();
    g.setColour(look::panel);
    g.fillRoundedRectangle(r, 6.f);
    g.setColour(look::outline);
    g.drawRoundedRectangle(r.reduced(.5f), 6.f, 1.f);
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody, true));
    g.drawText("Auto Fades", 12, 8, 80, 16, juce::Justification::centredLeft);
    g.setColour(look::textDim);
    g.setFont(look::font(look::fontBody));
    g.drawText("In", 12, 61, 16, 18, juce::Justification::centredLeft);
    g.drawText("Out", 96, 61, 26, 18, juce::Justification::centredLeft);
}
void AutoFadesPanel::resized() {
    fadeInSwitch.setBounds(12, 33, 168, 18);
    fadeOutSwitch.setBounds(188, 33, 168, 18);
    crossfadeSwitch.setBounds(364, 33, 200, 18);
    useSong.setBounds(getWidth() - 212, 31, 200, 22);
    in.setBounds(30, 61, 58, 18);
    out.setBounds(124, 61, 58, 18);
    law.setBounds(192, 61, 110, 18);
}
namespace {
constexpr std::array<const char *, 6> kFadeShapeNames{"Linear", "Equal power", "Slow start", "Fast start", "S-curve",
                                                     "Steep S"};
double fadePresetValue(int index, double u) {
    const auto smooth = [](double t) { return t * t * (3. - 2. * t); };
    switch (index) {
    case 1: return std::sin(u * juce::MathConstants<double>::halfPi);
    case 2: return u * u;
    case 3: return 1. - (1. - u) * (1. - u);
    case 4: return smooth(u);
    case 5: return smooth(smooth(u));
    default: return u;
    }
}
std::pair<std::int64_t, const engine::ClipNode *> fadeEditorClipWithTrack(const engine::Snapshot &snapshot,
                                                                           std::int64_t id) {
    for (const auto &t : snapshot.tracks)
        if (t)
            for (const auto &c : t->clips)
                if (c && c->audio && c->id == id)
                    return {t->id, c.get()};
    return {0, nullptr};
}
const engine::ClipNode *fadeEditorClip(const engine::Snapshot &snapshot, std::int64_t id) {
    return fadeEditorClipWithTrack(snapshot, id).second;
}
std::int64_t fadeEditorAudibleEnd(AdiRootComponent *r, const std::optional<edit::TimeMap> &songTime,
                                  const engine::ClipNode &c) {
    auto end = c.posTicks + c.lengthTicks;
    if (!songTime || c.loopEnabled)
        return end;
    try {
        if (const auto limit = clip_edit::audioResizeLimit(r->editStore(), c.id, *songTime, false))
            end = std::min(end, limit->base == 0 ? limit->value : songTime->ticks(limit->value));
    } catch (const std::exception &) {
        // The edit itself judges the source when Done writes.
    }
    return end;
}
// "Shared across clips": the relations of the Arrangement's Set Fades, in its order.
constexpr std::array<std::pair<clip_edit::FadeRelation, const char *>, 5> kFadeSharing{{
    {clip_edit::FadeRelation::SameLength, "Same length"},
    {clip_edit::FadeRelation::Graded, "Graded by time"},
    {clip_edit::FadeRelation::SameShare, "Same share of each clip"},
    {clip_edit::FadeRelation::ToPointer, "To the pointer"},
    {clip_edit::FadeRelation::ToNextClip, "To the next clip"},
}};
juce::String fadeLengthText(double units, bool inBeats) {
    if (!inBeats)
        return juce::String(units, units >= 100. || units == std::floor(units) ? 0 : 1) + " ms";
    auto text = juce::String(units, 3);
    while (text.containsChar('.') && (text.endsWithChar('0') || text.endsWithChar('.'))) {
        const bool point = text.endsWithChar('.');
        text = text.dropLastCharacters(1);
        if (point)
            break;
    }
    return text + (units == 1. ? " beat" : " beats");
}
} // namespace
FadeBendSlider::FadeBendSlider() {
    setSliderStyle(juce::Slider::LinearHorizontal);
    setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    setSliderRange(*this, -100., 100., 1.);
    setValue(0., juce::dontSendNotification);
    enableValueEdits(0., 1.);
    setTitle("Curve");
}
void FadeBendSlider::paint(juce::Graphics &g) {
    // The sheet's slider: a dark track, lit in the accent from its start to a round thumb.
    const float from = static_cast<float>(getPositionOfValue(getMinimum()));
    const float to = static_cast<float>(getPositionOfValue(getMaximum()));
    const float at = static_cast<float>(getPositionOfValue(getValue()));
    const float middle = static_cast<float>(getHeight()) / 2.f;
    g.setColour(look::frame);
    g.fillRoundedRectangle(from, middle - 3.f, to - from, 6.f, 3.f);
    g.setColour(isEnabled() ? look::accent : look::textFaint);
    g.fillRoundedRectangle(from, middle - 3.f, std::max(0.f, at - from), 6.f, 3.f);
    g.setColour(look::textBright);
    g.fillEllipse(at - 6.f, middle - 6.f, 12.f, 12.f);
}
engine::FadeShape FadeEditorPanel::preset(int index) {
    engine::FadeShape points{{0., 0., 0.}};
    if (index != 0)
        for (const double u : {.125, .25, .375, .5, .625, .75, .875})
            points.push_back({u, std::clamp(fadePresetValue(index, u), 0., 1.), 0.});
    points.push_back({1., 1., 0.});
    return points;
}
engine::FadeShape FadeEditorPanel::crossfadeLaw(bool equalPower) {
    // Equal gain: two straight lines that always add up to full level. Equal power: the engine's equal
    // power curve (the square root, whose squares add up to one), as points.
    if (!equalPower)
        return preset(0);
    engine::FadeShape points{{0., 0., 0.}};
    for (const double u : {1. / 64., 1. / 32., 1. / 16., .125, .1875, .25, .375, .5, .625, .75, .875})
        points.push_back({u, std::sqrt(u), 0.});
    points.push_back({1., 1., 0.});
    return points;
}
FadeEditorPanel::FadeEditorPanel(AdiRootComponent &root, std::vector<std::int64_t> clips, bool in,
                                 std::optional<std::int64_t> pointer)
    : root_(&root), clips_(std::move(clips)), pointer_(pointer.value_or(root.arrangement.geometry.selection.insert)) {
    for (auto *button : {&fadeInTab, &fadeOutTab, &crossfadeTab, &cancel, &doneButton, &savePreset, &deletePreset, &makeStart})
        addAndMakeVisible(*button);
    fadeInTab.onClick = [this] { setSide(true); };
    fadeOutTab.onClick = [this] { setSide(false); };
    crossfadeTab.onClick = [this] { showCrossfade(); };
    cancel.onClick = [this] {
        if (onClose)
            onClose();
    };
    doneButton.onClick = [this] {
        if (done() && onClose)
            onClose();
    };
    // Length, typed in its unit; the unit chooser says the same length again in the other unit.
    lengthBox.setTitle("Length");
    lengthBox.setJustification(juce::Justification::centred);
    lengthBox.setSelectAllWhenFocused(true);
    lengthBox.onReturnKey = lengthBox.onFocusLost = [this] { commitLength(); }; // only a changed text
    addAndMakeVisible(lengthBox);
    lengthUnit.setTitle("Length unit");
    lengthUnit.addItem("ms", 1);
    lengthUnit.addItem("beats", 2);
    lengthUnit.setSelectedId(1, juce::dontSendNotification);
    lengthUnit.onChange = [this] {
        const bool toBeats = lengthUnit.getSelectedId() == 2;
        if (toBeats == beats_)
            return;
        commitLength();
        bool forward = true;
        const auto anchor = anchorTick(forward);
        if (lengthTyped_ && !crossfade_) {
            const auto ticks = ticksOf(typedLength_, anchor, forward);
            beats_ = toBeats;
            typedLength_ = unitsOf(ticks, anchor, forward);
        }
        beats_ = toBeats;
        showLength();
    };
    addAndMakeVisible(lengthUnit);
    sharingChooser.setTitle("Shared across clips");
    for (std::size_t i = 0; i < kFadeSharing.size(); ++i)
        sharingChooser.addItem(kFadeSharing[i].second, static_cast<int>(i) + 1);
    sharingChooser.setSelectedId(1, juce::dontSendNotification);
    addAndMakeVisible(sharingChooser);
    // The Curve slider bends the whole curve in hand, right louder: a curve of two points by its one
    // stretch's bend, any other by raising or lowering every point between its fixed ends alike. Each move
    // bends the curve the slider's gesture started from, so the slider back at its start gives that curve back
    // exactly, and a curve given back is not chosen by it.
    bendSlider.enableDragEscape();
    bendSlider.onDragStart = [this] {
        shapeAtPress_ = held();
        if (crossfade_) otherAtPress_ = outInHand_ ? crossIn_ : crossOut_;
        chosenAtPress_ = shapeChosen_;
        touchedAtPress_ = crossTouched_;
    };
    bendSlider.onDragEnd = [this] {
        if (!bendSlider.isCancellingDrag()) return;
        held() = shapeAtPress_;
        if (crossfade_) (outInHand_ ? crossIn_ : crossOut_) = otherAtPress_;
        shapeChosen_ = chosenAtPress_;
        crossTouched_ = touchedAtPress_;
        bend_ = bendSlider.getValue();
        repaint();
    };
    bendSlider.onValueChange = [this] {
        auto &curve = held();
        const double wanted = bendSlider.getValue();
        if (!bendStart_)
            bendStart_ = BendStart{curve, bend_, shapeChosen_};
        const auto &start = *bendStart_;
        curve = start.shape;
        if (wanted != start.value) {
            if (curve.size() == 2) {
                curve.front().tension = std::clamp(-wanted / 100., -1., 1.);
            } else {
                const double power = std::pow(2., -(wanted - start.value) / 40.);
                for (std::size_t i = 1; i + 1 < curve.size(); ++i)
                    curve[i].gain = std::clamp(std::pow(curve[i].gain, power), 0., 1.);
            }
        }
        bend_ = wanted;
        markShapeChanged();
        if (!crossfade_)
            shapeChosen_ = start.chosen || curve != start.shape;
        repaint();
    };
    bendSlider.setInputSettingsSource([this]() -> const settings::AppSettings & { return root_->commandSettings(); });
    addAndMakeVisible(bendSlider);
    presetChooser.setTitle("Presets");
    presetChooser.setEditableText(true);
    presetChooser.setTextWhenNothingSelected("Saved fades");
    presetChooser.onChange = [this] {
        if (presetChooser.getText().trim() != replacing_)
            withdrawReplace(); // another name: the question about the taken one is withdrawn
        auto *r = root_.getComponent();
        if (r == nullptr || r->fadePresets == nullptr || presetChooser.getSelectedId() <= 0)
            return;
        if (const auto *saved = r->fadePresets->find(presetChooser.getText().toStdString()))
            applyPreset(*saved);
    };
    addAndMakeVisible(presetChooser);
    savePreset.onClick = [this] {
        if (!presetsWritable())
            return;
        auto *r = root_.getComponent();
        if (r == nullptr)
            return;
        const auto name = presetChooser.getText().trim();
        if (name.isEmpty()) {
            r->say("Type a name for this fade in the presets' chooser, then Save.");
            return;
        }
        // A name already kept is asked about first, as the Export page's presets are: Save turns to Replace,
        // and a second press replaces it; another name withdraws the question.
        if (r->fadePresets->find(name.toStdString()) != nullptr && replacing_ != name) {
            replacing_ = name;
            savePreset.setButtonText("Replace");
            r->say("A saved fade is already called \"" + name.toStdString() + "\". Press Replace to replace it.");
            return;
        }
        commitLength();
        r->fadePresets->put(name.toStdString(), currentFade());
        if (r->onFadePresetsChanged)
            r->onFadePresetsChanged();
        fillPresets();
        presetChooser.setText(name, juce::dontSendNotification);
    };
    deletePreset.onClick = [this] {
        auto *r = root_.getComponent();
        if (!presetsWritable() || r == nullptr || !r->fadePresets->erase(presetChooser.getText().trim().toStdString()))
            return;
        if (r->onFadePresetsChanged)
            r->onFadePresetsChanged();
        fillPresets();
    };
    makeStart.onClick = [this] {
        if (!presetsWritable())
            return;
        auto *r = root_.getComponent();
        if (r == nullptr)
            return;
        commitLength();
        r->fadePresets->setStart(currentFade());
        if (r->onFadePresetsChanged)
            r->onFadePresetsChanged();
        r->say("New fades start from this fade.");
    };
    // The Crossfade tab's switches, as the sheet sets them: equal power, lengths not linked, mirrored, the cut
    // slid by a drag across the picture.
    equalPowerSwitch.setToggleState(true, juce::dontSendNotification);
    mirrorSwitch.setToggleState(true, juce::dontSendNotification);
    slideSwitch.setToggleState(true, juce::dontSendNotification);
    equalPowerSwitch.onClick = [this] {
        crossIn_ = crossOut_ = crossfadeLaw(equalPowerSwitch.getToggleState());
        bend_ = 0;
        shapeChanged();
    };
    linkSwitch.onClick = [this] {
        commitLength();
        if (linkSwitch.getToggleState()) {
            if (outInHand_)
                inTicks_ = outTicks_;
            else
                outTicks_ = inTicks_;
            crossTouched_ = true;
            clampCut();
            showLength();
        }
        repaint();
    };
    mirrorSwitch.onClick = [this] {
        if (mirrorSwitch.getToggleState())
            shapeChanged();
    };
    for (auto *crossSwitch : {&equalPowerSwitch, &linkSwitch, &mirrorSwitch, &slideSwitch})
        addAndMakeVisible(*crossSwitch);
    setWantsKeyboardFocus(true);
    setSize(kWidth, kHeight);
    findPairs();
    setSide(in);
    fillPresets();
}
void FadeEditorPanel::findPairs() {
    // Two selected audio clips on one lane, the later starting inside the earlier: the overlap left to
    // crossfade, past the earlier's fade in and before the later's fade out. At a cut,
    // ask the edit for its actual source-limited overlap (ADR-0273 d7).
    pairs_.clear();
    touching_ = false;
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    if (!now)
        return;
    // Where each clip's audio ends, as prepareCrossfade reads it: a crossfade never reaches past it.
    std::optional<edit::TimeMap> songTime;
    try {
        songTime.emplace(r->editStore().db());
    } catch (const std::exception &) {
    }
    const auto audibleEndOf = [r, &songTime](const engine::ClipNode &c) {
        return fadeEditorAudibleEnd(r, songTime, c);
    };
    for (const auto &t : now->tracks) {
        if (!t)
            continue;
        std::vector<const engine::ClipNode *> chosen;
        for (const auto &c : t->clips)
            if (c && c->audio && c->lengthTicks > 0 && std::ranges::find(clips_, c->id) != clips_.end())
                chosen.push_back(c.get());
        std::ranges::sort(chosen, {}, [](const engine::ClipNode *c) {
            return std::tuple{c->laneId.value_or(-1), c->posTicks, c->posTicks + c->lengthTicks, c->id};
        });
        std::optional<clip_edit::CrossfadePlan> joined;
        const auto hasTouching = [&] {
            for (std::size_t i = 1; i < chosen.size(); ++i)
                if (chosen[i - 1]->laneId == chosen[i]->laneId &&
                    chosen[i]->posTicks == chosen[i - 1]->posTicks + chosen[i - 1]->lengthTicks)
                    return true;
            return false;
        }();
        if (hasTouching) {
            std::vector<std::int64_t> trackIds;
            trackIds.reserve(chosen.size());
            for (const auto *c : chosen)
                trackIds.push_back(c->id);
            joined = clip_edit::prepareCrossfade(r->editStore(), trackIds, {}, 1, {}, r->editRate());
        }
        for (std::size_t i = 1; i < chosen.size(); ++i) {
            const auto &earlier = *chosen[i - 1];
            const auto &later = *chosen[i];
            if (earlier.laneId != later.laneId)
                continue;
            const auto earlierEnd = earlier.posTicks + earlier.lengthTicks, laterEnd = later.posTicks + later.lengthTicks;
            if (later.posTicks > earlierEnd)
                continue;
            if (later.posTicks == earlierEnd) {
                const clip_edit::CrossfadePlan::Join *match = nullptr;
                if (joined && joined->ok) {
                    const auto found = std::ranges::find_if(joined->opened, [&](const auto &join) {
                        return join.left == earlier.id && join.right == later.id;
                    });
                    if (found != joined->opened.end())
                        match = &*found;
                }
                if (match) {
                    pairs_.push_back({earlier.id, later.id, {match->beginTicks, match->endTicks},
                                      t->id, earlier.laneId, earlier.posTicks, earlierEnd, later.posTicks, laterEnd, true});
                } else touching_ = true;
                continue;
            }
            // The room prepareCrossfade leaves: past the earlier's fade in and its last loop restart, before
            // the later's fade out and its first loop restart, and where both clips still have audio.
            const Ramp window{std::max(later.posTicks, earlierEnd - fadePeakLimit(earlier, false)),
                              std::min({earlierEnd, laterEnd, later.posTicks + fadePeakLimit(later, true),
                                        audibleEndOf(earlier), audibleEndOf(later)})};
            if (window.end > window.begin)
                pairs_.push_back({earlier.id, later.id, window,
                                  t->id, earlier.laneId, earlier.posTicks, earlierEnd, later.posTicks, laterEnd, false});
        }
    }
    if (pairs_.empty())
        return;
    // The first pair's crossfade as it is, where both ramps already lie in the overlap; else the whole
    // overlap at equal power, meeting in its middle.
    const auto &first = pairs_.front();
    const auto *earlier = fadeEditorClip(*now, first.earlier);
    const auto *later = fadeEditorClip(*now, first.later);
    if (earlier == nullptr || later == nullptr)
        return;
    const auto outHandles = fadeHandles(*earlier, false), inHandles = fadeHandles(*later, true);
    const auto earlierEnd = earlier->posTicks + earlier->lengthTicks;
    const Ramp outRamp{earlierEnd - outHandles.peakTicks, earlierEnd - outHandles.zeroTicks};
    const Ramp inRamp{later->posTicks + inHandles.zeroTicks, later->posTicks + inHandles.peakTicks};
    const auto inside = [&first](Ramp ramp) {
        return ramp.end > ramp.begin && ramp.begin >= first.window.begin && ramp.end <= first.window.end;
    };
    const auto own = [](const engine::ClipNode &c, std::size_t side) {
        return c.manualFadeShapes && (*c.manualFadeShapes)[side].size() >= 2 ? std::optional((*c.manualFadeShapes)[side])
                                                                               : std::nullopt;
    };
    crossExisted_ = earlierEnd > later->posTicks && inside(outRamp) && inside(inRamp);
    const bool power = !crossExisted_ || later->fadeInCurve != 1;
    equalPowerSwitch.setToggleState(power, juce::dontSendNotification);
    if (crossExisted_) {
        outTicks_ = outRamp.end - outRamp.begin;
        inTicks_ = inRamp.end - inRamp.begin;
        cut_ = inRamp.begin + inTicks_ / 2;
        // Each ramp where it is: the fade out may be centred elsewhere than the fade in.
        outShift_ = outRamp.begin + outTicks_ / 2 - cut_;
        crossIn_ = own(*later, 0).value_or(crossfadeLaw(power));
        crossOut_ = own(*earlier, 1).value_or(crossfadeLaw(power));
        mirrorSwitch.setToggleState(crossIn_ == crossOut_, juce::dontSendNotification);
    } else {
        inTicks_ = outTicks_ = first.window.end - first.window.begin;
        cut_ = first.window.begin + inTicks_ / 2;
        outShift_ = 0;
        crossIn_ = crossOut_ = crossfadeLaw(true);
    }
    clampCut();
    crossRead_ = crossfadeState();
}
FadeEditorPanel::CrossfadeState FadeEditorPanel::crossfadeState() const {
    return {inTicks_, outTicks_, cut_, outShift_, crossIn_, crossOut_, equalPowerSwitch.getToggleState()};
}
FadeEditorPanel::Ramp FadeEditorPanel::crossfadeWindow() const noexcept {
    return pairs_.empty() ? Ramp{} : pairs_.front().window;
}
FadeEditorPanel::Ramp FadeEditorPanel::crossfadeRamp(bool in) const noexcept {
    const auto ticks = in ? inTicks_ : outTicks_;
    const auto centre = in ? cut_ : cut_ + outShift_;
    return {centre - ticks / 2, centre - ticks / 2 + ticks};
}
void FadeEditorPanel::clampCut() {
    // Never longer than the overlap (ADR-0273 d7), and the cut where both ramps fit in it.
    const auto window = crossfadeWindow();
    const auto span = window.end - window.begin;
    if (span <= 0)
        return;
    inTicks_ = std::clamp(inTicks_, std::int64_t{1}, span);
    outTicks_ = std::clamp(outTicks_, std::int64_t{1}, span);
    // Each ramp keeps its own centre where it fits.
    const auto inCentre = std::clamp(cut_, window.begin + inTicks_ / 2, window.end - (inTicks_ - inTicks_ / 2));
    const auto outCentre =
        std::clamp(cut_ + outShift_, window.begin + outTicks_ / 2, window.end - (outTicks_ - outTicks_ / 2));
    cut_ = inCentre;
    outShift_ = outCentre - inCentre;
}
void FadeEditorPanel::setSide(bool in) {
    // Each side keeps its own edits while the editor is open: the side left is kept, the side shown is
    // what it was left as, or the curve it starts from. From the Crossfade tab the side was kept already.
    if (!opened_) {
        for (const bool side : {true, false}) {
            auto &edit = sideEdits_[side ? 0 : 1];
            edit.start = edit.shape = startingShape(side);
        }
        opened_ = true;
    } else {
        commitLength();
        if (!crossfade_)
            keepSide();
    }
    crossfade_ = false;
    in_ = in;
    restoreSide(in);
    showTab();
}
void FadeEditorPanel::keepSide() {
    auto &edit = sideEdits_[in_ ? 0 : 1];
    edit.shape = shape_;
    edit.chosen = shapeChosen_;
    edit.typedLength = typedLength_;
    edit.lengthTyped = lengthTyped_;
    edit.beats = beats_;
    edit.sharing = sharingChooser.getSelectedId();
}
void FadeEditorPanel::restoreSide(bool in) {
    const auto &edit = sideEdits_[in ? 0 : 1];
    shape_ = edit.shape;
    shapeChosen_ = edit.chosen;
    sharingChooser.setSelectedId(edit.sharing, juce::dontSendNotification); // each side its own sharing
    lengthTyped_ = edit.lengthTyped;
    typedLength_ = edit.typedLength;
    if (lengthTyped_ && edit.beats != beats_) {
        // Typed in the other unit: the same length said again in the unit shown.
        bool forward = true;
        const auto anchor = anchorTick(forward);
        const bool shown = beats_;
        beats_ = edit.beats;
        const auto ticks = ticksOf(typedLength_, anchor, forward);
        beats_ = shown;
        typedLength_ = unitsOf(ticks, anchor, forward);
    }
}
bool FadeEditorPanel::showCrossfade() {
    auto *r = root_.getComponent();
    if (pairs_.empty() && !touching_) {
        if (r != nullptr)
            r->say("Select two overlapping audio clips on one track to crossfade.");
        return false;
    }
    if (pairs_.empty() && r != nullptr)
        r->say("The selected clips only touch. A crossfade needs overlapping audio.");
    if (opened_) {
        commitLength();
        if (!crossfade_)
            keepSide(); // the fade side shown keeps its edits while the Crossfade tab is shown
    }
    crossfade_ = true;
    showTab();
    return true;
}
void FadeEditorPanel::showTab() {
    fadeInTab.setToggleState(!crossfade_ && in_, juce::dontSendNotification);
    fadeOutTab.setToggleState(!crossfade_ && !in_, juce::dontSendNotification);
    crossfadeTab.setToggleState(crossfade_, juce::dontSendNotification);
    crossfadeTab.setEnabled(!pairs_.empty() || touching_);
    for (auto *crossSwitch : {&equalPowerSwitch, &linkSwitch, &mirrorSwitch, &slideSwitch}) {
        crossSwitch->setVisible(crossfade_);
        crossSwitch->setEnabled(!pairs_.empty());
    }
    sharingChooser.setEnabled(!crossfade_);
    dragging_.reset();
    slidingFrom_.reset();
    bending_ = false;
    bend_ = 0;
    syncBend();
    showLength();
}
const engine::FadeShape &FadeEditorPanel::shape() const noexcept {
    return crossfade_ ? (outInHand_ ? crossOut_ : crossIn_) : shape_;
}
engine::FadeShape &FadeEditorPanel::held() noexcept {
    return crossfade_ ? (outInHand_ ? crossOut_ : crossIn_) : shape_;
}
void FadeEditorPanel::setShape(engine::FadeShape points) {
    held() = std::move(points);
    bend_ = 0;
    shapeChanged();
}
void FadeEditorPanel::shapeChanged() {
    markShapeChanged();
    syncBend();
}
void FadeEditorPanel::markShapeChanged() {
    // A fade side's curve acted on is chosen: Done gives it to every selected clip whose curve differs.
    if (!crossfade_)
        shapeChosen_ = true;
    // Mirror: the other curve of a crossfade follows the one drawn.
    if (crossfade_) {
        crossTouched_ = true;
        if (mirrorSwitch.getToggleState())
            (outInHand_ ? crossIn_ : crossOut_) = held();
    }
}
void FadeEditorPanel::syncBend() {
    // The slider shows the bend: a two-point curve's own, else what the slider last gave it. The curve was
    // changed otherwise than by the slider, or another taken in hand: the slider's next move starts from it.
    bendStart_.reset();
    const auto &curve = shape();
    if (curve.size() == 2)
        bend_ = std::round(-curve.front().tension * 100.);
    bendSlider.setValue(bend_, juce::dontSendNotification);
    repaint();
}
engine::FadeShape FadeEditorPanel::startingShape(bool in) const {
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    return clipShape(now && !clips_.empty() ? fadeEditorClip(*now, clips_.front()) : nullptr, in);
}
engine::FadeShape FadeEditorPanel::clipShape(const engine::ClipNode *clip, bool in) const {
    if (clip == nullptr)
        return preset(0);
    if (clip->manualFadeShapes && (*clip->manualFadeShapes)[in ? 0 : 1].size() >= 2)
        return (*clip->manualFadeShapes)[in ? 0 : 1];
    // No fade on this side yet: the one Done would make starts from the fade new fades start from.
    if (auto *r = root_.getComponent(); r != nullptr && fadeHandles(*clip, in).peakTicks == 0)
        if (auto chosenShape = r->arrangement.chosenNewFadeShape())
            return std::move(*chosenShape);
    const auto curve = in ? clip->fadeInCurve : clip->fadeOutCurve;
    const auto tension = in ? clip->fadeInTension : clip->fadeOutTension;
    if (curve == 1 && !tension)
        return preset(0);
    // The curve it plays, as points that can be moved.
    engine::FadeShape points{{0., 0., 0.}};
    for (const double u : {.125, .25, .375, .5, .625, .75, .875})
        points.push_back({u, std::clamp(engine::clipFadeShape(u, curve, tension), 0., 1.), 0.});
    points.push_back({1., 1., 0.});
    return points;
}
double FadeEditorPanel::valueFor(bool out, double position) const {
    const auto &curve = crossfade_ ? (out ? crossOut_ : crossIn_) : shape_;
    return engine::clipFadeShape(position, std::int64_t{1}, std::nullopt, std::span<const engine::FadeShapePoint>(curve));
}
double FadeEditorPanel::positionFor(bool out, float x) const {
    const auto area = curveArea();
    const double u = std::clamp(static_cast<double>((x - area.getX()) / area.getWidth()), 0., 1.);
    if (!crossfade_)
        return in_ ? u : 1. - u;
    const auto window = crossfadeWindow();
    const auto ramp = crossfadeRamp(!out);
    if (window.end <= window.begin || ramp.end <= ramp.begin)
        return 0.;
    const double tick = static_cast<double>(window.begin) + u * static_cast<double>(window.end - window.begin);
    const double length = static_cast<double>(ramp.end - ramp.begin);
    return std::clamp(out ? (static_cast<double>(ramp.end) - tick) / length : (tick - static_cast<double>(ramp.begin)) / length,
                      0., 1.);
}
float FadeEditorPanel::fractionFor(bool out, double position) const {
    if (!crossfade_)
        return static_cast<float>(in_ ? position : 1. - position);
    const auto window = crossfadeWindow();
    const auto ramp = crossfadeRamp(!out);
    if (window.end <= window.begin)
        return 0.f;
    const double length = static_cast<double>(ramp.end - ramp.begin);
    const double tick = out ? static_cast<double>(ramp.end) - position * length : static_cast<double>(ramp.begin) + position * length;
    return static_cast<float>((tick - static_cast<double>(window.begin)) / static_cast<double>(window.end - window.begin));
}
float FadeEditorPanel::gainY(double gain) const {
    const auto area = curveArea();
    return area.getY() + 8.f + (area.getHeight() - 16.f) * static_cast<float>(1. - gain);
}
juce::Point<float> FadeEditorPanel::pointOnScreen(const engine::FadeShapePoint &point) const {
    const auto area = curveArea();
    return {area.getX() + area.getWidth() * fractionFor(outHeld(), point.position), gainY(point.gain)};
}
float FadeEditorPanel::lineY(float x) const { return gainY(valueFor(outHeld(), positionFor(outHeld(), x))); }
float FadeEditorPanel::crossfadeLineY(bool in, float x) const { return gainY(valueFor(!in, positionFor(!in, x))); }
juce::Point<float> FadeEditorPanel::crossfadePoint(bool in, const engine::FadeShapePoint &point) const {
    const auto area = curveArea();
    return {area.getX() + area.getWidth() * fractionFor(!in, point.position), gainY(point.gain)};
}
juce::Rectangle<float> FadeEditorPanel::tileArea(int index) const {
    const float columnX = 16.f + 718.f, columnWidth = static_cast<float>(kWidth) - columnX - 16.f;
    const float tileWidth = (columnWidth - 16.f) / 3.f;
    return {columnX + static_cast<float>(index % 3) * (tileWidth + 8.f),
            curveArea().getY() + 22.f + static_cast<float>(index / 3) * 74.f, tileWidth, 64.f};
}
clip_edit::FadeRelation FadeEditorPanel::sharingOf(std::size_t side) const noexcept {
    // The side shown on a fade tab is the chooser's; the other side (or both, on the Crossfade tab) as kept.
    if (!crossfade_ && (side == 0) == in_)
        return sharing();
    const auto chosen = sideEdits_[side].sharing;
    return chosen >= 1 && chosen <= static_cast<int>(kFadeSharing.size())
               ? kFadeSharing[static_cast<std::size_t>(chosen - 1)].first
               : clip_edit::FadeRelation::SameLength;
}
clip_edit::FadeRelation FadeEditorPanel::sharing() const noexcept {
    const auto chosen = sharingChooser.getSelectedId();
    return chosen >= 1 && chosen <= static_cast<int>(kFadeSharing.size())
               ? kFadeSharing[static_cast<std::size_t>(chosen - 1)].first
               : clip_edit::FadeRelation::SameLength;
}
std::int64_t FadeEditorPanel::anchorTick(bool &forward) const {
    forward = true;
    if (crossfade_)
        return crossfadeWindow().begin;
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    const auto *clip = now && !clips_.empty() ? fadeEditorClip(*now, clips_.front()) : nullptr;
    if (clip == nullptr)
        return 0;
    forward = in_;
    return in_ ? clip->posTicks : clip->posTicks + clip->lengthTicks;
}
double FadeEditorPanel::unitsOf(std::int64_t ticks, std::int64_t anchor, bool forward) const {
    constexpr double perBeat = static_cast<double>(textproj::kPPQ);
    if (beats_)
        return static_cast<double>(ticks) / perBeat;
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    if (!now || !now->tempo)
        return static_cast<double>(ticks) / perBeat * 500.;
    const auto &tempo = *now->tempo;
    const double seconds = forward ? tempo.ticksToSeconds(anchor + ticks) - tempo.ticksToSeconds(anchor)
                                   : tempo.ticksToSeconds(anchor) - tempo.ticksToSeconds(std::max<std::int64_t>(0, anchor - ticks));
    return seconds * 1000.;
}
std::int64_t FadeEditorPanel::ticksOf(double units, std::int64_t anchor, bool forward) const {
    constexpr double perBeat = static_cast<double>(textproj::kPPQ);
    if (beats_)
        return static_cast<std::int64_t>(std::llround(units * perBeat));
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    if (!now || !now->tempo)
        return static_cast<std::int64_t>(std::llround(units / 500. * perBeat));
    const auto &tempo = *now->tempo;
    const double from = tempo.ticksToSeconds(anchor);
    return forward ? tempo.secondsToTicks(from + units / 1000.) - anchor
                   : anchor - tempo.secondsToTicks(std::max(0., from - units / 1000.));
}
std::int64_t FadeEditorPanel::lengthTicks() const {
    if (crossfade_)
        return outHeld() ? outTicks_ : inTicks_;
    bool forward = true;
    const auto anchor = anchorTick(forward);
    if (lengthTyped_)
        return ticksOf(typedLength_, anchor, forward);
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    const auto *clip = now && !clips_.empty() ? fadeEditorClip(*now, clips_.front()) : nullptr;
    return clip ? fadeHandles(*clip, in_).peakTicks : 0;
}
void FadeEditorPanel::showLength() {
    bool forward = true;
    const auto anchor = anchorTick(forward);
    const double units = !crossfade_ && lengthTyped_ ? typedLength_ : unitsOf(lengthTicks(), anchor, forward);
    lengthShown_ = fadeLengthText(units, beats_);
    lengthBox.setText(lengthShown_, false);
    lengthUnit.setSelectedId(beats_ ? 2 : 1, juce::dontSendNotification);
}
void FadeEditorPanel::commitLength(bool evenUnchanged) {
    // Focus leaving the box calls this too: the length shown, untouched, is no length typed.
    if (!evenUnchanged && lengthBox.getText().trim() == lengthShown_.trim())
        return;
    auto raw = lengthBox.getText().trim();
    for (const char *unit : {"beats", "beat", "ms"})
        if (raw.endsWithIgnoreCase(unit)) {
            raw = raw.dropLastCharacters(static_cast<int>(std::string_view(unit).size())).trimEnd();
            break;
        }
    const auto parsed = valueNumber(raw);
    const double typed = parsed ? *parsed : 0.;
    // A minus sign is not a length (it is not dropped to make one).
    if (lengthBox.getText().containsChar('-') || !parsed || !(typed > 0.) || !std::isfinite(typed) || typed > 1e7) {
        showLength(); // not a length: the box says the one there is
        return;
    }
    if (!crossfade_) {
        typedLength_ = typed;
        lengthTyped_ = true;
    } else if (!pairs_.empty()) {
        bool forward = true;
        const auto anchor = anchorTick(forward);
        const auto window = crossfadeWindow();
        const auto wanted = ticksOf(typed, anchor, forward);
        const auto ticks = std::clamp(wanted, std::int64_t{1}, window.end - window.begin);
        if (wanted > ticks)
            if (auto *r = root_.getComponent())
                r->say("A crossfade is never longer than the overlap: it fills the overlap.");
        const auto inBefore = inTicks_, outBefore = outTicks_, cutBefore = cut_, shiftBefore = outShift_;
        if (linkSwitch.getToggleState())
            inTicks_ = outTicks_ = ticks;
        else
            (outInHand_ ? outTicks_ : inTicks_) = ticks;
        clampCut();
        // Touched only by a length that changes the crossfade: the one it has, typed again, changes nothing.
        crossTouched_ = crossTouched_ || inTicks_ != inBefore || outTicks_ != outBefore || cut_ != cutBefore ||
                        outShift_ != shiftBefore;
    }
    showLength();
    repaint();
}
FadePreset FadeEditorPanel::currentFade() const {
    bool forward = true;
    const auto anchor = anchorTick(forward);
    const double units = !crossfade_ && lengthTyped_ ? typedLength_ : unitsOf(lengthTicks(), anchor, forward);
    return {shape(), units, beats_ ? "beats" : "ms"};
}
void FadeEditorPanel::applyPreset(const FadePreset &saved) {
    setShape(saved.shape);
    if (saved.length > 0.) {
        beats_ = saved.unit == "beats";
        lengthBox.setText(fadeLengthText(saved.length, beats_), false);
        commitLength(true); // a saved fade's length is chosen, even where it reads as the one shown
    }
}
bool FadeEditorPanel::presetsWritable() {
    auto *r = root_.getComponent();
    if (r == nullptr || r->fadePresets == nullptr)
        return false;
    if (r->fadePresets->unreadable()) {
        r->say(FadePresets::kUnreadableRefusal);
        return false;
    }
    return true;
}
void FadeEditorPanel::withdrawReplace() {
    replacing_.clear();
    savePreset.setButtonText("Save");
}
void FadeEditorPanel::fillPresets() {
    withdrawReplace();
    presetChooser.clear(juce::dontSendNotification);
    auto *r = root_.getComponent();
    const bool kept = r != nullptr && r->fadePresets != nullptr;
    for (auto *control : std::initializer_list<juce::Component *>{&presetChooser, &savePreset, &deletePreset, &makeStart})
        control->setEnabled(kept);
    if (!kept)
        return;
    const auto names = r->fadePresets->names();
    for (std::size_t i = 0; i < names.size(); ++i)
        presetChooser.addItem(juce::String::fromUTF8(names[i].c_str()), static_cast<int>(i) + 1);
}
void FadeEditorPanel::mouseDown(const juce::MouseEvent &e) {
    dragging_.reset();
    slidingFrom_.reset();
    bending_ = false;
    dragCancelled_ = false;
    pastSlop_ = false;
    touchedAtPress_ = crossTouched_;
    chosenAtPress_ = shapeChosen_;
    if (isShowing())
        grabKeyboardFocus();
    for (int i = 0; i < 6; ++i)
        if (tileArea(i).contains(e.position)) {
            setShape(preset(i));
            return;
        }
    if (!curveArea().expanded(6.f).contains(e.position))
        return;
    if (crossfade_) {
        if (pairs_.empty())
            return;
        // The curve nearer the press is taken in hand; away from both, a drag slides the cut.
        const auto distanceTo = [this, &e](bool curveIn) {
            float best = std::abs(e.position.y - crossfadeLineY(curveIn, e.position.x));
            for (const auto &point : crossfadeShape(curveIn))
                best = std::min(best, e.position.getDistanceFrom(crossfadePoint(curveIn, point)));
            return best;
        };
        const float toIn = distanceTo(true), toOut = distanceTo(false);
        if (std::min(toIn, toOut) > 8.f) {
            if (slideSwitch.getToggleState() && slideSwitch.isEnabled()) {
                slidingFrom_ = cut_;
                slideX_ = e.position.x;
            }
            return;
        }
        if (outInHand_ != (toOut < toIn)) {
            commitLength();
            outInHand_ = toOut < toIn;
            bend_ = 0;
            showLength();
            syncBend();
        }
    }
    auto &curve = held();
    shapeAtPress_ = curve;
    otherAtPress_ = crossfade_ ? (outInHand_ ? crossIn_ : crossOut_) : engine::FadeShape{};
    std::optional<std::size_t> hit;
    float nearest = 8.f;
    for (std::size_t i = 0; i < curve.size(); ++i)
        if (const auto d = e.position.getDistanceFrom(pointOnScreen(curve[i])); d < nearest) {
            nearest = d;
            hit = i;
        }
    const bool interior = hit && *hit > 0 && *hit + 1 < curve.size();
    if (interior) {
        if (e.getNumberOfClicks() >= 2) {
            curve.erase(curve.begin() + static_cast<std::ptrdiff_t>(*hit));
            shapeChanged();
            return;
        }
        dragging_ = hit;
        pointAtPress_ = curve[*hit];
        return;
    }
    if (hit || std::abs(e.position.y - lineY(e.position.x)) > 5.f)
        return; // an end point is fixed: silence and full level
    const double at = positionAt(e.position.x);
    const auto after = std::ranges::upper_bound(curve, at, {}, &engine::FadeShapePoint::position);
    if (after == curve.begin() || after == curve.end())
        return;
    if (!(at > std::prev(after)->position && at < after->position)) {
        // Past the ramp, where the line lies flat at silence or full level: no point goes there. On the
        // Crossfade tab a drag from there slides the cut, as one away from both curves.
        if (crossfade_ && slideSwitch.getToggleState() && slideSwitch.isEnabled()) {
            slidingFrom_ = cut_;
            slideX_ = e.position.x;
        }
        return;
    }
    if (e.mods.isAltDown()) {
        // The stretch between two points bends; up is louder.
        bending_ = true;
        dragging_ = static_cast<std::size_t>(after - curve.begin()) - 1;
        tensionFrom_ = curve[*dragging_].tension;
        fromY_ = e.position.y;
        const double step = tensionFrom_ > 0. ? -.25 : .25, plain = valueAt(at);
        curve[*dragging_].tension = tensionFrom_ + step;
        bendSign_ = (valueAt(at) - plain) * step >= 0. ? 1. : -1.;
        curve[*dragging_].tension = tensionFrom_;
        pointAtPress_ = curve[*dragging_];
        return;
    }
    const auto index = after - curve.begin();
    curve.insert(after, {at, std::clamp(valueAt(at), 0., 1.), curve[static_cast<std::size_t>(index) - 1].tension});
    dragging_ = static_cast<std::size_t>(index);
    pointAtPress_ = curve[*dragging_];
    shapeChanged();
}
void FadeEditorPanel::mouseDrag(const juce::MouseEvent &e) {
    // A press that slips by a pixel or two is still a click (the shared drag threshold): it slides, bends or
    // moves nothing until the pointer has moved past it.
    if (dragCancelled_ || (!pastSlop_ && !movedPastSlop(e)))
        return;
    pastSlop_ = true; // once past, the drag follows the pointer back to where it was pressed
    if (slidingFrom_) {
        // Slide the cut: both ramps move along the overlap together, never past it.
        const auto window = crossfadeWindow();
        const double moved = static_cast<double>(e.position.x - slideX_) / static_cast<double>(curveArea().getWidth()) *
                             static_cast<double>(window.end - window.begin);
        // Both ramps move together, stopping where either reaches an end of the overlap.
        const auto lowest = std::max(window.begin + inTicks_ / 2, window.begin + outTicks_ / 2 - outShift_);
        const auto highest = std::min(window.end - (inTicks_ - inTicks_ / 2),
                                      window.end - (outTicks_ - outTicks_ / 2) - outShift_);
        const auto wantedCut = *slidingFrom_ + static_cast<std::int64_t>(std::llround(moved));
        cut_ = lowest <= highest ? std::clamp(wantedCut, lowest, highest) : *slidingFrom_;
        crossTouched_ = touchedAtPress_ || cut_ != *slidingFrom_; // a slide back to where it was changes nothing
        repaint();
        return;
    }
    auto &curve = held();
    if (!dragging_ || *dragging_ >= curve.size())
        return;
    auto &point = curve[*dragging_];
    const auto before = point;
    if (bending_) {
        point.tension = std::clamp(tensionFrom_ + bendSign_ * (fromY_ - e.position.y) / 60., -1., 1.);
    } else {
        const auto area = curveArea();
        const double low = std::nextafter(curve[*dragging_ - 1].position, 2.);
        const double high = std::nextafter(curve[*dragging_ + 1].position, -1.);
        point.position = std::clamp(positionAt(e.position.x), low, high);
        point.gain = std::clamp(1. - static_cast<double>((e.position.y - area.getY() - 8.f) / (area.getHeight() - 16.f)), 0., 1.);
    }
    // Back where it was pressed, or within rounding of where the point was (the screen's float y gives the gain
    // back only to about 1e-9): the point exactly as it was.
    const auto alike = [](double one, double other) { return std::abs(one - other) < 1e-6; };
    if (e.position.getDistanceFrom(e.mouseDownPosition) < .5f ||
        (alike(point.position, pointAtPress_.position) && alike(point.gain, pointAtPress_.gain) &&
         alike(point.tension, pointAtPress_.tension)))
        point = pointAtPress_;
    if (point == before)
        return;
    // Only a real change marks the curve chosen (or the crossfade touched): a drag that ends where it began
    // leaves the mark as it was at the press.
    markShapeChanged();
    if (crossfade_)
        crossTouched_ = touchedAtPress_ || curve != shapeAtPress_ ||
                        (outInHand_ ? crossIn_ : crossOut_) != otherAtPress_;
    else
        shapeChosen_ = chosenAtPress_ || curve != shapeAtPress_;
    syncBend();
}
void FadeEditorPanel::mouseUp(const juce::MouseEvent &e) {
    if (!dragCancelled_ && (dragging_ || slidingFrom_) && (pastSlop_ || movedPastSlop(e)))
        mouseDrag(e);
    dragging_.reset();
    slidingFrom_.reset();
    bending_ = false;
    dragCancelled_ = false;
    pastSlop_ = false;
}
bool FadeEditorPanel::keyPressed(const juce::KeyPress &key) {
    if (key == juce::KeyPress::escapeKey && bendSlider.cancelValueDrag()) return true;
    // Escape puts back what a drag in hand changed; the drag goes on doing nothing until the button is up.
    if (key != juce::KeyPress(juce::KeyPress::escapeKey) || (!dragging_ && !slidingFrom_))
        return false;
    if (slidingFrom_) {
        cut_ = *slidingFrom_;
    } else {
        held() = shapeAtPress_;
        if (crossfade_)
            (outInHand_ ? crossIn_ : crossOut_) = otherAtPress_;
    }
    // As it was before the press: a drag put back leaves nothing for Done to write.
    crossTouched_ = touchedAtPress_;
    shapeChosen_ = chosenAtPress_;
    dragging_.reset();
    slidingFrom_.reset();
    bending_ = false;
    dragCancelled_ = true;
    syncBend();
    return true;
}
bool FadeEditorPanel::done() {
    auto *r = root_.getComponent();
    if (r == nullptr)
        return false;
    // Every tab's edits are kept while the editor is open, and Done writes them all in one step of Undo:
    // each fade side whose curve was chosen or whose length was typed, and the crossfade if it was touched
    // (its two sides over the fade sides', as last edited on its own tab). Nothing at all when nothing changed.
    commitLength();
    if (!crossfade_)
        keepSide();
    std::string refusal;
    auto prepared = fadeSideEdits(refusal);
    // The crossfade is written when it was touched, or when Done is pressed on its own tab with nothing else
    // edited: then it makes the crossfade the tab shows (nothing, when the clips already have it). An untouched
    // crossfade is never written beside the other tabs' edits. Touched means changed from what the editor read:
    // a switch clicked that leaves the crossfade as it was (Link lengths already equal, Mirror on curves already
    // alike, Equal power off and on again) touches nothing.
    const bool crossChanged = crossTouched_ && crossfadeState() != crossRead_;
    const bool crossWanted =
        crossChanged || (crossfade_ && !crossExisted_ && !prepared && refusal.empty() && !pairs_.empty());
    std::vector<OpRequest> cross;
    std::vector<std::pair<std::int64_t, bool>> covered;
    if (crossWanted && !crossfadeOps(cross, covered, refusal)) {
        r->say(refusal);
        return false;
    }
    if (!prepared && cross.empty()) {
        if (!refusal.empty()) {
            r->say(refusal);
            return false;
        }
        if (crossfade_ && pairs_.empty()) {
            r->say(touching_ ? "The selected clips only touch. A crossfade needs overlapping audio."
                             : "Select two overlapping audio clips on one track to crossfade.");
            return false;
        }
        return true; // nothing changed: nothing written
    }
    if (!prepared)
        return r->submitEdits(std::move(cross));
    if (prepared->ok) {
        // The sides the crossfade covers are the crossfade's, as its tab shows them: a fade tab's edit of the
        // same side is left out, even where the crossfade writes nothing because the clip already has it.
        for (auto &request : prepared->requests)
            if (request.payload.contains("id"))
                for (const auto &[clipId, sideIn] : covered)
                    if (request.payload.at("id") == clipId)
                        request.payload.erase(sideIn ? "in" : "out");
        std::erase_if(prepared->requests, [](const OpRequest &request) {
            return request.opType == "clip.setFades" && !request.payload.contains("in") && !request.payload.contains("out");
        });
        std::vector<OpRequest> splices;
        for (auto &op : cross) {
            if (op.opType == "arranger.splice") {
                splices.push_back(std::move(op));
                continue;
            }
            const auto same = std::ranges::find_if(prepared->requests, [&op](const OpRequest &kept) {
                return kept.opType == op.opType && kept.payload.contains("id") && kept.payload.at("id") == op.payload.at("id");
            });
            if (same == prepared->requests.end()) {
                prepared->requests.push_back(std::move(op));
                continue;
            }
            for (const char *key : {"in", "out"})
                if (op.payload.contains(key))
                    same->payload[key] = std::move(op.payload[key]);
        }
        const bool hasSplice = !splices.empty();
        if (hasSplice) {
            splices.reserve(splices.size() + prepared->requests.size());
            for (auto &request : prepared->requests)
                splices.push_back(std::move(request));
            prepared->requests = std::move(splices);
        }
        // A clip's fade in and fade out never overlap: the fades written together are checked against each
        // other and the clip's length (each part was fitted against the other side as it was stored).
        if (const auto now = r->current())
            for (const auto &request : prepared->requests) {
                if (request.opType != "clip.setFades" || !request.payload.contains("id"))
                    continue;
                const auto *clip = fadeEditorClip(*now, request.payload.at("id").get<std::int64_t>());
                if (clip == nullptr)
                    continue;
                auto clipStart = clip->posTicks;
                auto clipEnd = clip->posTicks + clip->lengthTicks;
                if (hasSplice) {
                    for (const auto &pair : pairs_) {
                        if (pair.earlier == clip->id)
                            clipEnd = std::max(clipEnd, pair.window.end);
                        if (pair.later == clip->id)
                            clipStart = std::min(clipStart, pair.window.begin);
                    }
                }
                const auto clipLength = clipEnd - clipStart;
                const auto peak = [&](bool sideIn) -> std::int64_t {
                    const char *key = sideIn ? "in" : "out";
                    if (request.payload.contains(key) && request.payload.at(key).contains("ticks") &&
                        request.payload.at(key).at("ticks").is_number_integer())
                        return request.payload.at(key).at("ticks").get<std::int64_t>();
                    return fadeHandles(*clip, sideIn).peakTicks;
                };
                if (peak(true) + peak(false) > clipLength) {
                    r->say(cross.empty() ? "The fade in and the fade out would overlap on one clip: shorten one of them."
                                         : "The fade and the crossfade would overlap on one clip: shorten the fade or the crossfade.");
                    return false;
                }
            }
    }
    return r->commitEdit(std::move(*prepared));
}
std::optional<clip_edit::PreparedEdit> FadeEditorPanel::fadeSideEdits(std::string &refusal) {
    // Both fade sides as they stand: a side is written when its curve was chosen (acted on, even to the
    // curve it had: then to the clips whose curve differs) or a length was typed for it, or a sharing other than
    // the same length chosen for it. Each side keeps its own sharing, as its curve and its length.
    const std::array<clip_edit::FadeRelation, 2> relation{sharingOf(0), sharingOf(1)};
    std::array<bool, 2> sendLength{}, sendShape{};
    for (const std::size_t side : {std::size_t{0}, std::size_t{1}}) {
        const auto &kept = sideEdits_[side];
        sendLength[side] = kept.lengthTyped || relation[side] != clip_edit::FadeRelation::SameLength;
        sendShape[side] = kept.chosen || kept.shape != kept.start;
    }
    if (!sendLength[0] && !sendLength[1] && !sendShape[0] && !sendShape[1])
        return std::nullopt;
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    if (!now)
        return std::nullopt;
    // The clips with each fade, and among them those whose curve differs from the one chosen for that side.
    std::vector<std::int64_t> audio;
    std::array<std::vector<std::int64_t>, 2> faded, differing;
    for (const auto id : clips_)
        if (const auto *clip = fadeEditorClip(*now, id)) {
            audio.push_back(id);
            for (const bool sideIn : {true, false})
                if (fadeHandles(*clip, sideIn).peakTicks > fadeHandles(*clip, sideIn).zeroTicks) {
                    faded[sideIn ? 0 : 1].push_back(id);
                    if (clipShape(clip, sideIn) != sideEdits_[sideIn ? 0 : 1].shape)
                        differing[sideIn ? 0 : 1].push_back(id);
                }
        }
    const auto toPoint = [&relation](std::size_t side) {
        return relation[side] == clip_edit::FadeRelation::ToPointer || relation[side] == clip_edit::FadeRelation::ToNextClip;
    };
    // A side shared with no length typed keeps the length the first clip's fade of that side has (never the
    // crossfade's).
    const auto *firstClip = clips_.empty() ? nullptr : fadeEditorClip(*now, clips_.front());
    const auto sideEditOf = [&](std::size_t side, bool withLength) {
        const auto &kept = sideEdits_[side];
        clip_edit::FadeSideEdit edit;
        if (withLength && !toPoint(side)) {
            if (!kept.lengthTyped)
                edit.length = clip_edit::TimePoint{0, firstClip ? fadeHandles(*firstClip, side == 0).peakTicks : 0};
            else if (kept.beats)
                edit.length = clip_edit::TimePoint{0, static_cast<std::int64_t>(std::llround(kept.typedLength * static_cast<double>(textproj::kPPQ)))};
            else
                edit.length = clip_edit::TimePoint{1, static_cast<std::int64_t>(std::llround(kept.typedLength * 1e6))};
        }
        if (sendShape[side])
            edit.shape = kept.shape;
        return edit;
    };
    const bool anyLength = sendLength[0] || sendLength[1];
    std::optional<clip_edit::PreparedEdit> prepared;
    const auto add = [&prepared](clip_edit::PreparedEdit next) {
        if (!prepared || !next.ok) {
            prepared = std::move(next);
            return;
        }
        // One request for each clip: a clip whose fade in and fade out both changed takes both in one op.
        for (auto &request : next.requests) {
            const auto same = std::ranges::find_if(prepared->requests, [&request](const OpRequest &kept) {
                return kept.opType == request.opType && kept.payload.contains("id") &&
                       request.payload.contains("id") && kept.payload.at("id") == request.payload.at("id");
            });
            if (same == prepared->requests.end()) {
                prepared->requests.push_back(std::move(request));
                continue;
            }
            for (const char *key : {"in", "out"})
                if (request.payload.contains(key) && !same->payload.contains(key))
                    same->payload[key] = std::move(request.payload[key]);
        }
    };
    if (anyLength) {
        // The sides given a length, shared as chosen across every selected audio clip.
        if (audio.empty()) {
            refusal = "Select an audio clip to fade.";
            return std::nullopt;
        }
        // Both sides in one change where they share alike (each fitted against the other); else each side with
        // its own sharing, the two then checked together by Done.
        const bool together = sendLength[0] && sendLength[1] && relation[0] == relation[1];
        for (const std::size_t side : {std::size_t{0}, std::size_t{1}}) {
            if (!sendLength[side] || (together && side == 1) || (prepared && !prepared->ok))
                continue;
            clip_edit::FadeChange change;
            change.relation = relation[side];
            change.pointer = clip_edit::TimePoint{0, pointer_};
            if (side == 0 || together)
                change.in = sideEditOf(0, true);
            if (side == 1 || together)
                change.out = sideEditOf(1, true);
            add(clip_edit::prepareSetFades(r->editStore(), audio, change, audio.front()));
        }
        if (prepared && prepared->ok)
            r->arrangement.startNewFadesFromChosen(prepared->requests); // a fade made where there was none
    }
    for (const std::size_t side : {std::size_t{0}, std::size_t{1}}) {
        // A side whose curve alone was chosen: the clips that have that fade and whose curve differs; none
        // to those already equal.
        if (sendLength[side] || !sendShape[side] || differing[side].empty() || (prepared && !prepared->ok))
            continue;
        clip_edit::FadeChange change;
        (side == 0 ? change.in : change.out) = sideEditOf(side, false);
        add(clip_edit::prepareSetFades(r->editStore(), differing[side], change, differing[side].front()));
    }
    if (!prepared) {
        // A curve chosen for a side no selected clip has: said, if nothing else is written.
        const bool shapedIn = sendShape[0] && !sendLength[0] && faded[0].empty();
        const bool shapedOut = sendShape[1] && !sendLength[1] && faded[1].empty();
        if (shapedIn || shapedOut)
            refusal = shapedIn && shapedOut ? "The selected clips have no fades to shape."
                      : shapedIn            ? "The selected clips have no fade in to shape."
                                            : "The selected clips have no fade out to shape.";
        return std::nullopt;
    }
    for (auto &request : prepared->requests)
        request.label = anyLength ? "Change Fade" : "Change Fade Shape";
    return prepared;
}
bool FadeEditorPanel::crossfadeOps(std::vector<OpRequest> &ops, std::vector<std::pair<std::int64_t, bool>> &covered,
                                   std::string &refusal) {
    // The crossfade as edited, each pair's two sides; a side the clip already has exactly is left out, so a
    // crossfade touched but not changed writes nothing.
    if (pairs_.empty()) {
        refusal = touching_ ? "The selected clips only touch. A crossfade needs overlapping audio."
                            : "Select two overlapping audio clips on one track to crossfade.";
        return false;
    }
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    if (!now)
        return false;
    const bool power = equalPowerSwitch.getToggleState();
    std::vector<std::int64_t> paired;
    for (const auto &pair : pairs_)
        for (const auto id : {pair.earlier, pair.later})
            if (std::ranges::find(paired, id) == paired.end())
                paired.push_back(id);
    // The engine's own judgement of the overlaps first: audio in them, room left by other fades and loops.
    const auto judged = clip_edit::prepareCrossfade(r->editStore(), paired, std::nullopt, power ? 3 : 1, {}, r->editRate());
    if (!judged.ok) {
        refusal = judged.error;
        return false;
    }
    std::optional<edit::TimeMap> songTime;
    try {
        songTime.emplace(r->editStore().db());
    } catch (const std::exception &) {
    }
    std::size_t openedCount = 0;
    for (const auto &pair : pairs_) {
        const auto [earlierTrack, earlier] = fadeEditorClipWithTrack(*now, pair.earlier);
        const auto [laterTrack, later] = fadeEditorClipWithTrack(*now, pair.later);
        if (earlier == nullptr || later == nullptr ||
            earlierTrack != pair.track || laterTrack != pair.track ||
            earlier->laneId != pair.lane || later->laneId != pair.lane) {
            refusal = "The selected clips changed while the fade editor was open. Reopen it to crossfade them.";
            return false;
        }
        const auto earlierNowEnd = earlier->posTicks + earlier->lengthTicks;
        const auto laterNowEnd = later->posTicks + later->lengthTicks;
        if (earlier->posTicks != pair.earlierStart || earlierNowEnd != pair.earlierEnd ||
            later->posTicks != pair.laterStart || laterNowEnd != pair.laterEnd) {
            refusal = "The selected clips changed while the fade editor was open. Reopen it to crossfade them.";
            return false;
        }
        if (pair.opened) {
            ++openedCount;
            const bool sameJoin = std::ranges::any_of(judged.opened, [&pair](const auto &join) {
                return join.left == pair.earlier && join.right == pair.later &&
                       join.beginTicks == pair.window.begin && join.endTicks == pair.window.end;
            });
            if (!sameJoin) {
                refusal = "The selected clips changed while the fade editor was open. Reopen it to crossfade them.";
                return false;
            }
        } else {
            const auto roomBegin = std::max(later->posTicks, earlierNowEnd - fadePeakLimit(*earlier, false));
            const auto roomEnd = std::min({earlierNowEnd, laterNowEnd, later->posTicks + fadePeakLimit(*later, true),
                                           fadeEditorAudibleEnd(r, songTime, *earlier),
                                           fadeEditorAudibleEnd(r, songTime, *later)});
            if (pair.window.begin < roomBegin || pair.window.end > roomEnd) {
                refusal = "The selected clips changed while the fade editor was open. Reopen it to crossfade them.";
                return false;
            }
        }
    }
    if (judged.opened.size() != openedCount) {
        refusal = "The selected clips changed while the fade editor was open. Reopen it to crossfade them.";
        return false;
    }
    const auto law = crossfadeLaw(power);
    // Whether a clip's side is already the one written: its handles, its law, no bend, the same curve.
    const auto already = [&law, power](const engine::ClipNode &c, bool sideIn, const engine::FadeShape &curve,
                                             std::int64_t peak, std::int64_t zero) {
        const auto handles = fadeHandles(c, sideIn);
        const auto stored = c.manualFadeShapes ? (*c.manualFadeShapes)[sideIn ? 0 : 1] : engine::FadeShape{};
        return handles.peakTicks == peak && handles.zeroTicks == zero && (sideIn ? c.fadeInCurve : c.fadeOutCurve) == (power ? 3 : 1) &&
               !(sideIn ? c.fadeInTension : c.fadeOutTension) && (curve == law ? stored.empty() : stored == curve);
    };
    const auto sideOf = [&law, power](const engine::ClipNode &c, bool sideIn, const engine::FadeShape &curve,
                                      std::int64_t peak, std::int64_t zero) {
        Payload side{{"ticks", peak}, {"startTicks", zero}, {"curve", power ? 3 : 1}, {"tension", nullptr}};
        const bool ownShape = c.manualFadeShapes && !(*c.manualFadeShapes)[sideIn ? 0 : 1].empty();
        if (curve != law || ownShape)
            side["shape"] = clip_fade_shapes::payload(curve == law ? engine::FadeShape{} : curve);
        return side;
    };
    const auto first = crossfadeWindow();
    const double share = first.end > first.begin ? static_cast<double>(cut_ - first.begin) /
                                                       static_cast<double>(first.end - first.begin)
                                                 : .5;
    ops.clear();
    for (const auto &op : judged.requests)
        if (op.opType == "arranger.splice") ops.push_back(op);
    for (std::size_t pairIndex = 0; pairIndex < pairs_.size(); ++pairIndex) {
        const auto &pair = pairs_[pairIndex];
        const auto *earlier = fadeEditorClip(*now, pair.earlier);
        const auto *later = fadeEditorClip(*now, pair.later);
        if (earlier == nullptr || later == nullptr)
            continue;
        // The first pair as drawn. Each other as the first: the same lengths, never past its own overlap,
        // meeting at the same share of it, the fade out as far from the fade in.
        const auto span = pair.window.end - pair.window.begin;
        const auto inLength = std::clamp(inTicks_, std::int64_t{1}, span);
        const auto outLength = std::clamp(outTicks_, std::int64_t{1}, span);
        const auto centred = [&pair](std::int64_t centre, std::int64_t length) {
            const auto c = std::clamp(centre, pair.window.begin + length / 2, pair.window.end - (length - length / 2));
            return Ramp{c - length / 2, c - length / 2 + length};
        };
        const auto meet = pair.window.begin + static_cast<std::int64_t>(std::llround(share * static_cast<double>(span)));
        const Ramp inRamp = pairIndex == 0 ? crossfadeRamp(true) : centred(meet, inLength);
        const Ramp outRamp = pairIndex == 0 ? crossfadeRamp(false) : centred(meet + outShift_, outLength);
        const auto earlierEnd = std::max(earlier->posTicks + earlier->lengthTicks, pair.window.end);
        const auto laterStart = std::min(later->posTicks, pair.window.begin);
        const auto outPeak = earlierEnd - outRamp.begin, outZero = earlierEnd - outRamp.end;
        const auto inPeak = inRamp.end - laterStart, inZero = inRamp.begin - laterStart;
        covered.emplace_back(earlier->id, false);
        covered.emplace_back(later->id, true);
        if (!already(*earlier, false, crossOut_, outPeak, outZero)) {
            auto fadeOut = fade_edits_detail::setFades(earlier->id, std::nullopt, std::nullopt, "Change Crossfade");
            fadeOut.payload["out"] = sideOf(*earlier, false, crossOut_, outPeak, outZero);
            ops.push_back(std::move(fadeOut));
        }
        if (!already(*later, true, crossIn_, inPeak, inZero)) {
            auto fadeIn = fade_edits_detail::setFades(later->id, std::nullopt, std::nullopt, "Change Crossfade");
            fadeIn.payload["in"] = sideOf(*later, true, crossIn_, inPeak, inZero);
            ops.push_back(std::move(fadeIn));
        }
    }
    return true;
}
std::vector<float> FadeEditorPanel::soundLevels(bool later) const {
    // The clip's own sound as it will be heard: its peaks over the fade, times its gain, its volume curve
    // and the fade's level there.
    auto *r = root_.getComponent();
    const auto now = r != nullptr ? r->current() : nullptr;
    auto *cache = r != nullptr ? r->arrangement.waveforms : nullptr;
    if (!now || cache == nullptr)
        return {};
    const engine::ClipNode *clip = nullptr;
    Ramp span;
    if (crossfade_) {
        if (pairs_.empty())
            return {};
        clip = fadeEditorClip(*now, later ? pairs_.front().later : pairs_.front().earlier);
        span = crossfadeWindow();
    } else if (!clips_.empty()) {
        clip = fadeEditorClip(*now, clips_.front());
        if (clip != nullptr) {
            const auto ticks = std::max<std::int64_t>(0, lengthTicks());
            const auto zero = std::min(fadeHandles(*clip, in_).zeroTicks, std::max<std::int64_t>(0, ticks - 1));
            const auto clipEnd = clip->posTicks + clip->lengthTicks;
            span = in_ ? Ramp{clip->posTicks + zero, clip->posTicks + ticks} : Ramp{clipEnd - ticks, clipEnd - zero};
        }
    }
    if (clip == nullptr || span.end <= span.begin)
        return {};
    const auto peaks = cache->peaks(*clip->audio);
    if (!peaks)
        return {};
    const auto &finest = peaks->finest();
    if (finest.channels == 0 || finest.sampleRate == 0)
        return {};
    const ClipSourceMap source(*clip, now->tempo.get(), static_cast<double>(finest.sampleRate), r->editRate());
    const float clipGain = std::abs(clip->gainDb) <= 120.f ? std::pow(10.f, clip->gainDb / 20.f) : 0.f;
    const auto curve = clip->volumeCurve ? std::span<const clip_volume::Point>(*clip->volumeCurve)
                                         : std::span<const clip_volume::Point>{};
    const auto area = curveArea();
    const auto columns = static_cast<std::size_t>(juce::roundToInt(area.getWidth()));
    std::vector<float> levels(columns, 0.f);
    const auto ticksAt = [&span, columns](std::size_t column) {
        return span.begin + static_cast<std::int64_t>(std::llround(static_cast<double>(column) / static_cast<double>(columns) *
                                                                    static_cast<double>(span.end - span.begin)));
    };
    for (std::size_t column = 0; column < columns; ++column) {
        const auto from = ticksAt(column), to = std::max(from + 1, ticksAt(column + 1));
        const auto frames = source.framesAcross(from, to).first;
        if (!(frames.to > frames.from))
            continue;
        float level = 0.f;
        for (std::uint32_t channel = 0; channel < finest.channels; ++channel)
            if (const auto bin = peakSpan(*peaks, frames.from, frames.to, channel))
                level = std::max({level, std::abs(bin->minimum), std::abs(bin->maximum)});
        const float x = area.getX() + area.getWidth() * (static_cast<float>(column) + .5f) / static_cast<float>(columns);
        const bool out = crossfade_ ? !later : false;
        const auto heard = static_cast<float>(valueFor(out, positionFor(out, x)));
        levels[column] = std::clamp(level * clipGain * clipVolumeGainRange(curve, frames).maximum * heard, 0.f, 1.f);
    }
    return levels;
}
std::optional<float> FadeEditorPanel::soundAt(float x, bool later) const {
    const auto levels = soundLevels(later);
    const auto area = curveArea();
    if (levels.empty() || x < area.getX() || x >= area.getRight())
        return std::nullopt;
    const auto column = static_cast<std::size_t>((x - area.getX()) / area.getWidth() * static_cast<float>(levels.size()));
    return levels[std::min(column, levels.size() - 1)];
}
void FadeEditorPanel::resized() {
    fadeInTab.setBounds(16, kTabsTop, 96, 24);
    fadeOutTab.setBounds(118, kTabsTop, 96, 24);
    crossfadeTab.setBounds(220, kTabsTop, 96, 24);
    // The right column, under the shape tiles: Length, Shared across clips, Curve, Presets.
    const int top = juce::roundToInt(curveArea().getY()) - 80; // the column as the sheet places it, under the tabs
    lengthBox.setBounds(844, top + 262, 110, 20);
    lengthUnit.setBounds(962, top + 262, kWidth - 16 - 962, 20);
    sharingChooser.setBounds(874, top + 290, kWidth - 16 - 874, 20);
    bendSlider.setBounds(838, top + 318, 188, 20);
    presetChooser.setBounds(734, top + 360, 196, 22);
    savePreset.setBounds(kWidth - 16 - 144, top + 360, 68, 22);
    deletePreset.setBounds(kWidth - 16 - 70, top + 360, 70, 22);
    makeStart.setBounds(734, top + 390, kWidth - 16 - 734, 22);
    // The Crossfade tab's four switches, in a row under its picture; shown on that tab alone.
    const int switchesY = juce::roundToInt(curveArea().getBottom()) + 12;
    equalPowerSwitch.setBounds(16, switchesY, 128, 18);
    linkSwitch.setBounds(16 + 176, switchesY, 128, 18);
    mirrorSwitch.setBounds(16 + 2 * 176, switchesY, 128, 18);
    slideSwitch.setBounds(16 + 3 * 176, switchesY, 128, 18);
    cancel.setBounds(kWidth - 232, kHeight - 40, 100, 28);
    doneButton.setBounds(kWidth - 126, kHeight - 40, 110, 28);
}
void FadeEditorPanel::paint(juce::Graphics &g) {
    // The sheet's panel title and its notes (what the editor is, how it opens, how to use the curve)
    // are the sheet's, not the product's: the editor starts at its tabs.
    const auto r = getLocalBounds().toFloat();
    g.setColour(look::panel);
    g.fillRoundedRectangle(r, 8.f);
    g.setFont(look::font(look::fontBody));
    if (clips_.size() > 1) {
        g.setColour(look::textBright);
        g.drawText(juce::String(static_cast<int>(clips_.size())) + " clips selected: what you change here changes all of them",
                   getWidth() - 616, kTabsTop, 600, 24, juce::Justification::centredRight);
    }
    const auto area = curveArea();
    g.setColour(look::display);
    g.fillRoundedRectangle(area, 6.f);
    g.setColour(look::outline);
    g.drawRoundedRectangle(area, 6.f, 1.f);
    g.setColour(look::text.withAlpha(.06f));
    for (int k = 1; k < 4; ++k) {
        const float fx = area.getX() + area.getWidth() * static_cast<float>(k) / 4.f;
        const float fy = area.getY() + area.getHeight() * static_cast<float>(k) / 4.f;
        g.drawVerticalLine(juce::roundToInt(fx), area.getY(), area.getBottom());
        g.drawHorizontalLine(juce::roundToInt(fy), area.getX(), area.getRight());
    }
    // The sound behind the curve, as it will be heard: on the Crossfade tab, both clips'.
    const auto paintSound = [&g, &area](const std::vector<float> &levels, juce::Colour colour) {
        if (levels.empty())
            return;
        g.setColour(colour);
        const float middle = area.getCentreY(), half = area.getHeight() * .42f;
        const float step = area.getWidth() / static_cast<float>(levels.size());
        for (std::size_t column = 0; column < levels.size(); ++column)
            if (levels[column] > 0.f)
                g.fillRect(area.getX() + step * static_cast<float>(column), middle - levels[column] * half, step,
                           std::max(1.f, 2.f * levels[column] * half));
    };
    const auto strokeCurve = [&g, &area](const std::function<float(float)> &heightAt, juce::Colour colour, float thickness) {
        juce::Path line;
        for (int k = 0; k <= 200; ++k) {
            const float lineX = area.getX() + area.getWidth() * static_cast<float>(k) / 200.f;
            if (k == 0)
                line.startNewSubPath(lineX, heightAt(lineX));
            else
                line.lineTo(lineX, heightAt(lineX));
        }
        g.setColour(colour);
        g.strokePath(line, juce::PathStrokeType(thickness));
    };
    const auto paintPoints = [&g](const engine::FadeShape &curve, const std::function<juce::Point<float>(const engine::FadeShapePoint &)> &at,
                                  juce::Colour colour) {
        for (std::size_t i = 0; i < curve.size(); ++i) {
            const bool end = i == 0 || i + 1 == curve.size();
            const float radius = end ? 5.f : 6.5f;
            const auto dot = juce::Rectangle<float>(radius * 2.f, radius * 2.f).withCentre(at(curve[i]));
            g.setColour(end ? look::display.contrasting() : colour);
            g.fillEllipse(dot);
            g.setColour(look::ink);
            g.drawEllipse(dot, 1.5f);
        }
    };
    if (crossfade_ && pairs_.empty()) {
        // Clips that only touch: no crossfade, the picture empty (the Status Bar said why).
    } else if (crossfade_) {
        paintSound(soundLevels(false), look::value.withAlpha(.24f));
        paintSound(soundLevels(true), look::accent.withAlpha(.2f));
        const auto window = crossfadeWindow();
        const float cutX = area.getX() + area.getWidth() * static_cast<float>(cut_ - window.begin) /
                                             static_cast<float>(std::max<std::int64_t>(1, window.end - window.begin));
        g.setColour(look::text.withAlpha(.25f));
        g.drawVerticalLine(juce::roundToInt(cutX), area.getY() + 1.f, area.getBottom() - 1.f);
        for (const bool curveIn : {outInHand_, !outInHand_}) { // the curve in hand over the other
            const bool inHand = curveIn != outInHand_;
            strokeCurve([this, curveIn](float lineX) { return crossfadeLineY(curveIn, lineX); },
                        curveIn ? look::accent : look::value, inHand ? 2.4f : 1.8f);
            if (inHand)
                paintPoints(crossfadeShape(curveIn),
                            [this, curveIn](const engine::FadeShapePoint &point) { return crossfadePoint(curveIn, point); },
                            curveIn ? look::accent : look::value);
        }
    } else {
        paintSound(soundLevels(true), look::value.withAlpha(.28f));
        strokeCurve([this](float lineX) { return lineY(lineX); }, look::accent, 2.4f);
        paintPoints(shape_, [this](const engine::FadeShapePoint &point) { return pointOnScreen(point); }, look::accent);
    }
    g.setColour(look::textFaint);
    g.setFont(look::font(look::fontSmall));
    g.drawText("0 dB", juce::roundToInt(area.getX()) + 8, juce::roundToInt(area.getY()) + 6, 60, 14,
               juce::Justification::centredLeft);
    g.drawText("silence", juce::roundToInt(area.getX()) + 8, juce::roundToInt(area.getBottom()) - 20, 80, 14,
               juce::Justification::centredLeft);
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody, true));
    g.drawText("Shape", juce::roundToInt(tileArea(0).getX()), juce::roundToInt(area.getY()), 200, 16,
               juce::Justification::centredLeft);
    for (int i = 0; i < 6; ++i) {
        const auto tile = tileArea(i);
        g.setColour(look::chooser);
        g.fillRoundedRectangle(tile, 5.f);
        g.setColour(look::outline);
        g.drawRoundedRectangle(tile, 5.f, 1.f);
        juce::Path curve;
        for (int k = 0; k <= 20; ++k) {
            const double u = k / 20.;
            const float tx = tile.getX() + 8.f + (tile.getWidth() - 16.f) * static_cast<float>(u);
            const float ty = tile.getY() + 40.f - 32.f * static_cast<float>(fadePresetValue(i, u));
            if (k == 0)
                curve.startNewSubPath(tx, ty);
            else
                curve.lineTo(tx, ty);
        }
        g.setColour(look::text);
        g.strokePath(curve, juce::PathStrokeType(1.8f));
        g.setColour(look::textDim);
        g.setFont(look::font(look::fontSmall));
        g.drawText(kFadeShapeNames[static_cast<std::size_t>(i)], tile.withTrimmedTop(48.f), juce::Justification::centredTop);
    }
    const int column = juce::roundToInt(tileArea(0).getX()), columnRight = kWidth - 16;
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody));
    g.drawText("Length", column, lengthBox.getY(), 100, 20, juce::Justification::centredLeft);
    g.drawText("Shared across clips", column, sharingChooser.getY(), 140, 20, juce::Justification::centredLeft);
    g.drawText("Curve", column, bendSlider.getY(), 100, 20, juce::Justification::centredLeft);
    const auto bend = juce::roundToInt(bendSlider.getValue());
    g.drawText((bend > 0 ? "+" : "") + juce::String(bend), columnRight - 50, bendSlider.getY(), 50, 20,
               juce::Justification::centredRight);
    g.setFont(look::font(look::fontBody, true));
    g.drawText("Presets", column, presetChooser.getY() - 20, 200, 16, juce::Justification::centredLeft);
}
void ArrangementView::showFadeEditor(std::vector<std::int64_t> clips, bool in, std::optional<std::int64_t> pointer) {
    if (clips.empty())
        return;
    if (auto *existing = fadeEditor_.getComponent()) {
        existing->bendSlider.setInputSettingsSource({});
        if (auto *box = existing->findParentComponentOfClass<juce::CallOutBox>()) {
            box->exitModalState(0);
            box->setVisible(false);
        }
    }
    fadeEditor_ = nullptr;
    heldFadeEditor_.reset();
    auto panel = std::make_unique<FadeEditorPanel>(root, std::move(clips), in, pointer);
    fadeEditor_ = panel.get();
    if (isShowing()) {
        panel->onClose = [safe = juce::Component::SafePointer<FadeEditorPanel>(panel.get())] {
            if (safe)
                if (auto *box = safe->findParentComponentOfClass<juce::CallOutBox>())
                    box->dismiss();
        };
        juce::CallOutBox::launchAsynchronously(std::move(panel), localAreaToGlobal(getLocalBounds().withSizeKeepingCentre(1, 1)),
                                               nullptr);
    } else {
        heldFadeEditor_ = std::move(panel); // no window to call out from (a test): kept here until the next
    }
}
std::optional<engine::FadeShape> ArrangementView::chosenNewFadeShape() const {
    if (root.fadePresets == nullptr || !root.fadePresets->start() || root.fadePresets->start()->shape.size() < 2)
        return std::nullopt;
    try {
        if (!clip_edit::tablePresent(root.editStore().db(), clip_fade_shapes::kTable))
            return std::nullopt;
    } catch (const std::exception &) {
        return std::nullopt;
    }
    return root.fadePresets->start()->shape;
}
void ArrangementView::startNewFadesFromChosen(std::vector<OpRequest> &ops) const {
    const auto chosenShape = chosenNewFadeShape();
    const auto now = root.current();
    if (!chosenShape || !now)
        return;
    const auto chosen = clip_fade_shapes::payload(*chosenShape);
    for (auto &request : ops) {
        if (request.opType != "clip.setFades" || !request.payload.contains("id"))
            continue;
        const auto *clip = fadeEditorClip(*now, request.payload.at("id").get<std::int64_t>());
        if (clip == nullptr)
            continue;
        for (const bool sideIn : {true, false}) {
            const char *key = sideIn ? "in" : "out";
            if (!request.payload.contains(key))
                continue;
            auto &side = request.payload[key];
            // Only a fade made where there was none, with no curve of its own asked for.
            if (!side.is_object() || side.contains("shape") || side.contains("tension") || !side.contains("ticks") ||
                !side.at("ticks").is_number_integer() || side.at("ticks").get<std::int64_t>() <= 0 ||
                fadeHandles(*clip, sideIn).peakTicks > 0)
                continue;
            side["shape"] = chosen;
        }
    }
}
void ArrangementView::showAutoFades(std::optional<std::int64_t> track) {
    if (track && reader().findTrack(*track) == nullptr)
        return;
    if (auto *existing = autoFades_.getComponent()) {
        if (auto *box = existing->findParentComponentOfClass<juce::CallOutBox>()) {
            box->exitModalState(0);
            box->setVisible(false);
        }
    }
    autoFades_ = nullptr;
    heldAutoFades_.reset();
    auto panel = std::make_unique<AutoFadesPanel>(root, track);
    autoFades_ = panel.get();
    const auto area = track ? juce::Rectangle<int>(0, geometry.rowTop(reader(), *track), 200, 20)
                            : juce::Rectangle<int>(getWidth() / 2, 0, 1, 1);
    if (isShowing())
        juce::CallOutBox::launchAsynchronously(std::move(panel), localAreaToGlobal(area).constrainedWithin(
                                                   juce::Desktop::getInstance().getDisplays().getTotalBounds(true)), nullptr);
    else
        heldAutoFades_ = std::move(panel); // no window to call out from (a test): kept here until the next
}
bool ArrangementView::canDeleteTakeHeader() const {
    if (!takeHeaderTarget || takeHeaderTarget->lane <= 0 ||
        (root.state().mixView && !root.state().mixViewDetached))
        return false;
    const auto snapshot = root.current();
    const auto *track = snapshot ? snapshot->findTrack(takeHeaderTarget->track) : nullptr;
    return supportsTakeLanes(track) && geometry.takeLanesOpen(*track) && !track->frozen && track->frozenByGroup == 0 &&
           std::ranges::any_of(track->takeLanes, [lane = takeHeaderTarget->lane](const auto &candidate) {
               return candidate.id == lane;
           });
}
bool ArrangementView::deleteTakeHeader() {
    if (!canDeleteTakeHeader())
        return false;
    const auto lane = takeHeaderTarget->lane;
    if (!root.submitEdit("lane.delete", {{"id", lane}}, "Delete Take Lane"))
        return false;
    if (takeHeaderTarget && takeHeaderTarget->lane == lane)
        takeHeaderTarget->lane = 0; // Repeating Delete must not fall through to the owning track.
    geometry.scrollY = std::min(geometry.scrollY, geometry.maxScroll(reader()));
    changed();
    return true;
}
namespace {
juce::String automationChooserLabel(const AutomationTarget &target, bool device);
}
void ArrangementView::addLaneMenu(juce::PopupMenu &menu, std::int64_t track) {
    const auto *channel = reader().findTrack(track);
    const bool mainTrack = channel && channel->kind == "master";
    const auto shown = root.automationTarget(track);
    juce::PopupMenu show;
    std::map<std::string, juce::PopupMenu> byDevice;
    std::vector<std::string> order;
    const auto publication = root.devices.publication ? root.devices.publication() : nullptr;
    for (const auto &t : root.automationChoices(track)) {
        const auto key = t.ownerKind == "device" ? t.device + "#" + std::to_string(t.ownerId) : std::string("Mixer");
        if (!byDevice.count(key))
            order.push_back(key);
        auto label = automationChooserLabel(t, false);
        if (t.lastTouched) label += " (last touched)";
        byDevice[key].addItem(label, true, t == shown,
                              [safe = SafePointer<ArrangementView>(this), track, t,
                               touchSource = t.lastTouched ? publication : nullptr] {
                                  if (!safe) return;
                                  if (touchSource) {
                                      const auto *captured = publishedDevice(*touchSource, t.ownerId);
                                      if (!captured || !safe->root.devices.addLastTouchedParameter(*captured))
                                          return;
                                  }
                                  if (safe) safe->root.showAutomation(track, t);
                              });
    }
    if (mainTrack && !root.grooves.available)
        byDevice["Mixer"].addItem("Global Groove Amount (requires Groove Pool)", false, false, [] {});
    for (const auto &key : order)
        show.addSubMenu(juce::String::fromUTF8(key.substr(0, key.rfind('#') == std::string::npos ? key.size() : key.rfind('#')).c_str()),
                        byDevice[key]);
    menu.addSeparator();
    menu.addSubMenu("Show Automation", show, show.getNumItems() > 0);
    if (root.automationMode()) {
        const juce::Component::SafePointer<ArrangementView> safe(this);
        const auto laneTarget = root.automationTarget(track);
        menu.addItem("Add Automation Lane", root.automationOverlayShown(track) && !isSongTempo(laneTarget), false, [safe, track, laneTarget] {
            if (safe)
                safe->root.addAutomationLane(track, laneTarget);
        });
        menu.addItem("Add Lane for Each Automated Envelope", [safe, track] {
            if (safe)
                safe->root.addAutomatedLanes(track);
        });
    }
}
juce::PopupMenu ArrangementView::headerMenu(std::int64_t contextTrack, bool fromMixer) {
    auto &commands = root.commands();
    commands.activate(root);
    juce::PopupMenu menu;
    const auto track = contextTrack != 0 ? contextTrack : geometry.selection.track;
    const auto addColours = [&] {
        menu.addCustomItem(1, std::make_unique<ColourChooser>([safe = SafePointer<ArrangementView>(this)](int colour) {
            if (safe != nullptr)
                safe->recolour(colour);
        }, colourIndex(track)), nullptr, "Colour");
    };
    const auto *channel = reader().findTrack(track);
    const bool mainTrack = channel && channel->kind == "master";
    if (channel && root.hasObjectInfo()) {
        menu.addItem("Edit Info Text", !root.editStore().readOnly(), false,
                     [safe = SafePointer<ArrangementView>(this), track] {
                         if (safe)
                             safe->root.editObjectInfo("track", track);
                     });
        menu.addSeparator();
    } else if (mainTrack) {
        juce::PopupMenu::Item info("Edit Info Text");
        info.isEnabled = false;
        info.shortcutKeyDescription = "Not available for tracks yet";
        menu.addItem(std::move(info));
        menu.addSeparator();
    }
    menu.addCommandItem(&commands.manager, AppCommands::InsertAudioTrack);
    menu.addCommandItem(&commands.manager, AppCommands::InsertMidiTrack);

    if (mainTrack) {
        menu.addCommandItem(&commands.manager, AppCommands::InsertReturnTrack);
        // Main's mixer title keeps its short menu even while Arrangement shows automation.
        if (!fromMixer && root.automationMode()) {
            addLaneMenu(menu, track);
            root.addTrackAutomationDeleteItem(menu, track);
        }
        menu.addSeparator();
        addColours();
        return menu;
    }
    if (track == 0)
        return menu;
    const auto addTrackAction = [&](int command, const char *name, bool enabled, std::function<void()> action) {
        juce::PopupMenu::Item item(name);
        const auto keys = commands.manager.getKeyMappings()->getKeyPressesAssignedToCommand(command);
        if (!keys.isEmpty())
            item.shortcutKeyDescription = keys[0].getTextDescriptionWithIcons();
        item.isEnabled = enabled;
        item.action = std::move(action);
        menu.addItem(std::move(item));
    };
    menu.addSeparator();
    if (contextTrack == 0) {
        menu.addCommandItem(&commands.manager, AppCommands::RenameTrack);
    } else {
        // The chosen mixer channel can be outside the visible Arrangement rows or be picked
        // alongside the primary track. Reveal its existing editor without replacing that choice.
        addTrackAction(AppCommands::RenameTrack, "Rename", true, [safe = SafePointer<ArrangementView>(this), track] {
            if (!safe)
                return;
            const auto current = safe->root.current();
            const auto *target = current ? current->findTrack(track) : nullptr;
            if (!target) {
                safe->root.say("That track is gone.");
                return;
            }
            // The Mixer includes folded groups' children. Open only this track's ancestors.
            auto &folded = safe->root.state().foldedGroups;
            bool unfolded = false;
            for (std::size_t depth = 0; target && target->parent != 0 && depth < current->tracks.size(); ++depth) {
                unfolded |= folded.erase(target->parent) != 0;
                target = current->findTrack(target->parent);
            }
            if (unfolded)
                safe->applyView();
            if (safe->reveal(track) || unfolded)
                safe->changed();
            if (safe && !safe->headers.beginRename(track, false))
                safe->root.say("That track is gone.");
        });
    }
    for (const auto id : {AppCommands::Cut, AppCommands::Copy, AppCommands::Paste, AppCommands::Duplicate})
        menu.addCommandItem(&commands.manager, id);
    const auto *selected = reader().findTrack(geometry.selection.track);
    if (contextTrack != 0 && selected && selected->kind == "master") {
        juce::PopupMenu::Item remove("Delete Track");
        remove.isEnabled = false;
        menu.addItem(std::move(remove));
    } else {
        menu.addCommandItem(&commands.manager, AppCommands::DeleteTrack);
    }
    root.addTrackAutomationDeleteItem(menu, track);
    root.addTrackRenderItems(menu, track);
    if (channel && (channel->kind == "audio" || channel->kind == "midi" || channel->kind == "instrument")) {
        menu.addItem(channel->kind == "audio" ? "Save as Default Audio Track" : "Save as Default MIDI Track",
                     static_cast<bool>(root.saveTrackDefault), false,
                     [safe = SafePointer<ArrangementView>(this), track] {
                         // The default takes a mapped knob's turn that has not rested yet.
                         if (safe && safe->root.saveTrackDefault && safe->root.settleHeldEdits() && safe)
                             safe->root.saveTrackDefault(track);
                     });
    }
    if (const auto *target = reader().findTrack(track); supportsTakeLanes(target)) {
        const bool lanesShown = geometry.shownTakeLanes.contains(track) && !geometry.foldedTracks.contains(track);
        menu.addItem(lanesShown ? "Hide Take Lanes" : "Show Take Lanes", lanesShown || !target->takeLanes.empty(), false,
                     [safe = SafePointer<ArrangementView>(this), track] { if (safe) safe->toggleTakeLanes(track); });
        menu.addItem("Insert Take Lane", !target->frozen, false,
                     [safe = SafePointer<ArrangementView>(this), track] { if (safe) safe->insertTakeLane(track); });
    }
    // Auto Fades (sheet fades-1, 1; ADR-0273 d6): for the song, or for this track alone.
    menu.addItem("Auto Fades...", [safe = SafePointer<ArrangementView>(this)] {
        if (safe) safe->showAutoFades(std::nullopt);
    });
    // A track's own Auto Fades fade its audio clips, so only an audio track offers them.
    if (const auto *target = reader().findTrack(track); target != nullptr && target->kind == "audio")
        menu.addItem("Auto Fades on This Track...", [safe = SafePointer<ArrangementView>(this), track] {
            if (safe) safe->showAutoFades(track);
        });
    addLaneMenu(menu, track);
    menu.addSeparator();
    menu.addCommandItem(&commands.manager, AppCommands::GroupTracks);
    const auto *target = reader().findTrack(track);
    const bool isGroup = target && target->kind == "group";
    if (contextTrack == 0)
        menu.addCommandItem(&commands.manager, AppCommands::UngroupTracks);
    else
        addTrackAction(AppCommands::UngroupTracks, "Ungroup Tracks", isGroup, [safe = SafePointer<ArrangementView>(this), track] {
            if (safe)
                safe->root.groupTracks(true, track);
        });
    // Live's colour chooser at the menu's foot (Live 12 manual 2.3.2); on a group, the command that
    // gives what it holds its colour (manual 18.3).
    menu.addSeparator();
    if (isGroup) {
        menu.addItem(kAssignGroupedClipColour, [safe = SafePointer<ArrangementView>(this), track] {
            if (safe)
                safe->assignGroupColour(track);
        });
        // The way into a group for a return (ADR-0247 d2): a new return inside it, after what it
        // holds, lettered with the group's initial ("DA"). The Create menu's keeps Live's foot.
        menu.addItem("Insert Return Track in Group", [safe = SafePointer<ArrangementView>(this), track] {
            if (safe)
                safe->root.insertReturnTrack(track);
        });
    } else if (target && (!target->clips.empty() || !target->takeClips.empty())) {
        menu.addItem(kAssignClipColour, [safe = SafePointer<ArrangementView>(this), track] {
            if (safe)
                safe->assignColourToClips(track, false);
        });
    }
    addColours();
    return menu;
}
void ArrangementView::contextMenu(juce::Point<int> where, bool header, const engine::AutomationLaneNode *lane,
                                  const std::function<void(juce::PopupMenu &)> &configure) {
    const auto local = canvas.getLocalPoint(nullptr, where);
    auto menu = contextMenuItems(header, lane, std::max<std::int64_t>(0, geometry.tick(local.x)));
    if (configure)
        configure(menu);
    presentContextMenu(where, header, lane, std::move(menu));
}
void ArrangementView::presentContextMenu(juce::Point<int> where, bool header,
                                        const engine::AutomationLaneNode *lane, juce::PopupMenu menu) {
    if (onContextMenu)
        onContextMenu(where, header, lane, menu);
    else
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetScreenArea({where.x, where.y, 1, 1}));
}
bool ArrangementView::selectionMenu(bool header) {
    const auto at = [](const juce::Component &component, double x, int y) {
        return component.localPointToGlobal(juce::Point<int>(
            juce::roundToInt(std::clamp(x, 0., static_cast<double>(std::max(0, component.getWidth() - 1)))),
            std::clamp(y, 0, std::max(0, component.getHeight() - 1))));
    };
    if (!header && (loopSelected || selectedLocator != 0 || selectedMeter >= 0)) {
        auto tick = loopSelected ? loopOf(reader().transport()).start : selectedMeter;
        if (selectedLocator != 0)
            if (const auto *snapshot = reader().get()) {
                const auto locators = locatorsOf(*snapshot);
                if (const auto *locator = locatorById(locators, selectedLocator))
                    tick = locator->pos;
            }
        if (tick >= 0 && scrub.isShowing()) {
            const auto where = at(scrub, geometry.x(tick),
                                  loopSelected ? 0 : static_cast<int>(ScrubArea::kBraceHeight));
            scrub.menu(loopSelected ? -1 : tick, loopSelected).showMenuAsync(
                juce::PopupMenu::Options{}.withTargetComponent(&scrub).withTargetScreenArea({where.x, where.y, 1, 1}));
        }
        return true;
    }
    const auto &selection = geometry.selection;
    const int rowTop = geometry.rowTop(reader(), selection.track);
    const bool trackOnly = selection.track != 0 && !selection.marked && selection.start == selection.end &&
                           selection.clip == 0 && selection.pickedClips.empty();
    if (header || trackOnly)
        contextMenu(at(headers, headers.getWidth() / 2, rowTop + 8), true);
    else {
        const auto tick = selection.start == selection.end ? selection.insert : std::min(selection.start, selection.end);
        const auto y = rowTop + geometry.heightFor(selection.track) / 2;
        contextMenu(at(canvas, geometry.x(tick), y), false, automationLaneAt(y));
    }
    return true;
}
bool ArrangementView::menuKeyChanged(bool isKeyDown, bool header) {
#if JUCE_WINDOWS || JUCE_LINUX || JUCE_BSD
    // JUCE reports the physical Menu key through keyStateChanged on Windows and X11.
    const bool down = root.input.down(kMenuKey);
    const bool pressed = isKeyDown && down && !menuKeyHeld_;
    menuKeyHeld_ = down;
    if (pressed && !juce::ModifierKeys::getCurrentModifiers().isAnyModifierKeyDown())
        return selectionMenu(header);
#else
    juce::ignoreUnused(isKeyDown, header);
#endif
    return false;
}
const engine::AutomationLaneNode *ArrangementView::automationLaneAt(int y) const {
    if (!root.automationMode())
        return nullptr;
    const auto *current = root.current().get(); // the root holds it: the pointer outlives this call
    if (current == nullptr)
        return nullptr;
    int top = 0;
    const auto row = geometry.rowAt(reader(), y, &top);
    const auto rows = geometry.rows(reader());
    if (row >= rows.size())
        return nullptr;
    const auto id = rows[row].track->id;
    if (geometry.foldedTracks.contains(id))
        return nullptr;
    top += geometry.heightFor(id);
    if (y < top)
        return root.automationOverlayShown(id) ? envelopeOf(*current, root.automationTarget(id)).lane : nullptr;
    if (root.automationLanesExpanded(id))
        for (const auto &lane : root.additionalAutomationLanes(id)) {
            top += laneHeight(id, lane.target, lane.height);
            if (y < top)
                return envelopeOf(*current, lane.target).lane;
        }
    return nullptr;
}

bool ArrangementView::setClipFades(clip_edit::FadeRelation relation, clip_edit::FadeEdge edge,
        std::span<const std::int64_t> clips, std::optional<clip_edit::TimePoint> length, std::int64_t pointer) {
    if (clips.empty()) return false;
    clip_edit::FadeChange change;
    change.relation = relation;
    change.pointer = clip_edit::TimePoint{0, pointer};
    clip_edit::FadeSideEdit side;
    side.length = length;
    if (edge != clip_edit::FadeEdge::Out) change.in = side;
    if (edge != clip_edit::FadeEdge::In) change.out = side;
    if (edge == clip_edit::FadeEdge::Both && length) change.linkLengthsFrom = clip_edit::FadeEdge::In;
    auto edit = clip_edit::prepareSetFades(root.editStore(), clips, change, clips.front());
    startNewFadesFromChosen(edit.requests); // a fade made where there was none: the chosen curve
    const bool hasChanges = !edit.requests.empty();
    if (!root.commitEdit(std::move(edit))) return false;
    if (hasChanges) lastFade_ = std::move(change);
    return true;
}

void ArrangementView::enterFadeLength(clip_edit::FadeRelation relation, clip_edit::FadeEdge edge,
                                      std::vector<std::int64_t> clips) {
    if (auto *existing = fadeLengthPrompt_.getComponent()) {
        fadeLengthPrompt_ = nullptr;
        delete existing;
    }
    auto *prompt = new juce::AlertWindow("Set Fades", "Enter a length in milliseconds or beats (for example, 0.5 beat).",
                                         juce::MessageBoxIconType::NoIcon, this);
    fadeLengthPrompt_ = prompt;
    prompt->addTextEditor("fadeLength", "5 ms", "Length");
    prompt->addButton("Set Fades", 1, juce::KeyPress(juce::KeyPress::returnKey));
    prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<ArrangementView> safe(this);
    juce::Component::SafePointer<juce::AlertWindow> promptSafe(prompt);
    const auto *store = &root.editStore();
    prompt->enterModalState(true, juce::ModalCallbackFunction::create(
        [safe, promptSafe, store, relation, edge, clips = std::move(clips)](int choice) {
            if (choice != 1 || !safe || !promptSafe || store != &safe->root.editStore()) return;
            auto text = promptSafe->getTextEditorContents("fadeLength").trim();
            const bool musical = text.endsWithIgnoreCase("beats") || text.endsWithIgnoreCase("beat");
            if (musical) text = text.dropLastCharacters(text.endsWithIgnoreCase("beats") ? 5 : 4);
            else if (text.endsWithIgnoreCase("ms")) text = text.dropLastCharacters(2);
            const auto amount = valueNumber(text);
            const auto units = musical ? static_cast<long double>(textproj::kPPQ) : 1e6L;
            const auto duration = amount ? std::round(static_cast<long double>(*amount) * units) : -1.L;
            if (!amount || *amount < 0. || duration >= static_cast<long double>(std::numeric_limits<std::int64_t>::max())) {
                safe->root.say("Enter a nonnegative fade length in milliseconds or beats.");
                return;
            }
            safe->setClipFades(relation, edge, clips, clip_edit::TimePoint{musical ? 0 : 1,
                                static_cast<std::int64_t>(duration)}, safe->geometry.selection.insert);
        }), true);
}

juce::PopupMenu ArrangementView::clipFadeMenu(const engine::Snapshot &snapshot, std::span<const std::int64_t> selected,
                                            std::int64_t pointer) {
    using clip_edit::FadeEdge;
    using clip_edit::FadeRelation;
    juce::PopupMenu menu;
    std::vector<std::int64_t> clips;
    std::set<std::int64_t> withIn, withOut;
    const std::set<std::int64_t> picks(selected.begin(), selected.end());
    std::set<std::int64_t> audio;
    for (const auto &track : snapshot.tracks) {
        if (!track) continue;
        for (const auto &clip : track->clips) {
            if (!clip || !clip->audio || !picks.contains(clip->id)) continue;
            audio.insert(clip->id);
            if (fadeHandles(*clip, true).peakTicks > 0) withIn.insert(clip->id);
            if (fadeHandles(*clip, false).peakTicks > 0) withOut.insert(clip->id);
        }
    }
    std::ranges::copy_if(selected, std::back_inserter(clips), [&](const auto id) { return audio.contains(id); });
    if (clips.empty()) return menu;
    const auto *store = &root.editStore();
    juce::Component::SafePointer<ArrangementView> safe(this);
    const auto active = [safe, store] { return safe && store == &safe->root.editStore(); };
    constexpr std::array edges{std::pair{FadeEdge::In, "Fade In"}, std::pair{FadeEdge::Out, "Fade Out"},
                               std::pair{FadeEdge::Both, "Both Ends (Linked)"}};
    for (const auto &[edge, name] : edges) {
        menu.addItem(juce::String(name) + " (5 ms)", [safe, active, clips, edge, pointer] {
            if (active()) safe->setClipFades(FadeRelation::SameLength, edge, clips, clip_edit::TimePoint{1, 5'000'000}, pointer);
        });
    }
    juce::PopupMenu sharing;
    constexpr std::array relations{std::pair{FadeRelation::SameLength, "Same Length"},
        std::pair{FadeRelation::Graded, "Graded by Time"}, std::pair{FadeRelation::SameShare, "Same Share of Each Clip"},
        std::pair{FadeRelation::ToPointer, "To the Pointer"}, std::pair{FadeRelation::ToNextClip, "To the Next Clip"}};
    for (const auto &[relation, label] : relations) {
        juce::PopupMenu sides;
        for (const auto &[edge, name] : edges) {
            if (edge == FadeEdge::Both && (relation == FadeRelation::ToPointer || relation == FadeRelation::ToNextClip))
                continue; // One edge follows the actual point. Linking would move the other at a different point.
            sides.addItem(name, [safe, active, clips, relation, edge, pointer] {
                if (!active()) return;
                if (relation == FadeRelation::ToPointer || relation == FadeRelation::ToNextClip)
                    safe->setClipFades(relation, edge, clips, std::nullopt, pointer);
                else
                    safe->enterFadeLength(relation, edge, clips);
            });
        }
        sharing.addSubMenu(label, std::move(sides));
    }
    menu.addSubMenu("Set Fades", std::move(sharing));
    if (clips.size() > 1) {
        juce::PopupMenu laws;
        for (const auto &[curve, label] : std::array{std::pair{3, "Equal Power"}, std::pair{1, "Equal Gain"}}) {
            laws.addItem(label, [safe, active, clips, curve] {
                if (active()) safe->root.commitEdit(clip_edit::prepareCrossfade(safe->root.editStore(), clips, {}, curve, {}, safe->root.editRate()));
            });
        }
        menu.addSubMenu("Crossfade", std::move(laws));
    }
    menu.addSeparator();
    menu.addItem("Copy Fades", clips.size() == 1, false, [safe, active, clips] {
        if (!active()) return;
        auto clipboard = clip_edit::copyFades(safe->root.editStore(), clips.front());
        if (clipboard.ok) safe->copiedFades_ = std::move(clipboard);
        else safe->root.say(std::move(clipboard.error));
    });
    menu.addItem("Paste Fades", copiedFades_.ok, false, [safe, active, clips] {
        if (active()) safe->root.commitEdit(clip_edit::preparePasteFades(safe->root.editStore(), clips, safe->copiedFades_));
    });
    menu.addItem("Repeat Last Fade", lastFade_.has_value(), false, [safe, active, clips, pointer] {
        if (!active() || !safe->lastFade_) return;
        auto change = *safe->lastFade_;
        change.pointer = clip_edit::TimePoint{0, pointer};
        auto repeated = clip_edit::prepareRepeatFade(safe->root.editStore(), clips, change, clips.front());
        safe->startNewFadesFromChosen(repeated.requests);
        safe->root.commitEdit(std::move(repeated));
    });
    for (const auto &[edge, name] : std::array{std::pair{FadeEdge::In, "Remove Fade In"},
                                             std::pair{FadeEdge::Out, "Remove Fade Out"}}) {
        const bool hasFade = !(edge == FadeEdge::In ? withIn : withOut).empty();
        menu.addItem(name, hasFade, false, [safe, active, clips, edge] {
            if (active()) safe->root.commitEdit(clip_edit::prepareRemoveFades(safe->root.editStore(), clips, edge));
        });
    }
    return menu;
}

namespace {
// Why a clip has no stretch of its file to lay a copied volume curve by: it loops, ADI does not know its media's
// sample rate (its pool row or media info is missing), or it plays no single forward stretch of its file.
enum class CurveWindowMiss { Loops, UnknownRate, NoStretch };

// The stretch of its file a clip plays, in playback order (a reversed clip's runs down), and how many of its
// frames pass in a second as it plays: what clip_volume::copy lays a curve by. When there is none, curveMiss
// says why.
std::optional<clip_volume::CopyWindow> volumeCurveWindow(const engine::ClipNode &clip, const engine::TempoMap *tempoMap,
                                                         CurveWindowMiss &curveMiss) {
    if (clip.loopEnabled) {
        curveMiss = CurveWindowMiss::Loops;
        return std::nullopt;
    }
    curveMiss = CurveWindowMiss::NoStretch;
    if (!clip.audio || clip.lengthTicks <= 0 || clip.posTicks < 0 ||
        clip.posTicks > std::numeric_limits<std::int64_t>::max() - clip.lengthTicks)
        return std::nullopt;
    const auto rate = clip.audio->mediaInfo ? clip.audio->mediaInfo->sampleRate.value_or(0) : 0;
    if (rate <= 0) {
        curveMiss = CurveWindowMiss::UnknownRate;
        return std::nullopt;
    }
    const ClipSourceMap source(clip, tempoMap, static_cast<double>(rate));
    const auto end = clip.posTicks + clip.lengthTicks;
    const auto heard = source.framesAcross(clip.posTicks, end);
    if (heard.repeats || !(heard.first.to > heard.first.from))
        return std::nullopt;
    const double seconds = tempoMap != nullptr ? tempoMap->ticksToSeconds(end) - tempoMap->ticksToSeconds(clip.posTicks)
                                               : static_cast<double>(clip.lengthTicks) * .5 / static_cast<double>(textproj::kPPQ);
    if (!(seconds > 0.) || !std::isfinite(seconds))
        return std::nullopt;
    clip_volume::CopyWindow window;
    window.firstFrame = clip.audio->reverse ? heard.first.to : heard.first.from;
    window.lastFrame = clip.audio->reverse ? heard.first.from : heard.first.to;
    window.framesPerSecond = (heard.first.to - heard.first.from) / seconds;
    return window;
}
} // namespace

bool ArrangementView::copyClipVolumeCurve(std::int64_t clip) {
    const auto snapshot = root.current();
    const auto *source = snapshot ? fadeEditorClip(*snapshot, clip) : nullptr;
    if (source == nullptr) {
        root.say("Select an audio clip to copy its volume curve.");
        return false;
    }
    if (!source->volumeCurve || source->volumeCurve->empty()) {
        root.say("This clip's volume curve has no points to copy.");
        return false;
    }
    auto sourceMiss = CurveWindowMiss::NoStretch;
    const auto window = volumeCurveWindow(*source, reader().tempo(), sourceMiss);
    if (!window) {
        root.say(sourceMiss == CurveWindowMiss::Loops         ? "A clip that loops has no single stretch of its file to copy the volume curve from."
                 : sourceMiss == CurveWindowMiss::UnknownRate ? "ADI does not know this clip's sample rate, so it cannot copy its volume curve."
                                                              : "This clip plays no stretch of its file to copy the volume curve from.");
        return false;
    }
    copiedVolumeCurve_ = CopiedVolumeCurve{*source->volumeCurve, *window};
    return true;
}

bool ArrangementView::pasteClipVolumeCurve(std::span<const std::int64_t> clips, clip_volume::CopyMode mode) {
    const auto snapshot = root.current();
    if (!copiedVolumeCurve_ || !snapshot)
        return false;
    std::vector<OpRequest> requests;
    std::size_t fellOff = 0, cutClips = 0, looping = 0, unknownRate = 0, untaken = 0;
    for (const auto id : clips) {
        const auto *target = fadeEditorClip(*snapshot, id);
        if (target == nullptr)
            continue;
        auto targetMiss = CurveWindowMiss::NoStretch;
        const auto window = volumeCurveWindow(*target, reader().tempo(), targetMiss);
        if (!window) {
            ++(targetMiss == CurveWindowMiss::Loops ? looping : targetMiss == CurveWindowMiss::UnknownRate ? unknownRate : untaken);
            continue;
        }
        clip_volume::CopyResult laid;
        try {
            laid = clip_volume::copy(copiedVolumeCurve_->points, copiedVolumeCurve_->window, *window, mode);
        } catch (const std::exception &) {
            ++untaken; // too short a clip, or one too fine for the curve's precision, takes nothing
            continue;
        }
        fellOff += laid.droppedPoints;
        if (laid.droppedPoints > 0)
            ++cutClips;
        const auto stored = target->volumeCurve ? *target->volumeCurve : clip_volume::Envelope{};
        if (laid.points == stored)
            continue;
        auto request = clip_volume::set(id, laid.points);
        request.label = mode == clip_volume::CopyMode::FitToClip ? "Paste Volume Curve, Fit to Clip" : "Paste Volume Curve";
        requests.push_back(std::move(request));
    }
    if (requests.empty()) {
        root.say(looping > 0       ? "A clip that loops takes no copied volume curve."
                 : unknownRate > 0 ? "ADI does not know the clip's sample rate, so it takes no copied volume curve."
                 : untaken > 0     ? "The clip has no stretch of its file fine enough to take the copied volume curve."
                                   : "The clips already have that volume curve.");
        return false;
    }
    if (!root.submitEdits(std::move(requests)))
        return false;
    // ADI says how many points fell off the end (sheet fades-3, 3); a paste that lost none takes back what the
    // last one said.
    if (!curvePasteNote_.empty() && root.error() == curvePasteNote_)
        root.say({});
    curvePasteNote_.clear();
    if (fellOff > 0) {
        juce::String told;
        told << static_cast<int>(fellOff) << (fellOff == 1 ? " point" : " points") << " of the volume curve fell off the end of "
             << static_cast<int>(cutClips) << (cutClips == 1 ? " clip." : " clips.");
        curvePasteNote_ = told.toStdString();
        root.say(curvePasteNote_);
    }
    return true;
}

juce::PopupMenu ArrangementView::clipVolumeCurveMenu(const engine::Snapshot &snapshot, std::span<const std::int64_t> selected) {
    juce::PopupMenu menu;
    std::vector<std::int64_t> clips;
    for (const auto id : selected)
        if (fadeEditorClip(snapshot, id) != nullptr)
            clips.push_back(id);
    if (clips.empty())
        return menu;
    const auto *store = &root.editStore();
    juce::Component::SafePointer<ArrangementView> safe(this);
    const auto active = [safe, store] { return safe && store == &safe->root.editStore(); };
    const auto *only = clips.size() == 1 ? fadeEditorClip(snapshot, clips.front()) : nullptr;
    menu.addItem("Copy Volume Curve", only != nullptr && only->volumeCurve && !only->volumeCurve->empty(), false,
                 [safe, active, clips] {
                     if (active())
                         safe->copyClipVolumeCurve(clips.front());
                 });
    menu.addItem("Paste Volume Curve", copiedVolumeCurve_.has_value(), false, [safe, active, clips] {
        if (active())
            safe->pasteClipVolumeCurve(clips, clip_volume::CopyMode::FromStart);
    });
    menu.addItem("Paste Volume Curve, Fit to Clip", copiedVolumeCurve_.has_value(), false, [safe, active, clips] {
        if (active())
            safe->pasteClipVolumeCurve(clips, clip_volume::CopyMode::FitToClip);
    });
    return menu;
}

juce::PopupMenu ArrangementView::contextMenuItems(bool header, const engine::AutomationLaneNode *lane,
                                                std::optional<std::int64_t> pointerTick) {
    auto menu = header ? headerMenu() : juce::PopupMenu();
    if (!header) {
        auto &commands = root.commands();
        commands.activate(root);
        using Command = AppCommands;
        const auto addActive = [&commands, &menu](Command::Id id) {
            juce::ApplicationCommandInfo info(id);
            commands.getCommandInfo(id, info);
            if ((info.flags & juce::ApplicationCommandInfo::isDisabled) == 0)
                menu.addCommandItem(&commands.manager, id);
        };
        const auto &sel = geometry.selection;
        const bool clips = sel.clip != 0 || !sel.pickedClips.empty();
        const bool time = !clips && sel.start != sel.end;
        if (canvas.hasAutomationSelection()) {
            for (const auto id : {Command::Cut, Command::Copy, Command::Paste, Command::Duplicate, Command::DeleteTrack})
                menu.addCommandItem(&commands.manager, id);
            menu.addSeparator();
        } else if (clips || time) {
            for (const auto id : {Command::Cut, Command::Copy, Command::Paste, Command::Duplicate})
                addActive(id);
            juce::Component::SafePointer<ArrangementView> safe(this);
            menu.addItem("Delete", [safe] {
                if (safe != nullptr)
                    safe->canvas.editMaterialSelection(false);
            });
            if (const auto current = root.current()) {
                if (clips) {
                    const auto ids = geometry.selectedClips();
                    const auto activation = deactivateClips(current->tracks, ids);
                    if (!activation.ops.empty())
                        menu.addItem(activation.ops.front().payload.value("muted", false) ? "Deactivate" : "Activate", [safe] {
                            if (safe != nullptr)
                                safe->canvas.editMaterialSelection(true);
                        });
                    if (root.grooves.available && ids.size()==1) addActive(Command::ExtractGroove);
                    if (!deleteFades(current->tracks, ids).ops.empty())
                        addActive(Command::DeleteFades);
                    if (auto fades = clipFadeMenu(*current, ids, pointerTick.value_or(sel.insert)); fades.getNumItems() > 0)
                        menu.addSubMenu("Fades", std::move(fades));
                    if (auto curveItems = clipVolumeCurveMenu(*current, ids); curveItems.getNumItems() > 0)
                        menu.addSubMenu("Volume Curve", std::move(curveItems));
                    auto colour = colourIndex(sel.track);
                    if (const auto *track = reader().findTrack(sel.track))
                        for (const auto &clip : track->clips)
                            if (clip->id == sel.clip)
                                colour = clip->color.value_or(colour);
                    menu.addCustomItem(1, std::make_unique<ColourChooser>([safe, ids](int index) {
                        if (safe == nullptr)
                            return;
                        std::vector<OpRequest> ops;
                        for (const auto id : ids) {
                            const auto details = engine::readClipDetails(safe->root.editStore(), id, false);
                            if (!details.clip) {
                                safe->root.say(details.error);
                                return;
                            }
                            auto edit = recolourClip(*details.clip, index);
                            for (auto &op : edit.ops)
                                ops.push_back(std::move(op));
                        }
                        if (!ops.empty() && safe->root.submitEdits(std::move(ops)))
                            safe->changed();
                    }, colour), nullptr, "Clip Colour");
                } else {
                    const auto fade = createFades(current->tracks, geometry.selectedTracks(reader()), sel.start, sel.end);
                    if (fade.crossfade || !fade.ops.empty())
                        addActive(Command::CreateFade);
                }
            }
            addActive(Command::CropClip);
            addActive(Command::ConsolidateMidi);
            addActive(Command::LoopSelection);
            addActive(Command::ReverseAudio);
            menu.addSeparator();
            if (clips) {
                addActive(Command::Split);
                addActive(Command::RenameTrack);
                if (root.hasObjectInfo())
                    menu.addItem("Edit Info Text", !root.editStore().readOnly(), false, [safe, clipId = sel.clip] {
                        if (safe)
                            safe->root.editObjectInfo("clip", clipId);
                    });
                if (const auto snapshot = root.current(); snapshot && root.locateClipMedia) {
                    const auto clipId = sel.clip;
                    for (const auto &track : snapshot->tracks) {
                        if (!track) continue;
                        const auto found = std::find_if(track->clips.begin(), track->clips.end(), [clipId](const auto &clip) {
                            return clip->id == clipId;
                        });
                        if (found == track->clips.end()) continue;
                        const auto &clip = **found;
                        if (clip.audio && root.clipMediaOffline(clip) && clip.audio->mediaInfo) {
                            menu.addItem("Locate Missing Sample...", [safe, clipId] {
                                if (safe && safe->root.locateClipMedia) safe->root.locateClipMedia(clipId);
                            });
                        }
                        break;
                    }
                }
            } else {
                for (const auto id : {Command::CutTime, Command::CopyTime, Command::PasteTime, Command::DuplicateTime,
                                      Command::DeleteTime, Command::InsertSilence})
                    addActive(id);
            }
            menu.addSeparator();
        } else if (!commands.clipClipboard().empty()) {
            addActive(Command::Paste);
            menu.addSeparator();
        }
        menu.addCommandItem(&commands.manager, AppCommands::InsertAudioTrack);
        menu.addCommandItem(&commands.manager, AppCommands::InsertMidiTrack);
        // The lanes' menu sets the grid as well (§6.10).
        menu.addSeparator();
        addGridItems(menu);
        root.addReenableAutomation(menu, lane);
        if (lane) {
            AutomationTarget target;
            target.ownerKind = lane->ownerKind;
            target.ownerId = lane->ownerId;
            target.paramRef = lane->paramRef;
            root.addAutomationDeleteItem(menu, target);
        }
    }
    return menu;
}
std::int64_t ArrangementView::colourIndex(std::int64_t track) const {
    const auto rows = geometry.rows(reader());
    const auto at = rows.find(track);
    if (at == rows.size())
        return -1;
    if (const auto &own = rows[at].track->color; own && *own >= 0 && *own < kPaletteColours)
        return *own;
    // The colour its place gives it (look::trackColour): the palette's measured row, in turn.
    return static_cast<std::int64_t>(at % 14);
}
bool ArrangementView::recolour(std::int64_t index) {
    const auto current = root.current();
    if (!current)
        return false;
    auto edit = colourTracks(current->tracks, geometry.selectedTracks(reader()), index, "Recolour Track");
    if (!edit.refusal.empty()) {
        root.say(edit.refusal);
        return false;
    }
    return edit.ops.empty() || root.submitEdits(std::move(edit.ops));
}
bool ArrangementView::assignGroupColour(std::int64_t groupId) {
    return assignColourToClips(groupId != 0 ? groupId : geometry.selection.track, true);
}
bool ArrangementView::assignColourToClips(std::int64_t trackId, bool grouped) {
    const auto current = root.current();
    const auto *source = current ? current->findTrack(trackId) : nullptr;
    if (!source || grouped != (source->kind == "group")) {
        root.say(grouped ? "Select a group track to give what it holds its colour." : "That track is gone.");
        return false;
    }
    // Read the current palette index when the menu action runs (ADR-0201).
    const auto &own = source->color;
    const auto index = own && *own >= 0 && *own < kPaletteColours ? *own : colourIndex(trackId);
    if (index < 0)
        return false;
    auto tracks = grouped ? heldBy(current->tracks, trackId) : std::vector<std::int64_t>{};
    const auto *label = grouped ? kAssignGroupedClipColour : kAssignClipColour;
    auto edit = grouped ? colourTracks(current->tracks, tracks, index, label) : TrackEdit{};
    tracks.push_back(trackId);
    for (const auto id : tracks) {
        const auto *track = current->findTrack(id);
        if (!track)
            continue;
        for (const auto *clips : {&track->clips, &track->takeClips})
            for (const auto &clip : *clips)
                if (clip && clip->color != index)
                    edit.ops.push_back(track_edits_detail::op("clip.setColor", {{"id", clip->id}, {"color", index}}, label));
    }
    return root.submitEdits(std::move(edit.ops));
}
void ArrangementView::addGridItems(juce::PopupMenu &menu) {
    using Geometry = ArrangementGeometry;
    const auto &grid = geometry.grid;
    // The menu answers after this returns: a choice made once the window has gone does nothing.
    juce::Component::SafePointer<ArrangementView> safe(this);
    auto choose = [safe](bool fixed, int narrow, double quarters) {
        return [safe, fixed, narrow, quarters] {
            if (safe == nullptr)
                return;
            auto &chosen = safe->geometry.grid;
            chosen.fixed = fixed;
            if (fixed)
                chosen.fixedQuarters = quarters;
            else
                chosen.narrow = narrow;
            safe->changed();
        };
    };
    juce::PopupMenu adaptive, fixed;
    for (std::size_t i = 0; i < Geometry::kAdaptiveNames.size(); ++i) {
        const int narrow = static_cast<int>(i) - Geometry::kGridNarrowest;
        adaptive.addItem(Geometry::kAdaptiveNames[i], true, !grid.fixed && grid.narrow == narrow,
                         choose(false, narrow, 0));
    }
    for (double quarters = Geometry::kWidestGrid; quarters >= Geometry::kFinestGrid; quarters /= 2)
        fixed.addItem(gridLabel(quarters, false), true, grid.fixed && grid.fixedQuarters == quarters,
                      choose(true, 0, quarters));
    menu.addSubMenu("Adaptive Grid", adaptive);
    menu.addSubMenu("Fixed Grid", fixed);
    menu.addCommandItem(&root.commands().manager, AppCommands::TripletGrid);
    menu.addCommandItem(&root.commands().manager, AppCommands::SnapToGrid);
}
int ArrangementView::edgeScrollStep(int position, int length) noexcept {
    // How far past the edge zone's inner line, as a step: a few points at its rim, up to a track
    // a step well past it.
    const int depth = position < kScrollEdge ? position - kScrollEdge
                    : position > length - kScrollEdge ? position - (length - kScrollEdge) : 0;
    return depth == 0 ? 0 : (depth > 0 ? 1 : -1) * std::min(48, 2 + std::abs(depth) / 2);
}
bool ArrangementView::edgeScroll(int x, int y, bool sideways, bool upAndDown) {
    bool moved = false;
    if (upAndDown) {
        // The tracks scroll above the foot: its top is their bottom.
        const int bottom = geometry.footTop(reader());
        const int before = geometry.scrollY;
        geometry.scrollY = std::clamp(before + edgeScrollStep(y, bottom), 0, geometry.maxScroll(reader()));
        moved = geometry.scrollY != before;
    }
    if (sideways) {
        const int width = canvas.getWidth();
        const double before = geometry.left;
        geometry.pan(edgeScrollStep(x, width));
        if (geometry.left != before) {
            moved = true;
            followPaused = true; // a sideways scroll pauses Follow (§6.2)
        }
    }
    // The mixer's rows follow the lanes: re-placed on the next frame.
    if (moved)
        root.mark(DirtySet::Layout);
    return moved;
}
void ArrangementView::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    dismissInlineEditors();
    const auto inLanes = e.getEventRelativeTo(&canvas);
    if (const auto zoom = wheelTimeZoom(e.mods); zoom != WheelTimeZoom::None) {
        const auto selected = zoom == WheelTimeZoom::Selection && root.commands().zoomOnSelection()
            ? std::optional{geometry.anchor(root.timelineTick())} : std::nullopt;
        zoomTimeWithWheel(geometry, w, inLanes.position.x, canvas.getWidth(), selected);
    } else if (e.mods.isAltDown()) {
        if (const auto *track = geometry.trackAt(reader(), inLanes.y))
            geometry.wheelHeight(reader(), track->id, static_cast<int>(w.deltaY * 100));
        else if (const auto lane = zoomedLaneSpan(); lane && lane->contains(inLanes.y))
            geometry.resizeZoomedLane(geometry.zoomHeight + static_cast<int>(w.deltaY * 100));
    } else if (e.mods.isShiftDown()) {
        const float delta = shiftedWheelDelta(w);
        geometry.pan(-static_cast<double>(delta) * 300.);
        if (delta != 0.f)
            followPaused = true; // a sideways scroll pauses Follow (§6.2)
    } else {
        geometry.pan(-w.deltaX * 300);
        if (w.deltaX != 0)
            followPaused = true;
        geometry.scrollY =
            std::clamp(geometry.scrollY - static_cast<int>(w.deltaY * 300), 0, geometry.maxScroll(reader()));
    }
    changed(Persist::Debounced);
}
void ArrangementView::mouseMagnify(const juce::MouseEvent &e, float factor) {
    if (!std::isfinite(factor) || factor <= 0.f || factor == 1.f)
        return;
    // JUCE forwards magnify from the child under the pointer. The track names and
    // the Overview may start at a different x than the lanes.
    const auto inLanes = e.getEventRelativeTo(&canvas);
    if (e.mods.isAltDown()) {
        if (const auto *track = geometry.trackAt(reader(), inLanes.y)) {
            const auto height = std::clamp(static_cast<double>(geometry.heightFor(track->id)) * factor,
                                           static_cast<double>(ArrangementGeometry::kMinTrackHeight),
                                           static_cast<double>(ArrangementGeometry::kMaxTrackHeight));
            geometry.resizeTrack(track->id, static_cast<int>(std::lround(height)));
        } else if (const auto lane = zoomedLaneSpan(); lane && lane->contains(inLanes.y)) {
            const auto height = std::clamp(static_cast<double>(geometry.zoomHeight) * factor,
                                           static_cast<double>(ArrangementGeometry::kMinTrackHeight),
                                           static_cast<double>(ArrangementGeometry::kMaxTrackHeight));
            geometry.resizeZoomedLane(static_cast<int>(std::lround(height)));
        } else {
            return;
        }
    } else {
        geometry.zoom(factor, inLanes.position.x);
    }
    changed(Persist::Debounced);
}
void TimelineRuler::paint(juce::Graphics &g) {
    // The beat-time ruler draws plain labels above thin ticks. A signature change starts a new
    // bar where it falls, and the beats follow its signature (Live 12 manual 6.1).
    g.fillAll(look::band);
    const auto &geo = view.geometry;
    const auto &meters = view.reader().meters();
    const auto from = geo.tick(0.), to = geo.tick(static_cast<double>(getWidth()));
    // The spacing from the signature at the left edge: every beat, or every few beats, while they
    // are 40 points apart; else every bar, every second, every fourth and so on.
    const auto &first = meterAt(from, meters);
    const double beatPx = 4. / std::max<double>(1, first.denominator) * geo.scale;
    constexpr auto labelSpacing = ArrangementGeometry::kRulerLabelSpacing;
    std::int64_t beatStep = 1;
    while (beatStep < first.numerator && static_cast<double>(beatStep) * beatPx < labelSpacing)
        beatStep *= 2;
    const bool beats = beatStep < first.numerator;
    std::int64_t barStep = 1;
    while (static_cast<double>(barStep) * beatPx * first.numerator < labelSpacing)
        barStep *= 2;
    const int foot = getHeight();
    const auto ink = look::rulerLabel.interpolatedWith(look::band, .5f);
    g.setFont(look::font(look::fontField, true));
    const auto tickMark = [&](int x, int height) {
        g.setColour(ink);
        g.fillRect(x, foot - height, 1, height);
    };
    const auto label = [&](int x, const juce::String &text) {
        g.setColour(look::textOnBand);
        g.drawText(text, x + 4, 1, 60, 16, juce::Justification::centredLeft);
    };
    // From a bar before the left edge, so a bar's later beats still show.
    forEachBar(from - first.barTicks(), to, meters, [&](std::int64_t tick, std::int64_t bar) {
        const int x = static_cast<int>(geo.drawableX(tick));
        if (beats || (bar - 1) % barStep == 0) {
            label(x, juce::String(bar));
            tickMark(x, 12);
        } else if (beatPx * first.numerator >= 8)
            tickMark(x, 5);
        if (!beats)
            return;
        const auto &m = meterAt(tick, meters);
        const auto beatTicks = textproj::kWhole / std::max<std::int64_t>(1, m.denominator);
        // A change part-way through a bar cuts it short (Live's fragmentary bar, manual 6.5): its
        // beats stop where the next signature begins. Live crosshatches the fragment; ADI does not yet.
        auto until = std::numeric_limits<std::int64_t>::max();
        for (const auto &next : meters)
            if (next.start_ticks > tick) {
                until = next.start_ticks;
                break;
            }
        for (std::int64_t b = beatStep; b < m.numerator && tick + b * beatTicks < until; b += beatStep) {
            const int beatX = static_cast<int>(geo.drawableX(tick + b * beatTicks));
            label(beatX, juce::String(bar) + "." + juce::String(b + 1));
            tickMark(beatX, 5);
        }
    });
    geo.forEachRulerSubdivision(from, to, meters, [&](std::int64_t tick, const std::optional<BarPosition> &at) {
        const int x = static_cast<int>(geo.drawableX(tick));
        if (at)
            label(x, juce::String(at->bar) + "." + juce::String(at->beat) + "." + juce::String(at->sixteenth));
        tickMark(x, at ? 5 : 3);
    });
    paintTempos(g);
    view.canvas.paintAutomationRulerTicks(g, getWidth(), foot);
}
void TimelineRuler::paintTempos(juce::Graphics &g) const {
    const auto *tempo = view.reader().tempo();
    if (!tempo || tempo->events.size() < 2 || getWidth() <= 0) return;
    const auto &geometry = view.geometry;
    const auto from = geometry.tick(0.), to = geometry.tick(getWidth());
    const auto &events = tempo->events;
    auto event = std::upper_bound(events.begin(), events.end(), from,
                                  [](auto tick, const auto &e) { return tick < e.posTicks; });
    if (event != events.begin()) --event;
    const int top = getHeight() - kTempoRowHeight;
    g.setFont(look::font(look::fontCaption));
    for (; event != events.end() && event->posTicks <= to; ++event) {
        const int x = juce::roundToInt(std::clamp(geometry.x(event->posTicks), 0., static_cast<double>(getWidth())));
        const auto next = std::next(event);
        const int right = next != events.end() && next->posTicks <= to
            ? juce::roundToInt(geometry.x(next->posTicks)) : getWidth();
        g.setColour(look::accent);
        if (event->posTicks >= from) g.fillRect(x, top + 2, 1, 8);
        g.drawText(juce::String(event->bpm, std::round(event->bpm) == event->bpm ? 0 : 2) + " BPM",
                   x + 4, top, std::clamp(right - x - 4, 0, kTempoLabelWidth), kTempoRowHeight,
                   juce::Justification::centredLeft, false);
    }
}
std::int64_t TimelineRuler::tempoPosition(const juce::MouseEvent &e) const {
    const auto &geometry = view.geometry;
    if (const auto *tempo = view.reader().tempo();
        tempo && tempo->events.size() >= 2 && getWidth() > 0 &&
        e.position.y >= static_cast<float>(getHeight() - kTempoRowHeight)) {
        // Use the same visible ticks and pixel positions as paintTempos. Hit areas can overlap.
        const auto from = geometry.tick(0.), to = geometry.tick(getWidth());
        const int click = static_cast<int>(std::floor(e.position.x));
        std::optional<std::int64_t> nearest;
        float best = 4.f;
        int bestX = -1;
        for (const auto &event : tempo->events) {
            if (event.posTicks < from) continue;
            if (event.posTicks > to) break;
            const int x = juce::roundToInt(std::clamp(geometry.x(event.posTicks), 0., static_cast<double>(getWidth())));
            if (x >= getWidth()) break;
            if (std::abs(x - click) > 3) continue;
            // A bar owns its whole column. Between bars use the actual pointer, and on
            // coincident bars take the last painted event, the one with the label.
            const float distance = x == click ? 0.f : std::abs(static_cast<float>(x) + .5f - e.position.x);
            if (distance < best || (distance == best && x == bestX)) {
                nearest = event.posTicks;
                best = distance;
                bestX = x;
            }
        }
        if (nearest) return *nearest;
    }
    const auto at = geometry.tick(e.position.x);
    return std::max<std::int64_t>(0, view.snaps(e.mods) ? geometry.snap(at, false) : at);
}
void TimelineRuler::beginTempoEdit(std::int64_t at) {
    const auto *tempo = view.reader().tempo();
    if (!tempo) return;
    tempoEditing_ = at;
    const int width = std::min(kTempoLabelWidth, getWidth());
    const int x = juce::roundToInt(std::clamp(view.geometry.x(at), 0., static_cast<double>(getWidth() - width)));
    tempoEditor.setBounds(x, 0, width, getHeight());
    tempoEditor.setText(juce::String(tempo->bpmAt(at), 2), false);
    tempoEditor.setVisible(true);
    tempoEditor.selectAll();
    focusIfShowing(tempoEditor);
}
void TimelineRuler::mouseDown(const juce::MouseEvent &e) {
    view.dismissInlineEditors();
    view.canvas.clearAutomationSelection();
    tempoMenuPressed_ = e.mods.isPopupMenu();
    if (tempoMenuPressed_) {
        const auto *tempo = view.reader().tempo();
        if (!tempo) return;
        const auto at = tempoPosition(e);
        const bool exists = std::ranges::any_of(tempo->events, [at](const auto &event) { return event.posTicks == at; });
        juce::PopupMenu menu;
        menu.addItem(exists ? "Edit Tempo Change" : "Insert Tempo Change", [safe = SafePointer<TimelineRuler>(this), at] {
            if (safe) safe->beginTempoEdit(at);
        });
        if (onTempoMenu)
            onTempoMenu(menu);
        else
            menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
        return;
    }
    last = e.position;
    pressMoved_ = false;
    view.followPaused = true; // a click on the beat-time ruler pauses Follow (§6.2)
}
void TimelineRuler::mouseDrag(const juce::MouseEvent &e) {
    if (tempoMenuPressed_) return;
    // Nothing pans or zooms until the pointer has really moved: a slip on a double-click's first click does not.
    pressMoved_ = pressMoved_ || movedPastSlop(e);
    if (!pressMoved_) return;
    auto d = e.position - last;
    view.geometry.pan(-d.x);
    if (d.y != 0.f && view.root.commands().zoomInRuler())
        view.geometry.zoom(std::exp(d.y * .02), e.position.x);
    last = e.position;
    view.changed(ArrangementView::Persist::OnRelease);
}
void TimelineRuler::mouseUp(const juce::MouseEvent &e) {
    // SC-491: the pointer can move again after the last drag event.
    if (e.position != last)
        mouseDrag(e);
    if (std::exchange(pressMoved_, false))
        view.root.flushPersist();
}
void TimelineRuler::mouseDoubleClick(const juce::MouseEvent &e) {
    if (!e.mods.isPopupMenu()) view.fit(view.geometry.selection.start != view.geometry.selection.end);
}
int TrackHeaderList::nameLeft(std::uint32_t depth) const noexcept {
    // One band per group the track sits in, as many as leave the name some room.
    const auto room = static_cast<std::uint32_t>(std::max(0, getWidth() - 60) / ArrangementView::kGroupBand);
    return 2 + static_cast<int>(std::min({depth, room, kMaxBands})) * ArrangementView::kGroupBand;
}
juce::Rectangle<float> TrackHeaderList::foldSwitch(std::uint32_t depth, int top) const noexcept {
    return {static_cast<float>(nameLeft(depth) + 3), static_cast<float>(top) + 3, 13, 13};
}
namespace {
bool sameAutomationDevice(const AutomationTarget &a, const AutomationTarget &b) noexcept {
    const bool device = a.ownerKind == "device";
    return device == (b.ownerKind == "device") && (!device || a.ownerId == b.ownerId);
}
juce::String automationChooserLabel(const AutomationTarget &target, bool device) {
    if (device)
        return target.ownerKind == "device" ? juce::String::fromUTF8(target.device.c_str()) : juce::String("Mixer");
    if (target.ownerKind == "track") {
        if (target.paramRef == "volume")
            return "Track Volume";
        if (target.paramRef == "pan")
            return "Track Panning";
        if (target.paramRef == "mute")
            return "Speaker On";
    }
    return juce::String::fromUTF8(target.paramName.c_str());
}
juce::String automationLaneLabel(const AutomationTarget &target) {
    const auto parameter = automationChooserLabel(target, false);
    return target.ownerKind == "device" ? automationChooserLabel(target, true) + " / " + parameter : parameter;
}
bool hasAutomationPoints(const engine::Snapshot &snapshot, const AutomationTarget &target) {
    const auto envelope = envelopeOf(snapshot, target);
    return envelope.data != nullptr && !envelope.data->points.empty();
}
struct HeaderChooserBoxes {
    juce::Rectangle<int> device, parameter, recordQuantize, playQuantize;
};
HeaderChooserBoxes headerChooserBoxes(int x, int width, int top, int height, bool midi, bool automation) noexcept {
    HeaderChooserBoxes boxes;
    const bool quantizeFits = midi && height >= 56 && width >= 50;
    if (quantizeFits) {
        boxes.recordQuantize = {x, top + 21, width, 14};
        boxes.playQuantize = {x, top + 37, width, 14};
    }
    if (!automation || width < 38)
        return boxes;

    const int split = TrackHeaderList::kSplitLine;
    const int standardHeight = 16;
    const int standardEnd = 46 + standardHeight;
    const int standardWithQuantizeEnd = 81 + 14;
    const int compactWithQuantizeEnd = 67 + 14;
    const int chooserWidth = std::min(width, 116);
    if (quantizeFits && height < compactWithQuantizeEnd + split) {
        // Keep quantize beside automation when the row cannot hold four fields.
        constexpr int quantizeWidth = 36, gap = 3, minimumChooserWidth = 38;
        const int automationWidth = width - quantizeWidth - gap;
        if (automationWidth >= minimumChooserWidth) {
            boxes.device = {x, top + 21, automationWidth, 14};
            boxes.parameter = {x, top + 37, automationWidth, 14};
            boxes.recordQuantize = {x + automationWidth + gap, top + 21, quantizeWidth, 14};
            boxes.playQuantize = {x + automationWidth + gap, top + 37, quantizeWidth, 14};
        }
    } else if (height >= (quantizeFits ? standardWithQuantizeEnd : standardEnd) + split) {
        boxes.device = {x, top + 26, chooserWidth, standardHeight};
        boxes.parameter = {x, top + 46, chooserWidth, standardHeight};
        if (quantizeFits) {
            boxes.recordQuantize.setY(top + 65);
            boxes.playQuantize.setY(top + 81);
        }
    } else {
        // Fit both or leave the collapsed header to its title, fold and menu.
        constexpr int compactTop = 19, gap = 2;
        const int field = std::min(14, (height - split - compactTop - gap) / 2);
        if (field >= 9) {
            boxes.device = {x, top + compactTop, chooserWidth, field};
            boxes.parameter = {x, top + compactTop + field + gap, chooserWidth, field};
            if (quantizeFits) {
                boxes.recordQuantize.setY(top + 51);
                boxes.playQuantize.setY(top + 67);
            }
        }
    }
    return boxes;
}
} // namespace

void TrackHeaderList::paint(juce::Graphics &g) {
    // Live's track header's first column: the track's colour, its fold switch and its name;
    // the panel's grey under the last track. A track in a group sits past a band in the group's
    // colour, one for each group it is in (Live 12 manual 18.3).
    g.fillAll(look::panel);
    int y = -view.geometry.scrollY;
    // The colour of the group at each depth: the walk goes down the tree, so above any row they
    // are its own groups'.
    std::array<juce::Colour, kMaxBands> groups{};
    const auto &folded = view.root.state().foldedGroups;
    const auto automationSnapshot = view.root.automationMode() ? view.root.current() : nullptr;
    const auto rows = view.geometry.rows(view.reader());
    const auto foot = view.geometry.footStart(rows);
    for (const auto row : rows) {
        // The foot stands at the bottom, over what scrolls under it, a rule above it.
        if (row.position == foot) {
            y = view.geometry.footTop(view.reader());
            g.setColour(look::panel);
            g.fillRect(0, y, getWidth(), getHeight() - y);
            g.setColour(look::separator);
            g.fillRect(0, y - 2, getWidth(), 2);
        }
        const auto *t = row.track;
        const auto colour = view.colourFor(row.position);
        if (row.place.group && row.place.depth < groups.size())
            groups[row.place.depth] = colour;
        const int h = view.geometry.heightFor(t->id);
        if (h == 0)
            continue; // left out by the project view, or folded away
        g.setColour(look::separator);
        g.fillRect(0, y, 2, h);
        g.fillRect(0, y + h - 2, getWidth(), 2);
        const int x = nameLeft(row.place.depth);
        // A line in each of its groups' colours down the whole row, so a group's lines run unbroken
        // past its tracks' feet (the Arrangement sheet).
        for (int band = 0; 2 + band * ArrangementView::kGroupBand < x; ++band) {
            g.setColour(groups[static_cast<std::size_t>(band)]);
            g.fillRect(2 + band * ArrangementView::kGroupBand, y, ArrangementView::kGroupLine, h);
        }
        g.setColour(colour);
        g.fillRect(x, y, getWidth() - x, h - 2);
        const auto fold = foldSwitch(row.place.depth, y);
        const auto ink = colour.darker(1.6f);
        g.setColour(ink);
        g.drawEllipse(fold.reduced(0.6f), 1.2f);
        if (row.place.group) {
            // Live 12's group switch: three lines, the top one out to the left while the group
            // is open, level while it is folded, as the manual's two figures show it.
            const bool closed = folded.count(t->id) != 0;
            for (int line = 0; line < 3; ++line) {
                const float shift = closed ? 0.f : line == 0 ? -1.f : 1.f;
                g.fillRect(fold.getCentreX() - 3.f + shift, fold.getCentreY() - 3.6f + 3.f * static_cast<float>(line),
                           6.f, 1.2f);
            }
        } else {
            const float angle = view.geometry.foldedTracks.contains(t->id) ? 0.f : juce::MathConstants<float>::halfPi;
            look::triangle(g, fold.reduced(3.5f), angle, ink);
        }
        const auto addLane = automationLaneButtonBox(t->id, row.place.depth, y, true);
        const auto toggleLanes = automationLaneButtonBox(t->id, row.place.depth, y, false);
        const auto toggleTakes = takeLaneToggleBox(*t, row.place.depth, y);
        if (t->id != renaming_) {
            const int titleEnd = !toggleLanes.isEmpty() ? toggleLanes.getX()
                               : !addLane.isEmpty()    ? addLane.getX() : getWidth();
            const int badgeSpace = t->frozen ? 14 : 0;
            g.setColour(look::ink);
            g.setFont(look::font(look::fontBody, true));
            controls::drawTrackTitle(g, {x + 23, y + 2, std::max(0, titleEnd - x - 25 - badgeSpace), 15},
                                     juce::String::fromUTF8(trackHeaderName(*t, row.number()).c_str()),
                                     t->frozen && t->freezeStale);
            if (t->frozen)
                controls::frozenTrackBadge(g, {static_cast<float>(titleEnd - 14), static_cast<float>(y + 3), 11, 11});
        }
        if (!toggleTakes.isEmpty()) {
            // The take lanes' switch on the header's second line, as the take lanes sheet draws it
            // (ADR-0247 d1): the shared button with a lanes glyph (the main lane's thick bar, the take
            // lanes thinner and indented under it), lit while they show, and the lane count beside it.
            const auto state = view.geometry.takeLanesOpen(*t) ? controls::ButtonState::On : controls::ButtonState::Rest;
            const auto box = toggleTakes.toFloat();
            controls::button(g, box, state);
            g.setColour(controls::labelColour(state));
            g.fillRoundedRectangle(box.getX() + 5.f, box.getY() + 3.f, 12.f, 2.6f, 1.f);
            g.fillRoundedRectangle(box.getX() + 8.f, box.getY() + 7.f, 9.f, 1.8f, .9f);
            g.fillRoundedRectangle(box.getX() + 8.f, box.getY() + 10.f, 9.f, 1.8f, .9f);
            const auto count = t->takeLanes.size();
            g.setColour(look::ink);
            g.setFont(look::font(look::fontSmall, true));
            g.drawText(juce::String(static_cast<int>(count)) + (count == 1 ? " take lane" : " take lanes"),
                       toggleTakes.getRight() + 6, toggleTakes.getY(),
                       std::max(0, getWidth() - toggleTakes.getRight() - 10), toggleTakes.getHeight(),
                       juce::Justification::centredLeft, true);
        }
        if (!addLane.isEmpty())
            controls::button(g, addLane.toFloat(), controls::ButtonState::Rest, "+", look::fontLabel);
        if (!toggleLanes.isEmpty()) {
            const bool expanded = view.root.automationLanesExpanded(t->id);
            controls::button(g, toggleLanes.toFloat(), controls::ButtonState::Rest);
            look::triangle(g, toggleLanes.toFloat().reduced(4.f),
                           expanded ? juce::MathConstants<float>::halfPi : 0.f, look::text);
        }
        if (automationSnapshot) {
            const bool midi = isMidiTrack(*t);
            const int below = takeSwitchRow(*t, row.place.depth);
            const auto device = automationChooserBox(row.place.depth, y + below, h - below, true, midi);
            const auto parameter = automationChooserBox(row.place.depth, y + below, h - below, false, midi);
            if (!device.isEmpty()) {
                const float font = std::min(static_cast<float>(look::fontSmall), static_cast<float>(device.getHeight() - 1));
                if (view.root.automationOverlayShown(t->id)) {
                    const auto target = view.root.automationTarget(t->id);
                    controls::chooser(g, device.toFloat(), automationChooserLabel(target, true), font);
                    controls::chooser(g, parameter.toFloat(), automationChooserLabel(target, false), font);
                    if (hasAutomationPoints(*automationSnapshot, target)) {
                        g.setColour(look::record);
                        g.fillEllipse(static_cast<float>(parameter.getX() + 2),
                                      static_cast<float>(parameter.getCentreY()) - 1.5f, 3.f, 3.f);
                    }
                } else {
                    controls::chooser(g, device.toFloat(), "None", font);
                    controls::chooser(g, parameter.toFloat(), {}, font, false);
                }
            }
        }
        if (t->id == view.geometry.selection.track && keyboardFocus_ && hasKeyboardFocus(false)) {
            g.setColour(look::focus);
            g.drawRect(x, y, getWidth() - x, std::min(h - 2, 18), 2);
        }
        // ADI's Rec-Q and Play-Q (MR V.2 §9) on a MIDI track's header: what new recordings are
        // quantized to ([1/16] or [Free]) and the live quantization (a grid or Off).
        if (isMidiTrack(*t))
            for (const bool record : {true, false})
                if (const auto box = quantizeBox(row.place.depth, y + takeSwitchRow(*t, row.place.depth),
                                                 h - takeSwitchRow(*t, row.place.depth), record);
                    !box.isEmpty()) {
                    // Each opens a menu: the shared chooser, which draws the arrow.
                    const auto value = record ? recordQuantizeText(t->recording) : playQuantizeText(t->recording);
                    controls::chooser(g, box.toFloat(), juce::String(record ? "Rec-Q " : "Play-Q ") + juce::String(value),
                                      look::fontSmall);
                    if (!record && t->recording.playEnabled) {
                        g.setColour(look::playQuantize);
                        g.drawRoundedRectangle(box.toFloat().reduced(.5f), look::radiusBox, 1.f);
                    }
                }
        const int stackHeight = view.geometry.stackHeightFor(t->id);
        if (stackHeight > h) {
            int laneTop = y + h;
            for (const auto &lane : view.root.additionalAutomationLanes(t->id)) {
                const int laneHeight = view.laneHeight(t->id, lane.target, lane.height);
                if (laneTop < getHeight() && laneTop + laneHeight > 0) {
                    g.setColour(look::separator);
                    g.fillRect(0, laneTop, getWidth(), laneHeight);
                    for (int band = 0; 2 + band * ArrangementView::kGroupBand < x; ++band) {
                        g.setColour(groups[static_cast<std::size_t>(band)]);
                        g.fillRect(2 + band * ArrangementView::kGroupBand, laneTop, ArrangementView::kGroupLine,
                                   laneHeight);
                    }
                    g.setColour(look::panel);
                    g.fillRect(x, laneTop, getWidth() - x, laneHeight - 1);
                    g.setColour(colour);
                    g.fillRect(x, laneTop, 2, laneHeight - 1);
                    const auto remove = automationLaneRemoveBox(row.place.depth, laneTop, laneHeight);
                    controls::button(g, remove.toFloat(), controls::ButtonState::Rest,
                                     juce::String::fromUTF8("−"), look::fontLabel);
                    g.setColour(look::text);
                    g.setFont(look::font(look::fontSmall));
                    g.drawText(automationLaneLabel(lane.target), x + 6, laneTop,
                               std::max(0, remove.getX() - x - 10), laneHeight - 1, juce::Justification::centredLeft);
                }
                laneTop += laneHeight;
            }
        }
        y += stackHeight;
        for (const auto &take : view.geometry.takeLanes(*t)) {
            const int laneHeight = ArrangementGeometry::takeLaneHeight;
            const bool audition = view.takeAuditioned(t->id, take.id);
            g.setColour(audition ? colour : look::panel);
            g.fillRect(x, y, getWidth() - x, laneHeight - 2);
            g.setColour(audition ? look::ink : look::textOnBand);
            g.setFont(look::font(look::fontSmall));
            const auto name = juce::String::fromUTF8(take.name.c_str());
            const juce::String action = audition ? "Auditioning" : take.muted ? "Muted" : "Audition";
            auto box = juce::Rectangle<int>{x + 7, y, std::max(0, getWidth() - x - 12), laneHeight - 2};
            g.drawFittedText(action, box.removeFromRight(std::min(68, box.getWidth() / 2)),
                             juce::Justification::centredRight, 1);
            g.drawFittedText(name, box, juce::Justification::centredLeft, 1);
            if (keyboardFocus_ && view.takeHeaderTarget && view.takeHeaderTarget->track == t->id &&
                view.takeHeaderTarget->lane == take.id) {
                g.setColour(look::focus);
                g.drawRect(x, y, getWidth() - x, laneHeight - 2);
            }
            g.setColour(look::separator);
            g.fillRect(x, y + laneHeight - 2, getWidth() - x, 2);
            y += laneHeight;
        }
        if (view.geometry.hasTakeLaneFooter(*t)) {
            constexpr int height = ArrangementGeometry::takeLaneFooterHeight;
            g.setColour(look::panel);
            g.fillRect(x, y, getWidth() - x, height);
            const auto button = takeLaneInsertBox(row.place.depth, y);
            // Its key stands beside it, in the track controls' column (MixerPanel::paint), as the sheet
            // draws it.
            if (!button.isEmpty()) {
                controls::button(g, button.toFloat(), controls::ButtonState::Rest);
                g.setColour(controls::labelColour(controls::ButtonState::Rest));
                g.setFont(look::font(look::fontSmall, true));
                g.drawFittedText("+ Insert Take Lane", button.reduced(2, 0), juce::Justification::centred, 1);
            }
            y += height;
        }
    }
    // Where the dragged tracks would land: a line at their depth, or the group they would go into.
    // White, edged in black, to read on every title's colour and on the rule between rows.
    if (moving_) {
        const int x = nameLeft(drop_.depth);
        // Keep the theme's bright line unless its text has the same polarity as the edge.
        const auto dropColour = std::abs(look::textBright.getPerceivedBrightness() - look::ink.getPerceivedBrightness()) >= .5f
                                    ? look::textBright : look::ink.contrasting();
        if (drop_.into != 0) {
            const juce::Rectangle<int> box(x, view.geometry.rowTop(view.reader(), drop_.into), getWidth() - x,
                                           view.geometry.heightFor(drop_.into) - 2);
            g.setColour(look::ink);
            g.drawRect(box, 4);
            g.setColour(dropColour);
            g.drawRect(box.reduced(1), 2);
        } else {
            g.setColour(look::ink);
            g.fillRect(x, drop_.y - 2, getWidth() - x, 4);
            g.setColour(dropColour);
            g.fillRect(x, drop_.y - 1, getWidth() - x, 2);
        }
    }
}
void TrackHeaderList::resized() {
    if (renaming_ != 0)
        beginRename(renaming_, false);
}
bool TrackHeaderList::beginRename(std::int64_t track, bool selectTrack) {
    // The name as it is now, not as this window last drew it.
    const auto now = view.root.current();
    const auto *t = now->findTrack(track);
    if (t == nullptr)
        return false;
    // Its title bar where this window draws it; a track newer than this frame below the rows,
    // until the next frame's rows place it (ArrangementView::applyView).
    const auto rows = view.geometry.rows(view.reader());
    const int top = view.geometry.rowTop(view.reader(), track);
    const int y = top >= 0 ? top : view.geometry.tracksHeight(view.reader()) - view.geometry.scrollY;
    std::uint32_t depth = 0;
    const auto at = rows.find(track);
    if (at < rows.size())
        depth = rows[at].place.depth;
    renaming_ = track;
    if (selectTrack) {
        view.geometry.selection.track = track;
        view.root.publishSelection(AdiRootComponent::SelectionOrigin::Arrangement);
    }
    const int x = nameLeft(depth) + 2;
    editor.setBounds(x, y + 3, std::max(0, getWidth() - x - 4), 24);
    if (!editor.isVisible() || editor.getName() != juce::String(track)) {
        editor.setName(juce::String(track));
        editor.setText(juce::String::fromUTF8(t->name.c_str()), false);
        editor.selectAll();
    }
    editor.setVisible(true);
    if (editor.isShowing())
        focusIfShowing(editor);
    repaint();
    return true;
}
bool TrackHeaderList::commitRename() {
    const auto id = renaming_;
    if (id == 0)
        return false;
    const auto now = view.root.current();
    const auto *t = now->findTrack(id);
    if (t == nullptr)
        return true;
    // An empty name gives the track its default name back, as Live (walk-A A34).
    const auto text = renamedTrackName(*t, editor.getText().toStdString());
    if (t->name == text)
        return true;
    return view.root.submitEdit("track.rename", {{"id", id}, {"name", text}}, "Change \"Track Name\"");
}
void TrackHeaderList::endRename() {
    renaming_ = 0;
    editor.setName({});
    editor.setVisible(false);
    if (view.canvas.isShowing())
        focusIfShowing(view.canvas);
    repaint();
}
juce::Rectangle<int> TrackHeaderList::quantizeBox(std::uint32_t depth, int top, int height, bool record) const noexcept {
    const int x = nameLeft(depth) + 4;
    const auto boxes = headerChooserBoxes(x, getWidth() - x - 6, top, height, true, view.root.automationMode());
    return record ? boxes.recordQuantize : boxes.playQuantize;
}
juce::Rectangle<int> TrackHeaderList::automationChooserBox(std::uint32_t depth, int top, int height,
                                                           bool device, bool midi) const noexcept {
    const int x = nameLeft(depth) + 4;
    const auto boxes = headerChooserBoxes(x, getWidth() - x - 6, top, height, midi, view.root.automationMode());
    return device ? boxes.device : boxes.parameter;
}
juce::Rectangle<int> TrackHeaderList::automationLaneButtonBox(std::int64_t track, std::uint32_t depth, int top,
                                                              bool add) const noexcept {
    if (!view.root.automationMode() || view.geometry.foldedTracks.contains(track) || getWidth() - nameLeft(depth) < 60)
        return {};
    if (add ? !view.root.automationOverlayShown(track) : view.root.additionalAutomationLanes(track).empty())
        return {};
    constexpr int size = 14, gap = 3, padding = 4;
    const int offset = add ? 0 : size + gap;
    return {getWidth() - padding - size - offset, top + 2, size, size};
}
juce::Rectangle<int> TrackHeaderList::takeLaneToggleBox(const engine::TrackNode &track, std::uint32_t depth,
                                                       int top) const noexcept {
    if (!ArrangementGeometry::supportsTakeLanes(track) ||
        (track.takeLanes.empty() && !view.geometry.shownTakeLanes.contains(track.id)))
        return {};
    // On its own line under the name, where the header is tall enough to have one.
    const int left = nameLeft(depth) + 4;
    if (view.geometry.heightFor(track.id) < kTakeSwitchTop + kTakeSwitchHeight + 4 || getWidth() - left < 30)
        return {};
    return {left, top + kTakeSwitchTop, 22, kTakeSwitchHeight};
}
int TrackHeaderList::takeSwitchRow(const engine::TrackNode &track, std::uint32_t depth) const noexcept {
    return takeLaneToggleBox(track, depth, 0).isEmpty() ? 0 : kTakeSwitchHeight + 4;
}
juce::Rectangle<int> TrackHeaderList::takeLaneInsertBox(std::uint32_t depth, int top) const noexcept {
    // The take lanes sheet's button, at most as wide as the sheet draws it.
    constexpr int height = ArrangementGeometry::takeLaneFooterHeight;
    const int left = nameLeft(depth) + 4;
    return {left, top + 3, std::clamp(getWidth() - left - 4, 0, 116), height - 6};
}
juce::Rectangle<int> TrackHeaderList::automationLaneRemoveBox(std::uint32_t depth, int top, int height) const noexcept {
    constexpr int size = 14, padding = 4;
    return getWidth() - nameLeft(depth) > padding + size && height >= size
               ? juce::Rectangle<int>(getWidth() - padding - size, top + (height - size) / 2, size, size)
               : juce::Rectangle<int>();
}
juce::PopupMenu TrackHeaderList::automationChooserMenu(std::int64_t track, bool device) {
    juce::PopupMenu menu;
    const auto current = view.root.current();
    if (!current || current->findTrack(track) == nullptr)
        return menu;
    const bool overlay = view.root.automationOverlayShown(track);
    if (!device && !overlay)
        return menu;
    const auto shown = view.root.automationTarget(track);
    // Live lists the devices in chain order before Mixer.
    auto choices = view.root.automationChoices(track);
    std::stable_partition(choices.begin(), choices.end(), [](const auto &t) { return t.ownerKind == "device"; });
    const juce::Component::SafePointer<TrackHeaderList> safe(this);
    if (device)
        menu.addItem("None", true, !overlay, [safe, track] {
            if (safe)
                safe->view.root.hideAutomationOverlay(track);
        });
    for (auto it = choices.begin(); it != choices.end(); ++it) {
        const auto &target = *it;
        const auto inDevice = [&target](const auto &other) { return sameAutomationDevice(target, other); };
        if (device ? std::any_of(choices.begin(), it, inDevice) : !inDevice(shown))
            continue;

        juce::PopupMenu::Item item(automationChooserLabel(target, device));
        item.itemID = menu.getNumItems() + 1;
        item.isTicked = overlay && (device ? inDevice(shown) : target == shown);
        const bool authored = device
            ? std::any_of(choices.begin(), choices.end(), [&](const auto &parameter) {
                return inDevice(parameter) && hasAutomationPoints(*current, parameter);
            })
            : hasAutomationPoints(*current, target);
        if (showAutomatedOnly_ && !authored)
            continue;
        if (authored) {
            auto dot = std::make_unique<juce::DrawablePath>();
            juce::Path circle;
            circle.addEllipse(0.f, 0.f, 6.f, 6.f);
            dot->setPath(circle);
            dot->setFill(static_cast<juce::Colour>(look::record));
            item.image = std::move(dot);
        }
        auto choice = target;
        // A device opens on its first parameter the list shows, and Mixer on Track Volume (SC-547, SC-553).
        const auto opening = [&](auto &&usable) {
            const auto volume = std::find_if(choices.begin(), choices.end(), [&](const auto &candidate) {
                return candidate.ownerKind == "track" && candidate.paramRef == "volume" && usable(candidate);
            });
            return volume != choices.end() ? volume : std::find_if(choices.begin(), choices.end(), usable);
        };
        const auto listed = [&](const auto &candidate) {
            return inDevice(candidate) && (!showAutomatedOnly_ || hasAutomationPoints(*current, candidate));
        };
        if (device) {
            if (const auto first = opening(listed); first != choices.end())
                choice = *first;
        }
        if (device && !overlay && view.root.automationLanesExpanded(track)) {
            const auto &pinned = view.root.additionalAutomationLanes(track);
            const auto available = opening([&](const auto &candidate) {
                return listed(candidate) && std::none_of(pinned.begin(), pinned.end(), [&](const auto &lane) {
                    return lane.target == candidate;
                });
            });
            if (available != choices.end())
                choice = *available;
        }
        item.action = [safe, track, device, choice = std::move(choice)] {
            if (!safe)
                return;
            auto &root = safe->view.root;
            const auto shownNow = root.automationTarget(track);
            if (device && root.automationOverlayShown(track) && sameAutomationDevice(choice, shownNow))
                return;
            root.showAutomation(track, choice);
        };
        menu.addItem(std::move(item));
    }
    if (!device && !showAutomatedOnly_ && shown.ownerKind != "device" &&
        std::any_of(choices.begin(), choices.end(), isSongTempo) &&
        std::none_of(choices.begin(), choices.end(), [](const auto &choice) { return choice.paramRef == "grooveAmount"; }))
        menu.addItem("Global Groove Amount (requires Groove Pool)", false, false, [] {});
    if (device)
        menu.addItem("Show Automated Parameters Only", true, showAutomatedOnly_, [safe] {
            if (safe)
                safe->showAutomatedOnly_ = !safe->showAutomatedOnly_;
        });
    return menu;
}
juce::PopupMenu TrackHeaderList::quantizeMenu(std::int64_t track, bool record) {
    juce::PopupMenu menu;
    const auto *t = view.reader().findTrack(track);
    if (t == nullptr)
        return menu;
    const auto &o = t->recording;
    const bool on = record ? o.recordEnabled : o.playEnabled;
    const auto &grid = record ? o.recordGrid : o.playGrid;
    const juce::Component::SafePointer<TrackHeaderList> safe(this);
    menu.addSectionHeader(record ? "Record Quantization" : "Live Quantization");
    if (record) {
        // SC-562 (ADR-0286 d1, d3): Live's nine choices in Live's words; the four triplet ones only
        // where the song can store them (staged 1.32), as the staged output modes are (ui_mixer).
        const auto shown = recordQuantizeChoice(o);
        const bool tripletStorage = hasRecordQuantizeTripletStorage(view.root.editStore());
        for (const auto &entry : kRecordQuantizeEntries)
            if (tripletStorage || entry.triplets.empty())
                menu.addItem(juce::String(entry.words.data(), entry.words.size()), true, shown == entry.token,
                             [safe, track, token = std::string(entry.token)] {
                                 if (safe != nullptr)
                                     safe->view.root.setQuantize(track, true, token);
                             });
        return menu;
    }
    menu.addItem(record ? "Free" : "Off", true, !on, [safe, track, record] {
        if (safe != nullptr)
            safe->view.root.setQuantize(track, record, "off");
    });
    for (const char *choice : kQuantizeGrids)
        menu.addItem(choice, true, on && grid == choice, [safe, track, record, choice] {
            if (safe != nullptr)
                safe->view.root.setQuantize(track, record, choice);
        });
    return menu;
}
bool TrackHeaderList::focusSelected() {
    auto &selection = view.geometry.selection;
    if (selection.track == 0 || !view.geometry.shown(selection.track) || !view.reader().findTrack(selection.track))
        return false;
    // Esc only moves the keyboard to the selected track's title: the selection (time, clips, loop,
    // locator, meter) stays as it was (the director, 2 December).
    view.reveal(selection.track);
    view.changed();
    keyboardFocus_ = true;
    // Already holding the focus from a click, the titles get no focus change to show the panel mark
    // by: the keyboard moved it here all the same.
    const bool hadFocus = hasKeyboardFocus(false);
    focusIfShowing(*this);
    if (hadFocus)
        view.root.keyboardMovedFocus();
    repaint();
    return true;
}
bool TrackHeaderList::keyStateChanged(bool down) { return view.menuKeyChanged(down, true); }
void TrackHeaderList::mouseDown(const juce::MouseEvent &e) {
    view.dismissInlineEditors();
    pressMoved_ = false;
    resizeDelta_ = 0;
    if (keyboardFocus_) {
        keyboardFocus_ = false;
        repaint();
    }
    // A lane action can change the row under a double-click before the second press arrives.
    const bool repeated = e.getNumberOfClicks() > 1;
    if (repeated && laneButtonPressed_)
        return;
    laneButtonPressed_ = false;
    if (const auto *track = view.geometry.takeLaneFooterAt(view.reader(), e.y)) {
        foldPressed_ = true;
        resizeId = moveId_ = 0;
        const auto rows = view.geometry.rows(view.reader());
        const auto at = rows.find(track->id);
        if (!repeated && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu() && at < rows.size()) {
            const int top = view.geometry.rowTop(view.reader(), track->id) + view.geometry.rowHeight(*track) -
                            ArrangementGeometry::takeLaneFooterHeight;
            if (takeLaneInsertBox(rows[at].place.depth, top).contains(e.getPosition())) {
                laneButtonPressed_ = true;
                view.insertTakeLane(track->id);
            }
        }
        return;
    }
    if (const auto take = view.geometry.takeLaneAt(view.reader(), e.y)) {
        focusIfShowing(*this);
        view.takeHeaderTarget = ArrangementView::TakeHeaderTarget{take->track->id, take->lane->id};
        repaint();
        foldPressed_ = true;
        resizeId = moveId_ = 0;
        if (e.mods.isPopupMenu()) {
            const auto track = take->track->id;
            const auto lane = take->lane->id;
            juce::PopupMenu menu;
            menu.addItem("Audition Take Lane", !take->lane->muted, view.takeAuditioned(track, lane),
                [safe = SafePointer<TrackHeaderList>(this), track, lane] {
                    if (safe)
                        safe->view.toggleTakeAudition(track, lane);
                });
            view.presentContextMenu(localPointToGlobal(e.getPosition()), true, nullptr, std::move(menu));
        } else if (!take->lane->muted) {
            view.toggleTakeAudition(take->track->id, take->lane->id);
        }
        return;
    }
    view.takeHeaderTarget.reset();
    view.releaseTakeSelection();
    view.canvas.clearAutomationSelection();
    if (view.loopSelected || view.selectedLocator != 0) {
        view.loopSelected = false;
        view.selectedLocator = 0;
        view.scrub.repaint();
        view.repaint();
    }
    if (view.selectedMeter >= 0) {
        view.selectedMeter = -1; // a click on a title lets a selected marker go
        view.scrub.repaint();
    }
    int top = 0;
    const auto rows = view.geometry.rows(view.reader());
    const auto at = view.geometry.rowAt(view.reader(), e.y, &top);
    const auto position = e.getPosition();
    const bool popup = e.mods.isPopupMenu();
    const bool anchored = at < rows.size() && rows[at].place.foot();
    ordinaryLane_.reset();
#if JUCE_MAC
    const bool severalLanes = e.mods.isCommandDown();
#else
    const bool severalLanes = e.mods.isAltDown();
#endif
    const bool split = at < rows.size() && onResizeEdge(e.y - top, view.geometry.heightFor(rows[at].track->id), anchored);
    foldPressed_ = false;
    resizeId = moveId_ = 0;
    resizeLane_ = false;
    resizeBefore_.reset();
    moving_ = false;
    selectOnUp_ = 0;
    const auto snapshotResize = [&] {
        const auto &geo = view.geometry;
        resizeBefore_.emplace(ResizeRestore{geo.height, geo.heights, geo.foldedTracks, geo.zoomHeight, geo.zoomedLaneExtra});
    };
    if (at < rows.size()) {
        const auto &row = rows[at];
        const auto track = row.track->id;
        const auto depth = row.place.depth;
        const int height = view.geometry.heightFor(track);
        if (int laneTop = top + height; e.y >= laneTop) {
            // The zoomed lane's split line resizes it, as a track's: the drag sets the zoom size.
            if (const auto zoomed = view.zoomedLane(); zoomed && zoomed->first == track && !popup && !repeated &&
                                                       e.mods.isLeftButtonDown())
                if (const auto span = view.zoomedLaneSpan();
                    span && onResizeEdge(e.y - span->getStart(), span->getLength(), false)) {
                    focusIfShowing(*this);
                    view.selectAutomationLane(track, zoomed->second);
                    resizeLane_ = true;
                    initialHeight = view.geometry.zoomHeight;
                    snapshotResize();
                    return;
                }
            for (const auto &lane : view.root.additionalAutomationLanes(track)) {
                const int laneHeight = view.laneHeight(track, lane.target, lane.height);
                if (e.y < laneTop + laneHeight) {
                    if (popup) {
                        const auto current = view.root.current();
                        const auto *envelope = current ? envelopeOf(*current, lane.target).lane : nullptr;
                        const juce::Component::SafePointer<TrackHeaderList> safe(this);
                        juce::PopupMenu menu;
                        view.addLaneMenu(menu, track);
                        view.root.addTrackAutomationDeleteItem(menu, track);
                        if (lane.target.ownerKind == "device") {
                            juce::PopupMenu deviceMenu;
                            view.root.addDeviceAutomationDeleteItem(deviceMenu, lane.target.ownerId);
                            if (deviceMenu.getNumItems() != 0)
                                menu.addSubMenu(juce::String::fromUTF8(lane.target.device.c_str()), deviceMenu);
                        }
                        menu.addSeparator();
                        menu.addItem("Remove Automation Lane", [safe, track, target = lane.target] {
                            if (safe)
                                safe->view.root.removeAutomationLane(track, target);
                        });
                        const auto where = e.getScreenPosition();
                        if (view.onContextMenu)
                            view.onContextMenu(where, true, envelope, menu);
                        else
                            menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this)
                                                   .withTargetScreenArea({where.x, where.y, 1, 1}));
                    } else if (!repeated && automationLaneRemoveBox(depth, laneTop, laneHeight).contains(position)) {
                        laneButtonPressed_ = true;
                        const auto target = lane.target;
                        view.root.removeAutomationLane(track, target, severalLanes);
                    } else if (!repeated && e.mods.isLeftButtonDown() && onResizeEdge(e.y - laneTop, laneHeight, false)) {
                        focusIfShowing(*this);
                        ordinaryLane_.emplace(track, lane.target);
                        initialHeight = laneHeight;
                        resizeLane_ = true;
                    } else if (!repeated) {
                        focusIfShowing(*this);
                        view.selectAutomationLane(track, lane.target);
                    }
                    return;
                }
                laneTop += laneHeight;
            }
            return;
        }
        if (!popup && !(anchored && split)) {
            // The fold switch and header controls operate without selecting the track.
            if (foldSwitch(depth, top).expanded(2.f).contains(e.position)) {
                foldPressed_ = true;
                view.toggleFold(track);
                return;
            }
            if (takeLaneToggleBox(*row.track, depth, top).contains(position)) {
                if (!repeated && e.mods.isLeftButtonDown()) {
                    laneButtonPressed_ = true;
                    view.toggleTakeLanes(track);
                }
                return;
            }
            if (automationLaneButtonBox(track, depth, top, true).contains(position)) {
                if (!repeated) {
                    laneButtonPressed_ = true;
                    if (severalLanes)
                        view.root.addAutomatedLanes(track, true);
                    else
                        view.root.addAutomationLane(track, view.root.automationTarget(track));
                }
                return;
            }
            if (automationLaneButtonBox(track, depth, top, false).contains(position)) {
                if (!repeated) {
                    laneButtonPressed_ = true;
                    view.root.toggleAutomationLanes(track);
                }
                return;
            }
            const bool midi = isMidiTrack(*row.track);
            const int below = takeSwitchRow(*row.track, depth);
            for (const bool device : {true, false})
                if (const auto box = automationChooserBox(depth, top + below, height - below, device, midi);
                    box.contains(position)) {
                    if (device || view.root.automationOverlayShown(track))
                        automationChooserMenu(track, device)
                            .showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this)
                                               .withTargetScreenArea(localAreaToGlobal(box)));
                    return;
                }
            if (midi)
                for (const bool record : {true, false})
                    if (quantizeBox(depth, top + below, height - below, record).contains(position)) {
                        quantizeMenu(track, record)
                            .showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
                        return;
                    }
        }
    }
    if (auto *t = view.geometry.trackAt(view.reader(), e.y)) {
        focusIfShowing(*this);
        if (!popup)
            view.clearLaneZoom();
        auto &sel = view.geometry.selection;
        if (popup && sel.clip == 0 && sel.pickedClips.empty() && sel.start == sel.end &&
            view.geometry.inSelection(view.reader(), t->id)) {
            view.contextMenu(e.getScreenPosition(), true);
            return;
        }
        // The split line resizes the row. The rest of the title moves it, except Main.
        const bool plain = !e.mods.isCommandDown() && !e.mods.isShiftDown() && !popup;
        // Ctrl/Cmd+click picks a track apart from the others, or lets it go again (Live: non-adjacent
        // tracks); Shift+click on another header reaches the selection across the tracks between.
        // A plain press on one of several selected tracks keeps them for a drag; released
        // without one, it selects that track alone.
        if (plain && !split && view.geometry.inSelection(view.reader(), t->id) &&
            view.geometry.selectedTracks(view.reader()).size() > 1)
            selectOnUp_ = t->id;
        else if (e.mods.isCommandDown() && sel.track != 0 && !popup) {
            if (sel.toTrack != 0) {
                auto range = view.geometry.selectedTracks(view.reader());
                sel.toTrack = 0;
                std::erase(range, sel.track);
                sel.picked = std::move(range);
            }
            auto &picked = sel.picked;
            if (t->id == sel.track) {
                if (!picked.empty()) {
                    sel.track = picked.front();
                    picked.erase(picked.begin());
                }
            } else if (const auto pickedAt = std::find(picked.begin(), picked.end(), t->id); pickedAt != picked.end()) {
                picked.erase(pickedAt);
            } else {
                picked.push_back(t->id);
            }
        } else if (e.mods.isShiftDown() && sel.track != 0 && !popup)
            sel.toTrack = t->id == sel.track ? 0 : t->id;
        else {
            sel.track = t->id;
            sel.toTrack = 0;
            sel.picked.clear();
        }
        // A title chooses tracks. The insert marker can stay at its previous position.
        sel.clearMaterial();
        if (split) {
            resizeId = t->id;
            resizeFromTop_ = anchored;
            snapshotResize();
        } else if (!popup && at < rows.size() && !rows[at].place.main) {
            moveId_ = t->id;
            movingReturn_ = rows[at].place.ret;
            // Held still at the lanes' edge, the drag repeats, so they keep scrolling.
            beginDragAutoRepeat(ArrangementView::kAutoRepeatMs);
        }
        initialHeight = view.geometry.heightFor(t->id);
        view.changed();
    }
    if (popup) {
        resizeId = moveId_ = 0;
        focusIfShowing(*this);
        view.contextMenu(e.getScreenPosition(), true);
    }
}
void TrackHeaderList::mouseMove(const juce::MouseEvent &e) {
    // The split line shows the resize cursor, as Live's.
    int top = 0;
    const auto rows = view.geometry.rows(view.reader());
    const auto at = view.geometry.rowAt(view.reader(), e.y, &top);
    const bool split = at < rows.size() && onResizeEdge(e.y - top, view.geometry.heightFor(rows[at].track->id),
                                                        rows[at].place.foot());
    bool laneSplit = false;
    if (at < rows.size()) {
        const auto track = rows[at].track->id;
        int laneTop = top + view.geometry.heightFor(track);
        if (e.y >= laneTop && view.root.automationLanesExpanded(track))
            for (const auto &lane : view.root.additionalAutomationLanes(track)) {
                const int height = view.laneHeight(track, lane.target, lane.height);
                if (e.y < laneTop + height) {
                    laneSplit = onResizeEdge(e.y - laneTop, height, false);
                    break;
                }
                laneTop += height;
            }
    }
    setMouseCursor(split || laneSplit ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
}
TrackHeaderList::Drop TrackHeaderList::returnDropAt(int y) const {
    const auto &reader = view.reader();
    const auto rows = view.geometry.rows(reader);
    const auto foot = view.geometry.footStart(rows);
    Drop drop;
    // Over the tracks, into a group (ADR-0247 d2): a group's row or a row it holds takes the return
    // to the end of that group's returns; a return in a group, before it in its upper half, after it
    // in its lower, among that group's returns.
    int rowTop = 0;
    if (const auto at = view.geometry.rowAt(reader, y, &rowTop); at < foot) {
        const auto row = rows[at];
        if (row.place.ret && row.place.parent != 0) {
            const int h = view.geometry.heightFor(row.track->id);
            const bool upper = (y - rowTop) * 2 < h;
            drop.to = {row.place.parent, row.track->id};
            if (!upper) {
                drop.to.before = 0;
                for (auto j = at + 1; j < foot && drop.to.before == 0; ++j)
                    if (rows[j].place.ret && rows[j].place.parent == row.place.parent)
                        drop.to.before = rows[j].track->id;
            }
            drop.y = upper ? rowTop : rowTop + view.geometry.rowHeight(*row.track);
            drop.depth = row.place.depth;
            return drop;
        }
        const auto group = row.place.group ? row.track->id : row.place.parent;
        if (group != 0) {
            const auto g = rows.find(group);
            drop.to = {group, 0};
            drop.y = view.geometry.rowTop(reader, group);
            drop.depth = g < rows.size() ? rows[g].place.depth : 0;
            drop.into = group;
            return drop;
        }
    }
    // The returns' rows, top to bottom, where the foot draws them.
    int top = view.geometry.footTop(reader);
    drop.y = top;
    bool first = true;
    for (auto i = foot; i < rows.size(); ++i) {
        const auto row = rows[i];
        const int h = view.geometry.heightFor(row.track->id);
        const int stackHeight = view.geometry.rowHeight(*row.track);
        if (!row.place.ret) {
            top += stackHeight;
            continue;
        }
        if (first && y < top) {
            drop.to = {0, row.track->id};
            return drop;
        }
        first = false;
        if (y < top + h / 2) {
            drop.to = {0, row.track->id};
            drop.y = top;
            return drop;
        }
        top += stackHeight;
        drop.to = {0, 0};
        drop.y = top;
        // The next return, if one follows, is the one it goes before.
        for (auto j = i + 1; j < rows.size(); ++j)
            if (rows[j].place.ret) {
                drop.to = {0, rows[j].track->id};
                break;
            }
        if (y < top)
            return drop;
    }
    return drop;
}
TrackHeaderList::Drop TrackHeaderList::dropAt(int y) const {
    const auto &reader = view.reader();
    const auto rows = view.geometry.rows(reader);
    const auto foot = view.geometry.footStart(rows);
    Drop drop;
    int top = 0;
    const auto at = view.geometry.rowAt(reader, y, &top);
    if (at >= foot) {
        // Below the tracks, or over the returns and Main: after the last track at the top.
        drop.y = -view.geometry.scrollY;
        for (std::size_t i = 0; i < foot; ++i)
            drop.y += view.geometry.rowHeight(*rows[i].track);
        if (foot < rows.size())
            drop.y = std::min(drop.y, view.geometry.footTop(reader) - 2);
        return drop;
    }
    const auto row = rows[at];
    const auto &place = row.place;
    const auto id = row.track->id;
    const int h = view.geometry.heightFor(id);
    const int stackBottom = top + view.geometry.rowHeight(*row.track);
    const int down = y - top;
    // What follows the row in what holds it, past everything it holds; 0 at the end.
    auto next = [&] {
        auto j = at + 1;
        while (j < foot && rows[j].place.depth > place.depth)
            ++j;
        return j < foot && rows[j].place.parent == place.parent ? rows[j].track->id : 0;
    };
    auto above = [&] {
        drop.to = {place.parent, id};
        drop.y = top;
        drop.depth = place.depth;
    };
    auto below = [&] {
        drop.to = {place.parent, next()};
        drop.y = stackBottom;
        drop.depth = place.depth;
    };
    if (!place.group) {
        // A track: above it in its upper half, below it in its lower.
        if (down * 2 < h)
            above();
        else
            below();
        return drop;
    }
    // A group: above it in its top quarter. Open and holding tracks, under it, at the top of what
    // it holds; folded or empty, into it (at the end of what it holds), or below it in its last
    // quarter.
    const bool open = view.root.state().foldedGroups.count(id) == 0;
    const bool holds = at + 1 < foot && rows[at + 1].place.parent == id;
    if (down * 4 < h)
        above();
    else if (open && holds) {
        drop.to = {id, rows[at + 1].track->id};
        drop.y = stackBottom;
        drop.depth = place.depth + 1;
    } else if (down * 4 < h * 3) {
        drop.to = {id, 0};
        drop.y = top;
        drop.depth = place.depth;
        drop.into = id;
    } else
        below();
    return drop;
}
void TrackHeaderList::mouseDoubleClick(const juce::MouseEvent &e) {
    // Live 12 manual, Live Concepts: "Double-clicking a track's title bar brings up the Device View".
    // The first click selected the track; a double-click on a group's fold switch only folds it twice.
    if (e.mods.isPopupMenu() || laneButtonPressed_ || view.geometry.takeLaneAt(view.reader(), e.y))
        return;
    int top = 0;
    const auto rows = view.geometry.rows(view.reader());
    const auto at = view.geometry.rowAt(view.reader(), e.y, &top);
    if (at >= rows.size() || foldSwitch(rows[at].place.depth, top).expanded(2.f).contains(e.position))
        return;
    const auto &row = rows[at];
    const auto track = row.track->id;
    const auto depth = row.place.depth;
    const int height = view.geometry.heightFor(track);
    const auto position = e.getPosition();
    if (e.y >= top + height || automationLaneButtonBox(track, depth, top, true).contains(position) ||
        automationLaneButtonBox(track, depth, top, false).contains(position))
        return;
    const bool midi = isMidiTrack(*row.track);
    const int below = takeSwitchRow(*row.track, depth);
    if (takeLaneToggleBox(*row.track, depth, top).contains(position))
        return;
    for (const bool device : {true, false})
        if (automationChooserBox(depth, top + below, height - below, device, midi).contains(position))
            return;
    view.root.showDeviceView();
}
void TrackHeaderList::mouseDrag(const juce::MouseEvent &e) {
    // A resize or a move starts only once the pointer has moved past the shared drag threshold.
    pressMoved_ = pressMoved_ || movedPastSlop(e);
    resizeDelta_ = e.getDistanceFromDragStartY();
    if (resizeLane_) {
        if (pressMoved_ && ordinaryLane_)
            view.root.resizeAutomationLane(ordinaryLane_->first, ordinaryLane_->second, initialHeight + resizeDelta_);
        else if (pressMoved_)
            view.dragZoomedLane(initialHeight + resizeDelta_);
    } else if (resizeId && pressMoved_) {
        initialHeight += view.dragTrackHeight(resizeId, initialHeight + (resizeFromTop_ ? -resizeDelta_ : resizeDelta_),
                                              e.mods.isAltDown());
    } else if (!resizeId && moveId_ != 0 && (moving_ || pressMoved_)) {
        // Live: "Tracks can be reordered by selecting and dragging them above or below other
        // tracks"; the line shows where they would land.
        moving_ = true;
        selectOnUp_ = 0;
        // At the lanes' top or foot they scroll, and the line follows; the returns stand still.
        if (!movingReturn_ && view.edgeScroll(0, e.y, false))
            view.frame(true);
        dropY_ = e.y;
        drop_ = movingReturn_ ? returnDropAt(e.y) : dropAt(e.y);
        repaint();
    }
}
void TrackHeaderList::cancelDrags() {
    const bool active = resizeId != 0 || resizeLane_ || moveId_ != 0 || moving_ ||
                        selectOnUp_ != 0 || foldPressed_ || laneButtonPressed_;
    resizeId = moveId_ = selectOnUp_ = 0;
    resizeDelta_ = 0;
    resizeFromTop_ = resizeLane_ = moving_ = movingReturn_ = pressMoved_ = false;
    foldPressed_ = laneButtonPressed_ = false;
    drop_ = {};
    dropY_ = 0;
    if (active)
        repaint();
}
void TrackHeaderList::mouseUp(const juce::MouseEvent &e) {
    if (std::exchange(foldPressed_, false))
        return;
    if ((resizeId || resizeLane_) && e.getDistanceFromDragStartY() != resizeDelta_ &&
        (e.mouseWasDraggedSinceMouseDown() || movedPastSlop(e)))
        mouseDrag(e);
    const auto dragged = moveId_;
    const bool keepPreview = moving_ && e.y == dropY_;
    const bool moved = moving_ || (dragged != 0 && movedPastSlop(e));
    resizeId = moveId_ = 0;
    resizeLane_ = false;
    resizeBefore_.reset();
    moving_ = false;
    if (const auto selected = std::exchange(selectOnUp_, 0); selected != 0 && !moved) {
        view.geometry.selection.track = selected;
        view.geometry.selection.toTrack = 0;
        view.geometry.selection.picked.clear();
    }
    view.changed();
    if (moved) {
        repaint();
        // SC-144. Dropping a title into a Browser folder saves the track at its original positions.
        auto &browser = view.root.browser;
        if (browser.saveLibraryItemAt(browser.getLocalPoint(this, e.getPosition()), dragged))
            return;
        view.root.moveTracks(dragged, keepPreview ? drop_.to : (movingReturn_ ? returnDropAt(e.y) : dropAt(e.y)).to);
    }
}
void TrackHeaderList::focusLost(FocusChangeType) {
    keyboardFocus_ = false;
    view.takeHeaderTarget.reset();
    repaint();
}
bool TrackHeaderList::keyPressed(const juce::KeyPress &key) {
    if (key == juce::KeyPress::escapeKey && (moveId_ != 0 || resizeId != 0 || resizeLane_)) {
        if ((resizeId != 0 || resizeLane_) && resizeBefore_) {
            auto &geo = view.geometry;
            geo.height = resizeBefore_->height;
            geo.heights = std::move(resizeBefore_->heights);
            geo.foldedTracks = std::move(resizeBefore_->foldedTracks);
            geo.zoomHeight = resizeBefore_->zoomHeight;
            geo.zoomedLaneExtra = resizeBefore_->zoomedLaneExtra;
            view.syncLaneZoom();
            view.changed();
        }
        resizeId = moveId_ = selectOnUp_ = 0;
        resizeLane_ = false;
        resizeBefore_.reset();
        moving_ = false;
        repaint();
        return true;
    }
    if (key == juce::KeyPress(juce::KeyPress::F10Key, juce::ModifierKeys::shiftModifier, 0))
        return view.selectionMenu(true);
    if (view.root.commands().manager.getKeyMappings()->findCommandForKeyPress(
            view.root.computerMidiShortcut(key)) == AppCommands::DeleteTrack)
        return view.root.keyPressed(key);
    const auto code = key.getKeyCode();
    const auto &selection = view.geometry.selection;
    // The track titles own Left/Right for folding. In the lanes the same keys edit time or clips. When the
    // keyboard brought the focus here (Esc), the keys fold whatever else stays selected.
    const bool nothingElse = !view.loopSelected && view.selectedLocator == 0 && view.selectedMeter < 0 &&
                             selection.clip == 0 && selection.pickedClips.empty() &&
                             selection.start == selection.end && !view.takeSelection;
    if ((code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) &&
        !key.getModifiers().isAnyModifierKeyDown() && renaming_ == 0 && selection.track != 0 &&
        (keyboardFocus_ || nothingElse)) {
        const bool fold = code == juce::KeyPress::leftKey;
        if (view.root.automationMode() && !view.geometry.foldedTracks.contains(selection.track) &&
            selection.picked.empty() && selection.toTrack == 0 && !view.root.additionalAutomationLanes(selection.track).empty() &&
            fold == view.root.automationLanesExpanded(selection.track)) {
            view.root.toggleAutomationLanes(selection.track);
            return true;
        }
        const auto &groups = view.root.state().foldedGroups;
        const auto &tracks = view.geometry.foldedTracks;
        const auto selected = view.geometry.selectedTracks(view.reader());
        for (const auto id : selected)
            if (view.geometry.shown(id) && (view.tree().isGroup(id) ? groups : tracks).contains(id) != fold)
                view.toggleFold(id);
        return true;
    }
    if ((code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) &&
        key.getModifiers().getRawFlags() == juce::ModifierKeys::commandModifier &&
        renaming_ == 0 && !view.loopSelected && view.selectedLocator == 0 && view.selectedMeter < 0 &&
        selection.clip == 0 && selection.pickedClips.empty() && selection.start == selection.end) {
        view.root.nudgeSelectedTracks(code == juce::KeyPress::downKey);
        return true;
    }
    return view.canvas.keyPressed(key);
}
bool TrackHeaderList::isInterestedInDragSource(const SourceDetails &details) {
    if (BrowserPanel::projectDrag(details.description))
        return true;
    return view.root.devices.isMovingDevice(details) || view.root.browser.acceptsDeviceDrop(details) ||
           !BrowserPanel::droppedFiles(details.description).isEmpty();
}
void TrackHeaderList::itemDragMove(const SourceDetails &details) {
    if (BrowserPanel::projectDrag(details.description))
        return;
    if (view.root.devices.isMovingDevice(details) || view.root.browser.acceptsDeviceDrop(details)) {
        view.canvas.previewDeviceDrop(details.localPosition.y, true);
        return;
    }
    fileDragMove(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
void TrackHeaderList::itemDragExit(const SourceDetails &) { view.canvas.clearDropPreview(); }
void TrackHeaderList::itemDropped(const SourceDetails &details) {
    view.canvas.clearDropPreview();
    if (view.root.browser.dropProject(details.description))
        return;
    if (view.root.devices.isMovingDevice(details)) {
        view.dropMovedDevice(details);
        return;
    }
    if (view.root.browser.acceptsDeviceDrop(details)) {
        if (const auto *target = view.geometry.trackAt(view.reader(), details.localPosition.y))
            view.root.browser.loadDroppedDevice(details, target->id);
        return;
    }
    filesDropped(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
bool TrackHeaderList::isInterestedInFileDrag(const juce::StringArray &files) {
    return isMediaFileDrag(files) || isLibraryClipDrag(files);
}
void TrackHeaderList::fileDragMove(const juce::StringArray &files, int, int y) {
    const auto midiFiles = static_cast<int>(std::count_if(files.begin(), files.end(), isMidiFileDrop));
    view.canvas.previewSampleDrop(y, view.geometry.selection.insert, files.size(), true, midiFiles);
}
void TrackHeaderList::fileDragExit(const juce::StringArray &) { view.canvas.clearDropPreview(); }
void TrackHeaderList::filesDropped(const juce::StringArray &files, int, int y) {
    view.canvas.clearDropPreview();
    if (const auto *target = view.geometry.trackAt(view.reader(), y)) {
        focusIfShowing(view.canvas); // as a drop on the lanes
        view.root.dropMediaPaths(files, target->id, view.geometry.selection.insert,
                                 juce::ModifierKeys::currentModifiers.isCommandDown(), false);
    }
}
void ArrangementCanvas::paint(juce::Graphics &g) {
    // Live's lanes: grey, every other group of bars a shade lighter, the selected
    // track's lanes lighter still, the bar grid, a dark rule between tracks.
    ++view.canvasPaints;
    const auto &geo = view.geometry;
    const auto rows = geo.rows(view.reader());
    const auto midiTakes = view.root.liveMidiTakes ? view.root.liveMidiTakes() : std::span<const LiveMidiTake>{};
    const auto foot = geo.footStart(rows);
    const int footY = foot < rows.size() ? geo.footTop(view.reader()) : getHeight();
    const auto paintBounds = g.getClipBounds();
    int y = -geo.scrollY;
    auto lanes = [&](int top, int height, bool selected) {
        paintLanes(g, geo, getWidth(), top, height, selected);
    };
    // One clip as the lanes draw it, on a track drawn in `trackColour`.
    auto drawClipOn = [&](const engine::TrackNode &track, juce::Colour trackColour, const engine::ClipNode &clip,
                          int clipY, int clipHeight, bool selectedRange, bool home = false) {
        const auto *c = &clip;
        // A clip being moved by its bar is drawn where it would land; `home`, where it is.
        const bool along = !home && moving_ != 0 && !geo.selection.pickedClips.empty() && geo.clipSelected(c->id);
        const auto contentPos = home ? c->posTicks : c->id == moving_ ? movingTo_
                                                                    : along ? c->posTicks + movingDelta() : c->posTicks;
        const auto length = c->id == resizing_ ? resizedLength() : c->lengthTicks;
        const auto pos = c->id == resizing_ && resizeEdge_ == ResizeEdge::Left
                             ? resizeStart_ + resizeFrom_ - length
                             : contentPos;
        const double x = geo.x(pos), end = geo.x(pos + length);
        if (end < 0 || x > getWidth())
            return;
        const float left = static_cast<float>(std::max(-1., x)),
                    right = static_cast<float>(std::min(end, static_cast<double>(getWidth() + 1)));
        const bool picked = geo.clipSelected(c->id);
        // A clip as Live 12 draws it (the director's reference pictures, 18 November): the whole
        // clip in its colour, solid, title strip and body alike, and what it holds drawn dark on
        // it. A deactivated clip or a clip on a deactivated track is grey. A clip selected as a
        // clip (its title clicked, or picked among several) is its colour a little brighter, title
        // strip and body alike, inside a thin bright outline (the director's answer of 3 December,
        // as the fades sheet draws selected clips).
        const auto ownColour = c->color ? look::paletteColour(*c->color) : trackColour;
        const bool muted = c->muted || track.muted;
        const auto baseColour = muted ? look::mutedClip : ownColour;
        const auto clipColour = picked ? baseColour.brighter(0.25f) : baseColour;
        g.setColour(clipColour);
        g.fillRect(left, static_cast<float>(clipY + 1), std::max(1.f, right - left), static_cast<float>(clipHeight - 4));
        g.fillRect(left, static_cast<float>(clipY + 1), std::max(1.f, right - left), static_cast<float>(kClipBarHeight));
        // A time selection over it is the background of the body inside the range, the title keeping
        // its clip colour: so a range of exactly the clip's length looks as it always did. Picking a
        // clip sets the range to the clip's own length (as Live's does); that range is the pick, not
        // a time selection, and Shift or a drag to make one lets the picked clips go.
        const bool timeSelected = selectedRange && geo.selection.start != geo.selection.end &&
                                  geo.selection.clip == 0 && geo.selection.pickedClips.empty();
        if (timeSelected) {
            const float s0 = std::max(left, static_cast<float>(geo.x(std::min(geo.selection.start, geo.selection.end))));
            const float s1 = std::min(right, static_cast<float>(geo.x(std::max(geo.selection.start, geo.selection.end))));
            if (s1 > s0) {
                g.setColour(look::selection);
                g.fillRect(s0, static_cast<float>(clipY + 1 + kClipBarHeight), s1 - s0,
                           static_cast<float>(std::max(0, clipHeight - 4 - kClipBarHeight)));
            }
        }
        const bool offline = view.root.clipMediaOffline(*c);
        const bool unavailable = offline ||
            (view.root.clipPlaybackUnavailable && view.root.clipPlaybackUnavailable(c->id));
        if (!offline)
            paintWaveform(g, *c, muted, contentPos, left, right, static_cast<float>(clipY + 1 + kClipBarHeight),
                          static_cast<float>(clipY + clipHeight - 3));
        if (!c->audio)
            paintNotes(g, *c, muted, contentPos, pos + length, left, right, static_cast<float>(clipY + 1 + kClipBarHeight),
                       static_cast<float>(clipY + clipHeight - 3));
        // Its name in its title strip, cut at the clip's end, as Live's (the manual's demo
        // arrangement).
        const bool problem = unavailable || hasPlaybackProblem(c->id);
        const bool curveShown = clipVolumeCurveVisible(c->id);
        const auto curveButton = c->audio ? clipVolumeCurveButtonBounds(left, right, static_cast<float>(clipY + 1), problem)
                                          : juce::Rectangle<float>{};
        float nameEnd = problem ? right - kPlaybackProblemMarkSize - 1.f : right;
        if (!curveButton.isEmpty()) {
            nameEnd = curveButton.getX();
            paintClipVolumeCurveButton(g, curveButton, curveShown, c->volumeCurve != nullptr);
        } else if (c->volumeCurve && nameEnd - left >= 5.f) {
            nameEnd -= 4.f;
            g.setColour(look::ink);
            g.fillEllipse(nameEnd, static_cast<float>(clipY + 4), 2.f, 2.f);
        }
        if (!c->name.empty() && nameEnd - left > 6.f) {
            g.setColour(look::ink);
            g.setFont(look::font(look::fontSmall));
            g.drawText(juce::String::fromUTF8(c->name.c_str()),
                       juce::Rectangle<float>(left + 3.f, static_cast<float>(clipY + 1), nameEnd - left - 5.f,
                                              static_cast<float>(kClipBarHeight)),
                       juce::Justification::centredLeft, false);
        }
        // Its edge, dark; a picked clip's is the outline, inside the clip so that clips side by side
        // keep theirs whichever is drawn first. Fades and their handles are drawn over it, as on the
        // sheet.
        g.setColour(picked ? look::textBright : clipColour.darker(0.5f));
        g.drawRect(left, static_cast<float>(clipY + 1), std::max(1.f, right - left),
                   static_cast<float>(clipHeight - 4), picked ? kPickedOutline : 1.f);
        if (problem) {
            const float markWidth = std::clamp(right - left - 2.f, 1.f, kPlaybackProblemMarkSize);
            const float markX = std::max(left, right - markWidth - 1.f);
            paintPlaybackProblemMark(g, {markX, static_cast<float>(clipY + 2), markWidth, kPlaybackProblemMarkSize});
        }
        if (c->audio && curveShown && !unavailable && (home || (c->id != moving_ && !along)) && c->id != resizing_) {
            paintClipVolumeCurve(g, *c, left, right, static_cast<float>(clipY + 1 + kClipBarHeight),
                                 static_cast<float>(clipY + clipHeight - 3));
            paintCurveShaping(g, *c, left, right, static_cast<float>(clipY + 1 + kClipBarHeight),
                              static_cast<float>(clipY + clipHeight - 3));
        }
        // Its fades, and their handles (manual 6.8), over the waveform and any selection tint;
        // not while it moves.
        if (c->audio && (home || (c->id != moving_ && !along)) && c->id != resizing_)
            paintFades(g, *c, static_cast<float>(x), static_cast<float>(end), static_cast<float>(clipY + 1 + kClipBarHeight),
                       static_cast<float>(clipY + clipHeight - 3));
        if (unavailable) {
            const auto banner = juce::Rectangle<float>(left + 1.f, static_cast<float>(clipY + 1 + kClipBarHeight),
                std::max(0.f, right - left - 2.f), static_cast<float>(std::min(13, std::max(0, clipHeight - kClipBarHeight - 4))));
            g.setColour(look::error);
            g.fillRect(banner);
            g.setColour(look::ink);
            g.setFont(look::font(look::fontSmall));
            g.drawText(offline ? "Sample Offline" : "Playback unavailable", banner.reduced(3.f, 0.f),
                       juce::Justification::centredLeft, true);
        }
    };
    // Under the last track, Live's drop area, down to the foot or the bottom.
    auto dropArea = [&](int top, int bottom) {
        if (top >= bottom)
            return;
        lanes(top, bottom - top, false);
        // Its words, faint as the Arrangement sheet draws them, only where the area holds them.
        const auto font = look::font(look::fontField);
        if (static_cast<float>(bottom - top) >= font.getHeight() + 6.f) {
            g.setColour(look::textFaint);
            g.setFont(font);
            g.drawText("Drop Files and Devices Here", 0, top, getWidth(), bottom - top, juce::Justification::centred);
        }
        // A clip dragged below the last track is drawn there itself, at a new track's height, as
        // Live draws it: where the track it makes will hold it.
        if (moving_ == 0 || !movingToNewTrack_)
            return;
        for (const auto source : rows) {
            if (source.track->id != movingSource_)
                continue;
            for (const auto &c : source.track->clips)
                if (c->id == moving_) {
                    juce::Graphics::ScopedSaveState keep(g);
                    g.reduceClipRegion(0, top, getWidth(), bottom - top);
                    drawClipOn(*source.track, view.colourFor(source.position), *c, top, geo.height, false);
                }
            break;
        }
    };
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto row = rows[i];
        // The returns and Main at the foot, over the tracks scrolled under it.
        if (i == foot) {
            dropArea(y, footY);
            y = footY;
            g.setColour(look::band);
            g.fillRect(0, y, getWidth(), getHeight() - y);
            g.setColour(look::separator);
            g.fillRect(0, y - 2, getWidth(), 2);
        }
        const auto *t = row.track;
        const int h = geo.heightFor(t->id);
        if (h == 0)
            continue; // left out by the project view, or folded away: no room
        const int visibleBottom = i < foot ? std::min(footY, paintBounds.getBottom()) : paintBounds.getBottom();
        const int stack = geo.stackHeightFor(t->id);
        const auto paintAdditional = [&] {
            int below = y + h;
            if (stack == h || below >= visibleBottom || y + stack <= paintBounds.getY())
                return;
            juce::Graphics::ScopedSaveState clip(g);
            g.reduceClipRegion(0, below, getWidth(), visibleBottom - below);
            for (const auto &lane : view.root.additionalAutomationLanes(t->id)) {
                const int laneHeight = view.laneHeight(t->id, lane.target, lane.height);
                lanes(below, laneHeight - 2, false);
                below += laneHeight;
                g.setColour(look::separator);
                g.fillRect(0, below - 2, getWidth(), 2);
            }
        };
        if (y >= visibleBottom || y + geo.rowHeight(*t) <= paintBounds.getY()) {
            y += geo.rowHeight(*t);
            continue;
        }
        // Every track the selection covers is lit, as Live lights a selection across tracks.
        const bool selected = geo.inSelection(view.reader(), t->id) && !hasAutomationSelection() && !view.takeSelection;
        lanes(y, h - 2, selected);
        g.setColour(look::separator);
        g.fillRect(0, y + h - 2, getWidth(), 2);
        if (selected && geo.selection.start != geo.selection.end) {
            const auto [x0, x1] = visibleTimeSpan(geo, std::min(geo.selection.start, geo.selection.end),
                                                  std::max(geo.selection.start, geo.selection.end), getWidth());
            g.setColour(look::selection.withAlpha(0.85f));
            g.fillRect(x0, static_cast<float>(y), x1 - x0, static_cast<float>(h - 2));
        }
        const auto colour = view.colourFor(row.position);
        if (row.place.group)
            paintGroupLane(g, i, y, h, colour);
        auto drawClip = [&](const engine::ClipNode &clip, int clipY, int clipHeight, bool selectedRange, bool home = false) {
            drawClipOn(*t, colour, clip, clipY, clipHeight, selectedRange, home);
        };
        // A clip dragged across tracks is drawn on the destination lane, using that track's
        // colour if the clip has no colour of its own.
        for (const auto &c : t->clips) {
            // A copy being dragged leaves its original drawn where it is.
            if (copying_ && moving_ != 0 &&
                (c->id == moving_ || (!geo.selection.pickedClips.empty() && geo.clipSelected(c->id))))
                drawClip(*c, y, h, selected, true);
            if (const auto to = movingTargetOf(c->id); to == 0 || to == t->id)
                drawClip(*c, y, h, selected);
        }
        if (moving_ != 0)
            for (const auto &other : view.reader().tracks())
                if (other->id != t->id)
                    for (const auto &c : other->clips)
                        if (movingTargetOf(c->id) == t->id)
                            drawClip(*c, y, h, selected);
        if (selected && rangeDrag_ && !rangeDrag_->cancelled) {
            const auto [start, end] = std::minmax(rangeDrag_->from.start, rangeDrag_->from.end);
            const auto length = end - start;
            if (const auto to = rangeDrag_->to; to != start && to <= std::numeric_limits<std::int64_t>::max() - length) {
                const auto [left, right] = visibleTimeSpan(geo, to, to + length, getWidth(), 2.);
                g.setColour(look::selection);
                g.drawRect(left, static_cast<float>(y + 1), right - left, static_cast<float>(h - 4), 1.f);
            }
        }
        // Draw the captured audio over the lane from its actual first sample. The preview can lag
        // the playhead while the writer drains, and the playhead can keep rolling after Record stops.
        if (const auto &live = view.liveTake();
            live && std::find(live->tracks.begin(), live->tracks.end(), t->id) != live->tracks.end()) {
            auto start = live->start;
            auto end = live->landing ? start : view.root.timelineTick();
            const auto *preview = live->preview.get();
            const auto *snapshot = view.reader().get();
            const auto *tempo = preview && preview->loop && preview->loop->tempo
                ? preview->loop->tempo.get() : snapshot ? snapshot->tempo.get() : nullptr;
            const bool havePreview = preview && tempo && preview->peaks.sampleRate > 0;
            const engine::AudioRecordingPreview::Track *mapping = nullptr;
            double startSeconds = 0., sourceStartFrame = 0., sourceEndFrame = 0.;
            if (havePreview) {
                const auto track = std::find_if(preview->tracks.begin(), preview->tracks.end(),
                    [&](const auto &item) { return item.trackId == t->id; });
                if (track != preview->tracks.end())
                    mapping = &*track;
                const auto offset = mapping ? mapping->placementOffsetSamples : std::nullopt;
                if (const auto &punch = preview->punchedPlacement; !preview->loop && punch) {
                    const auto frames = std::max(preview->peaks.frames, live->capturedFrames);
                    const auto range = punchedPreviewRange(*punch, frames, preview->peaks.sampleRate, *tempo, offset,
                                                             preview->songDelaySamples);
                    if (range) {
                        start = range->startTicks;
                        end = range->endTicks;
                        startSeconds = range->startSeconds;
                        sourceStartFrame = static_cast<double>(range->sourceStartFrame);
                        sourceEndFrame = static_cast<double>(std::min(preview->peaks.frames, range->sourceEndFrame));
                    } else {
                        end = start;
                    }
                } else {
                    const auto rate = static_cast<double>(preview->peaks.sampleRate);
                    const auto pass = preview->latestPass(live->capturedFrames, offset);
                    startSeconds = static_cast<double>(pass.startSample) / rate;
                    sourceStartFrame = static_cast<double>(pass.sourceStartFrame);
                    sourceEndFrame = static_cast<double>(std::min(preview->peaks.frames, pass.sourceStartFrame + pass.frames));
                    start = tempo->secondsToTicks(startSeconds);
                    end = tempo->secondsToTicks(startSeconds + static_cast<double>(pass.frames) / rate);
                }
                if (preview->loop && snapshot && snapshot->transport.loopEnabled)
                    end = std::min(end, snapshot->transport.loopEndTicks);
            } else if (snapshot) {
                const auto &transport = snapshot->transport;
                if (transport.punchIn)
                    start = std::max(start, transport.loopStartTicks);
                if (transport.punchOut && !transport.loopEnabled)
                    end = std::min(end, transport.loopEndTicks);
            }
            if (end > start) {
                const double x0 = geo.x(start), x1 = geo.x(end);
                if (x1 >= 0 && x0 <= getWidth()) {
                    const float left = static_cast<float>(std::max(-1., x0)),
                                right = static_cast<float>(std::min(x1, static_cast<double>(getWidth() + 1)));
                    const float top = static_cast<float>(y + 1), width = std::max(1.f, right - left);
                    g.setColour(look::record);
                    g.fillRect(left, top, width, static_cast<float>(h - 4));
                    g.setColour(look::record.darker(0.3f));
                    g.fillRect(left, top, width, static_cast<float>(kClipBarHeight));
                    if (mapping && !mapping->channels.empty()) {
                        g.setColour(look::ink.withAlpha(0.85f));
                        const int from = std::max(0, static_cast<int>(std::floor(left)));
                        const int to = std::min(getWidth(), static_cast<int>(std::ceil(right)));
                        paintPeakColumns(g, preview->peaks, from, to, top + kClipBarHeight,
                                         top + static_cast<float>(h - 4), preview->peaks.channels, mapping->channels,
                                         [&](int x) -> std::optional<double> {
                            const auto seconds = tempo->ticksToSeconds(geo.tick(x)) - startSeconds;
                            return sourceStartFrame + std::max(0., seconds * preview->peaks.sampleRate);
                        }, sourceEndFrame, view.waveformZoomScale());
                    }
                    if (right - left > 6.f) {
                        g.setColour(look::ink);
                        g.setFont(look::font(look::fontSmall));
                        g.drawText(juce::String::fromUTF8(displayName(t->name, row.number()).c_str()),
                                   juce::Rectangle<float>(left + 3.f, top, right - left - 5.f,
                                                          static_cast<float>(kClipBarHeight)),
                                   juce::Justification::centredLeft, false);
                    }
                    g.setColour(look::record.darker(0.5f));
                    g.drawRect(left, top, width, static_cast<float>(h - 4), 1.f);
                }
            }
        }
        const auto midiTake = std::find_if(midiTakes.begin(), midiTakes.end(),
                                          [t](const LiveMidiTake &take) { return take.track == t->id; });
        if (midiTake != midiTakes.end())
            paintLiveMidiTake(g, *midiTake, *t, row.number(), y, h);
        const auto paintTakes = [&] {
            int takeTop = y + stack;
            for (const auto &take : geo.takeLanes(*t)) {
                const int laneHeight = ArrangementGeometry::takeLaneHeight;
                if (takeTop < visibleBottom && takeTop + laneHeight > paintBounds.getY()) {
                    const bool audition = view.takeAuditioned(t->id, take.id);
                    const bool selectedTake = view.takeSelection && view.takeSelection->track == t->id &&
                                              view.takeSelection->lane == take.id;
                    lanes(takeTop, laneHeight - 2, audition || selectedTake);
                    for (const auto &clip : t->takeClips)
                        if (clip->laneId == take.id)
                            drawClip(*clip, takeTop, laneHeight, false);
                    if (selectedTake) {
                        const auto &range = *view.takeSelection;
                        const auto [left, right] = visibleTimeSpan(geo, std::min(range.start, range.end),
                                                                   std::max(range.start, range.end), getWidth(), 2.);
                        g.setColour(look::handleChosen.withAlpha(0.4f));
                        g.fillRect(left, static_cast<float>(takeTop + 1), std::max(1.f, right - left),
                                   static_cast<float>(laneHeight - 3));
                    }
                    g.setColour(look::separator);
                    g.fillRect(0, takeTop + laneHeight - 2, getWidth(), 2);
                }
                takeTop += laneHeight;
            }
            if (geo.hasTakeLaneFooter(*t)) {
                constexpr int height = ArrangementGeometry::takeLaneFooterHeight;
                g.setColour(look::panel);
                g.fillRect(0, takeTop, getWidth(), height);
            }
        };
        paintAdditional();
        paintTakes();
        y += geo.rowHeight(*t);
    }
    if (foot == rows.size())
        dropArea(y, getHeight());
    // The insert marker has a one-pixel stem and a flag at the top of its lane.
    if (geo.selection.start == geo.selection.end && geo.selection.marked && !hasAutomationSelection()) {
        int top = -geo.scrollY;
        for (const auto row : rows) {
            if (row.position == foot)
                top = footY;
            const auto id = row.track->id;
            if (id == geo.selection.track && geo.heightFor(id) > 0) {
                // A track scrolled under the foot shows its marker down to the foot's rule.
                const int bottom = row.position < foot && foot < rows.size()
                                       ? std::min(top + geo.heightFor(id), footY) - 2
                                       : top + geo.heightFor(id) - 2;
                if (bottom > top) {
                    const auto x = static_cast<int>(geo.drawableX(geo.selection.insert));
                    g.setColour(look::handleChosen);
                    g.fillRect(x, top, 1, bottom - top);
                    const auto flagTop = static_cast<float>(top);
                    constexpr float flagHalfWidth = 3.5f;
                    constexpr int flagHeight = 5;
                    const float centre = static_cast<float>(x) + .5f;
                    juce::Path flag;
                    flag.addTriangle(centre - flagHalfWidth, flagTop, centre + flagHalfWidth, flagTop,
                                     centre, flagTop + static_cast<float>(std::min(flagHeight, bottom - top)));
                    g.fillPath(flag);
                }
            }
            top += geo.rowHeight(*row.track);
        }
    }
    if (view.root.automationMode()) {
        paintAutomation(g);
        paintAutomationTransform(g);
        paintAutomationValueReadout(g);
    }
    paintFadeDragChooser(g);
    if (!dropPreview_.bounds.isEmpty()) {
        g.setColour(look::dropTarget);
        if (dropPreview_.device)
            g.drawRect(dropPreview_.bounds, 2);
        else
            g.fillRect(dropPreview_.bounds);
    }
    // The grid spacing sits inside the lower right of the lanes, above the time ruler.
    auto corner = getLocalBounds().reduced(2);
    const auto spacing = corner.removeFromBottom(14).removeFromRight(46);
    g.setColour(look::band);
    g.fillRect(spacing);
    g.setColour(look::textOnBand);
    g.setFont(look::font(look::fontBody));
    g.drawText(juce::String(geo.gridReadout()), spacing.reduced(2, 0),
               juce::Justification::centredRight);
}
std::vector<ArrangementCanvas::LaneBody> ArrangementCanvas::laneBodies() const {
    std::vector<LaneBody> out;
    if (!view.root.automationMode())
        return out;
    const auto &geo = view.geometry;
    const auto rows = geo.rows(view.reader());
    const auto foot = geo.footStart(rows);
    const int footY = geo.footTop(view.reader());
    int top = -geo.scrollY;
    for (const auto row : rows) {
        if (row.position == foot)
            top = footY;
        const auto id = row.track->id;
        const int h = geo.heightFor(id);
        const bool aboveFoot = row.position < foot && foot < rows.size();
        const auto addBody = [&](int start, int end, const AutomationTarget &target) {
            const int bottom = aboveFoot ? std::min(end, footY) : end;
            if (bottom > start + 4)
                out.push_back({row.track, static_cast<float>(start), static_cast<float>(bottom),
                               static_cast<float>(end), target});
        };
        if (h > 0 && !geo.foldedTracks.contains(id) && view.root.automationOverlayShown(id))
            addBody(top + 1 + kClipBarHeight, top + h - 3, view.root.automationTarget(id));
        if (geo.stackHeightFor(id) > h) {
            int below = top + h;
            for (const auto &lane : view.root.additionalAutomationLanes(id)) {
                const int laneHeight = view.laneHeight(id, lane.target, lane.height);
                addBody(below + 2, below + laneHeight - 3, lane.target);
                below += laneHeight;
            }
        }
        top += geo.rowHeight(*row.track);
    }
    return out;
}
std::vector<ArrangementCanvas::AutomationLaneKey> ArrangementCanvas::allAutomationLanes() const {
    std::vector<AutomationLaneKey> out;
    if (!view.root.automationMode())
        return out;
    const auto &geo = view.geometry;
    for (const auto row : geo.rows(view.reader())) {
        const auto id = row.track->id;
        const int h = geo.heightFor(id);
        if (h > 0 && !geo.foldedTracks.contains(id) && view.root.automationOverlayShown(id))
            out.emplace_back(id, view.root.automationTarget(id));
        if (geo.stackHeightFor(id) > h)
            for (const auto &lane : view.root.additionalAutomationLanes(id))
                out.emplace_back(id, lane.target);
    }
    return out;
}
namespace {
// A value's height in a lane body, and back: the range's top at the body's top.
float automationY(double value, const AutomationRange &r, float top, float bottom) {
    return bottom - static_cast<float>(automationLevel(r, value)) * (bottom - top);
}
double automationValue(float y, const AutomationRange &r, float top, float bottom) {
    const auto level = static_cast<double>((bottom - y) / std::max(1.f, bottom - top));
    return automationLevelValue(r, level);
}
double automationDragValue(const engine::AutomationLaneNode &lane, const AutomationTarget &target,
                           double original, double delta) {
    // A purely horizontal move retains the original dB value, including a quiet value below the drawn floor.
    if (delta == 0)
        return original;
    const auto range = automationRange(target);
    auto value = writtenAutomationValue(target, automationLevelValue(range, automationLevel(range, original) + delta));
    if (lane.minValue)
        value = std::max(value, *lane.minValue);
    if (lane.maxValue)
        value = std::min(value, *lane.maxValue);
    return value;
}
constexpr auto kAutomationHold = static_cast<std::uint8_t>(engine::CurveShape::Hold);
constexpr auto kAutomationLinear = static_cast<std::uint8_t>(engine::CurveShape::Linear);
constexpr float kAutomationCurveSampleSpacing = 4.f;
constexpr int kAutomationCurveSampleLimit = 512;

struct AutomationMark {
    juce::Point<float> at;
    std::int64_t time = 0;
    double value = 0.0;
    std::uint8_t curve = kAutomationLinear;
    float tension = 0.f;
    const engine::AutomationCurveSlice *slice = nullptr;
    std::uint64_t id = 0;
    bool selected = false;
    const engine::AutomationPointNode *sliceEnd = nullptr;
};

struct AutomationCurveProjection {
    const ArrangementGeometry &geometry;
    const AutomationRange &range;
    float top, bottom;
    double laneFloor; // the lane's, as the engine plays it (SPEC §6.3.3)

    AutomationMark mark(std::int64_t time, double value, std::uint8_t curve = kAutomationLinear,
                        float tension = 0.f, const engine::AutomationCurveSlice *slice = nullptr,
                        std::uint64_t id = 0, bool selected = false,
                        const engine::AutomationPointNode *sliceEnd = nullptr) const {
        return {{static_cast<float>(geometry.x(time)), automationY(value, range, top, bottom)},
                time, value, curve, tension, slice, id, selected, sliceEnd};
    }

    bool held(const AutomationMark &point) const { return range.stepped || point.curve == kAutomationHold; }

    void appendClippedSegment(juce::Path &line, bool &started, const AutomationMark &from, const AutomationMark &to,
                              float left, float right) const {
        const auto moveTo = [&](float x, float y) {
            if (!started) {
                line.startNewSubPath(x, y);
                started = true;
            } else {
                line.lineTo(x, y);
            }
        };
        const double lo = left, hi = right;
        const double fromX = geometry.x(from.time), toX = geometry.x(to.time);
        if (toX < lo || fromX > hi)
            return;
        if (toX <= fromX) {
            if (fromX >= lo && fromX <= hi) {
                const float x = static_cast<float>(fromX);
                moveTo(x, from.at.y);
                line.lineTo(x, to.at.y);
            }
            return;
        }
        const double clipFrom = std::max(fromX, lo), clipTo = std::min(toX, hi);
        if (held(from)) {
            moveTo(static_cast<float>(clipFrom), from.at.y);
            line.lineTo(static_cast<float>(clipTo), from.at.y);
            if (toX <= hi)
                line.lineTo(static_cast<float>(toX), to.at.y);
            return;
        }
        // Point edits retain the source domain when the two endpoints retain their values
        // and remain neighbors, even when their times change.
        const auto *slice = from.sliceEnd && (from.sliceEnd->id != to.id || from.sliceEnd->value != to.value)
                                ? nullptr : from.slice;
        // On a fader's lane a point at the foot starts the segment at the floor, as the engine plays it.
        const bool lifted = (from.value > laneFloor) != (to.value > laneFloor);
        const double low = std::min(from.value, to.value), high = std::max(from.value, to.value);
        const bool clamped = (lifted ? std::max(low, laneFloor) : low) < range.minimum || high > range.maximum;
        const bool straight = !slice && !clamped && (from.curve == kAutomationLinear || from.tension == 0.f);
        const auto yAt = [&](double x) {
            if (x <= fromX)
                return from.at.y;
            if (x >= toX)
                return to.at.y;
            const double phase = (x - fromX) / (toX - fromX);
            const auto value = automationSegmentValue(from.value, to.value, phase, from.curve,
                                                      from.tension, slice, laneFloor);
            return automationY(value, range, top, bottom);
        };
        moveTo(static_cast<float>(clipFrom), yAt(clipFrom));
        if (!straight && clipFrom < clipTo) {
            const int steps = static_cast<int>(std::clamp(
                std::ceil((clipTo - clipFrom) / static_cast<double>(kAutomationCurveSampleSpacing)), 1.0,
                static_cast<double>(kAutomationCurveSampleLimit)));
            for (int sample = 1; sample < steps; ++sample) {
                const double x = std::lerp(clipFrom, clipTo,
                                           static_cast<double>(sample) / static_cast<double>(steps));
                line.lineTo(static_cast<float>(x), yAt(x));
            }
        }
        line.lineTo(static_cast<float>(clipTo), yAt(clipTo));
    }

    juce::Path segmentPath(const AutomationMark &from, const AutomationMark &to, float left, float right) const {
        juce::Path line;
        bool started = false;
        appendClippedSegment(line, started, from, to, left, right);
        return line;
    }

    juce::Path path(std::span<const AutomationMark> points, float left, float right) const {
        juce::Path line;
        if (points.empty() || right < left)
            return line;
        const double lo = left, hi = right;
        bool started = false;
        const double firstX = geometry.x(points.front().time);
        if (firstX >= hi) {
            line.startNewSubPath(left, points.front().at.y);
            line.lineTo(right, points.front().at.y);
            return line;
        }
        if (firstX > lo) {
            line.startNewSubPath(left, points.front().at.y);
            line.lineTo(static_cast<float>(firstX), points.front().at.y);
            started = true;
        }
        for (std::size_t i = 1; i < points.size(); ++i)
            appendClippedSegment(line, started, points[i - 1], points[i], left, right);
        const double lastX = geometry.x(points.back().time);
        if (lastX < hi) {
            const float fromX = static_cast<float>(std::max(lo, lastX));
            if (!started)
                line.startNewSubPath(fromX, points.back().at.y);
            else
                line.lineTo(fromX, points.back().at.y);
            line.lineTo(right, points.back().at.y);
        }
        return line;
    }
};
// Live 12's envelope (manual 25.5.2's figures, measured at their 2x): a 2 px line, and each breakpoint a
// 6 px round dot, a ring in the line's colour round a 2 px grey centre. A chosen breakpoint is filled in
// the selection's blue, the one under the pointer in a lighter blue; ADI's keyboard focus fills it in
// the accent. Round joins, so a sharp corner is not a spike past its dot.
constexpr float kAutomationLineWidth = 2.f;
constexpr float kBreakpointDiameter = 6.f, kBreakpointCentre = 2.f;
enum class BreakpointLook { Plain, Hovered, Chosen, Focused };
juce::PathStrokeType automationLineStroke() {
    return {kAutomationLineWidth, juce::PathStrokeType::curved, juce::PathStrokeType::rounded};
}
void paintBreakpoint(juce::Graphics &g, juce::Point<float> at, BreakpointLook state,
                     juce::Colour envelopeColour = look::record) {
    const auto dot = juce::Rectangle<float>(kBreakpointDiameter, kBreakpointDiameter).withCentre(at);
    switch (state) {
    case BreakpointLook::Plain:
        g.setColour(envelopeColour);
        g.fillEllipse(dot);
        g.setColour(look::neutral);
        g.fillEllipse(juce::Rectangle<float>(kBreakpointCentre, kBreakpointCentre).withCentre(at));
        return;
    case BreakpointLook::Hovered:
        g.setColour(look::handleChosen.brighter(.4f));
        break;
    case BreakpointLook::Chosen:
        g.setColour(look::handleChosen);
        break;
    case BreakpointLook::Focused:
        g.setColour(look::accent);
        break;
    }
    g.fillEllipse(dot);
}
constexpr float kPointHit = 5.f;
constexpr float kAutomationDragSlop = 4.f;
constexpr float kAutomationNeighborSnap = 4.f;
constexpr float kCurveTensionDragPixels = 60.f;
constexpr float kAutomationCurveHitPixels = 5.f;
juce::String automationValueText(const AutomationTarget &target,double value, bool forEditing = false, bool dragging = false) {
    juce::String number;
    if (target.footIsSilence && (dragging ? value <= kAutomationSilenceDb : value == kAutomationSilenceDb))
        number = "-inf";
    else if(forEditing) {
        // Enter on the initial text must round-trip the stored breakpoint.
        const auto formatted = decimal::format(value);
        number = juce::String::fromUTF8(formatted.c_str());
    } else {
        const auto display = steppedAutomationValue(automationRange(target), value);
        number = dragging && target.unit == "dB" ? juce::String(display, 2)
            : juce::String(display, 6).trimCharactersAtEnd("0").trimCharactersAtEnd(".");
    }
    if(!target.unit.empty())number+=" "+juce::String::fromUTF8(target.unit.c_str());
    return number;
}
std::optional<double> parseAutomationValue(juce::String text,const AutomationTarget &target) {
    text=text.trim().replaceCharacter(0x2212,'-');
    const auto unit=juce::String::fromUTF8(target.unit.c_str());
    if(unit.isNotEmpty() && text.endsWithIgnoreCase(unit))
        text=text.dropLastCharacters(unit.length()).trimEnd();
    if(target.footIsSilence && text.equalsIgnoreCase("-inf"))return kAutomationSilenceDb;
    const auto bytes=text.toStdString();
    std::string_view input(bytes);
    if(!input.empty() && input.front()=='+')input.remove_prefix(1);
    return decimal::parseEntry(input);
}
} // namespace
std::optional<ArrangementCanvas::AutomationPick> ArrangementCanvas::automationPointAt(juce::Point<float> at) const {
    std::int64_t track = 0;
    ResizeEdge edge = ResizeEdge::None;
    if(barAt(juce::roundToInt(at.x),juce::roundToInt(at.y),track,edge))return std::nullopt;
    const auto current = view.root.current();
    if (!current)
        return std::nullopt;
    std::optional<AutomationPick> hit;
    float nearest = 2 * kPointHit + 1.f;
    for (const auto &body : laneBodies()) {
        if (at.y < body.top - kPointHit || at.y > body.bottom + kPointHit)
            continue;
        const auto range = automationRange(body.target);
        const auto env = envelopeOf(*current, body.target);
        if (env.data == nullptr)
            continue;
        for (const auto &p : env.data->points) {
            const float dx = std::abs(static_cast<float>(view.geometry.x(p.time)) - at.x);
            const float dy = std::abs(automationY(p.value, range, body.top, body.scaleBottom) - at.y);
            if (dx <= kPointHit && dy <= kPointHit && dx + dy < nearest) {
                nearest = dx + dy;
                hit = AutomationPick{body.track->id, p.id, body.target, env.lane->id, env.data->id};
            }
        }
    }
    return hit;
}
bool ArrangementCanvas::automationPickIsCurrent(const AutomationPick &pick) const {
    const auto current = view.root.current();
    if (!current || !view.root.automationTargetShown(pick.track, pick.target))
        return false;
    const auto envelope = envelopeOf(*current, pick.target);
    return envelope.lane && envelope.lane->id == pick.lane && envelope.data && envelope.data->id == pick.data &&
           std::any_of(envelope.data->points.begin(), envelope.data->points.end(),
                       [&](const auto &point) { return point.id == pick.point; });
}
void ArrangementCanvas::paintAutomationRulerTicks(juce::Graphics &g, int width, int height) const {
    const auto lane = automationEditingLane();
    const auto current = view.root.current();
    if (!lane || !current)
        return;
    const auto envelope = envelopeOf(*current, lane->second);
    if (!envelope.lane || !envelope.data)
        return;
    const auto &geo = view.geometry;
    const auto begin = geo.tick(0.), end = geo.tick(static_cast<double>(width));
    const auto &points = envelope.data->points;
    g.setColour(look::record);
    for (auto point = std::lower_bound(points.begin(), points.end(), begin,
                [](const auto &entry, auto at) { return entry.time < at; });
         point != points.end() && point->time <= end; ++point) {
        const auto x = juce::roundToInt(geo.drawableX(point->time));
        g.fillRect(x, height - 4, 1, 4);
    }
}

void ArrangementCanvas::pulseAutomationUndo(const engine::Snapshot &before) {
    restoredPoints_.clear();
    const auto current = view.root.current();
    if (!current)
        return;
    const auto arrangementData = [](const engine::AutomationLaneNode *lane) -> const engine::AutomationEnvelopeNode * {
        if (!lane)
            return nullptr;
        for (const auto &data : lane->envelopes)
            if (data && !data->clipId)
                return data.get();
        return nullptr;
    };
    const auto collect = [&](const engine::AutomationLaneNode *priorLane, const engine::AutomationLaneNode *afterLane) {
        const auto *afterData = arrangementData(afterLane);
        const auto *priorData = arrangementData(priorLane);
        if (!afterData || afterData == priorData)
            return;
        for (const auto &p : afterData->points) {
            if (priorData) {
                const auto &old = priorData->points;
                const auto range = std::ranges::equal_range(old, p.time, {}, &engine::AutomationPointNode::time);
                if (std::ranges::find(range, p) != range.end())
                    continue;
            }
            restoredPoints_.emplace(afterData->id, p.id);
        }
    };
    for (const auto &lane : current->automationLanes)
        if (lane)
            collect(before.findAutomationLane(lane->id), lane.get());
    collect(before.songTempo.get(), current->songTempo.get());
    if (restoredPoints_.empty())
        return;
    pulseUntil_ = juce::Time::getMillisecondCounterHiRes() + 360.;
    repaint();
}
void ArrangementCanvas::stepAutomationPulse() noexcept {
    if (restoredPoints_.empty())
        return;
    if (juce::Time::getMillisecondCounterHiRes() >= pulseUntil_)
        restoredPoints_.clear();
    repaint();
}
void ArrangementCanvas::paintAutomation(juce::Graphics &g) const {
    // Each track's Volume envelope across its lane: the line, and a round dot on each breakpoint; with no
    // breakpoint, the fader's level as a line. The dragged point where the mouse has it.
    const auto current = view.root.current();
    if (!current)
        return;
    const auto &geo = view.geometry;
    const auto &selection = geo.selection;
    const auto from = std::min(selection.start, selection.end), to = std::max(selection.start, selection.end);
    const auto *addDrag = automationAddDragIsCurrent() ? &*automationAddDrag_ : nullptr;
    const bool hasSpan = hasAutomationSelection();
    const auto editingLane = automationEditingLane();
    const auto *drag = automationDrag_ && !automationDrag_->cancelled &&
                       automationDrag_->generation == view.root.committedGeneration() ? &*automationDrag_ : nullptr;
    for (const auto &body : laneBodies()) {
        const auto &target = body.target;
        const bool active = editingLane && editingLane->first == body.track->id && editingLane->second == target;
        const auto range = automationRange(target);
        const auto env = envelopeOf(*current, target);
        // An overridden lane (moved by hand) is drawn dashed and grey until re-enabled, as Live draws it.
        const bool overridden = env.lane != nullptr && env.lane->overridden;
        const auto envelopeColour = overridden ? look::textDim : active ? look::record : look::automationInactive;
        const auto strokeEnvelope = [&](const juce::Path &path) {
            if (!overridden) {
                g.strokePath(path, automationLineStroke());
                return;
            }
            const float dash[] = {4.f, 3.f};
            juce::Path dashes;
            automationLineStroke().createDashedStroke(dashes, path, dash, 2);
            g.fillPath(dashes);
        };
        const AutomationCurveProjection projection{geo, range, body.top, body.scaleBottom,
            automationFloor(target)};
        const auto curvePreview = automationCurvePreview(body, env);
        const bool selectedLane = hasSpan && automationLaneSelected(body);
        const auto *keyboard = keyboardAutomationDraft_ &&
            keyboardAutomationDraft_->address.track == body.track->id &&
            keyboardAutomationDraft_->address.target == target &&
            keyboardAutomationDraft_->address.lane == (env.lane ? env.lane->id : 0) &&
            keyboardAutomationDraft_->address.data == (env.data ? env.data->id : 0) ? &*keyboardAutomationDraft_ : nullptr;
        const AutomationDragLane *dragLane = nullptr;
        if (drag && env.lane && env.data) {
            const auto captured = std::find_if(drag->lanes.begin(), drag->lanes.end(), [&](const auto &lane) {
                return lane.track == body.track->id && lane.lane == env.lane->id && lane.data == env.data->id;
            });
            if (captured != drag->lanes.end())
                dragLane = &*captured;
        }
        // Drawn inside the lane's visible strip only: a lane under the foot is not drawn over it.
        juce::Graphics::ScopedSaveState keep(g);
        g.reduceClipRegion(0, static_cast<int>(body.top) - 4, getWidth(), static_cast<int>(body.bottom - body.top) + 8);
        if (selectedLane) {
            if (from != to) {
                const auto [x0, x1] = visibleTimeSpan(geo, from, to, getWidth());
                g.setColour(look::automationTimeSelection);
                g.fillRect(x0, body.top, x1 - x0, body.bottom - body.top);
            } else if (geo.selection.marked) {
                g.setColour(look::handleChosen);
                g.drawVerticalLine(juce::roundToInt(geo.drawableX(geo.selection.insert)), body.top, body.bottom);
            }
        }
        // The guide belongs behind the curves so every lane keeps its
        // colour where it crosses the pointer's time.
        if (drag && draggingAutomationValue_) {
            const int guide = juce::roundToInt(geo.drawableX(drag->anchorTick + drag->timeDelta));
            g.setColour(juce::Colours::black);
            g.drawVerticalLine(guide, body.top, body.bottom);
        }
        std::vector<AutomationMark> points;
        if (env.data != nullptr)
            for (std::size_t index = 0; index < env.data->points.size(); ++index) {
                const auto &p = env.data->points[index];
                const bool dragged = pointDrag_ && pointDrag_->track == body.track->id &&
                                     pointDrag_->target == target && pointDrag_->point == p.id;
                if (dragLane && std::binary_search(dragLane->overwritten.begin(), dragLane->overwritten.end(), p.id))
                    continue;
                const bool moved = dragLane && !drag->spliceBounds &&
                    std::ranges::binary_search(dragLane->points, p.id, {}, &AutomationDragPoint::id);
                const auto time = moved ? p.time + drag->timeDelta : dragged ? pointTick_ : p.time;
                const auto value = moved ? automationDragValue(*env.lane, target, p.value, drag->valueDelta)
                                         : dragged ? pointValue_
                                         : keyboard && keyboard->address.point == p.id ? keyboard->value : p.value;
                const bool selected = selectedLane && p.time >= from && p.time < to;
                const bool shaped = curvePreview && curvePreview->point == p.id;
                const auto *sliceEnd = !shaped && value == p.value && p.curveSlice && index + 1 < env.data->points.size()
                                           ? &env.data->points[index + 1] : nullptr;
                points.push_back(projection.mark(time, value, shaped ? curvePreview->curve : p.curve,
                    shaped ? curvePreview->tension : p.tension, sliceEnd ? &*p.curveSlice : nullptr,
                    p.id, selected || moved, sliceEnd));
            }
        const bool adding = addDrag && !addDrag->segment && addDrag->track == body.track->id && addDrag->target == target;
        if (adding)
            points.push_back(projection.mark(addDrag->tick, addDrag->value, target.stepped ? kAutomationHold : kAutomationLinear,
                                             0.f, nullptr, 0, true));
        if (adding || (dragLane && drag->timeDelta != 0) ||
            (pointDrag_ && pointDrag_->track == body.track->id && pointDrag_->target == target))
            std::stable_sort(points.begin(), points.end(),
                             [](const auto &a, const auto &b) { return a.time < b.time; });
        const float right = static_cast<float>(getWidth());
        const auto paintStored = [&] {
            g.setColour(envelopeColour);
            if (points.empty()) {
                const float y = automationY(view.root.automationCurrent(target), range, body.top, body.scaleBottom);
                for (float x = 0; x < right; x += 5.f)
                    g.fillEllipse(x, y - 1.f, kAutomationLineWidth, kAutomationLineWidth);
                return;
            }
            strokeEnvelope(projection.path(points, 0, right));
            if (chosenSegment_ && active && env.lane && env.data &&
                chosenSegment_->left.lane == env.lane->id && chosenSegment_->left.data == env.data->id) {
                for (std::size_t i = 1; i < points.size(); ++i) {
                    if (points[i - 1].id == chosenSegment_->left.point && points[i].id == chosenSegment_->right.point) {
                        const auto segment = projection.segmentPath(points[i - 1], points[i], 0.f, right);
                        if (!segment.isEmpty()) {
                            g.setColour(look::handleChosen);
                            g.strokePath(segment, automationLineStroke());
                        }
                        break;
                    }
                }
            }
            for (const auto &p : points) {
                const auto matches = [&](const auto &pick) {
                    return pick && env.lane && env.data && pick->track == body.track->id && pick->target == target &&
                           pick->lane == env.lane->id && pick->data == env.data->id && pick->point == p.id;
                };
                if (env.data && restoredPoints_.contains({env.data->id, p.id})) {
                    const auto remaining = (pulseUntil_ - juce::Time::getMillisecondCounterHiRes()) / 360.;
                    const auto size = 12.f + 5.f * static_cast<float>(std::clamp(1. - remaining, 0., 1.));
                    g.setColour(look::accent);
                    g.drawEllipse(juce::Rectangle<float>(size, size).withCentre(p.at), 2.f);
                }
                const bool chosen = p.selected || matches(chosenPoint_);
                const bool focused = matches(keyboardAutomationFocus_);
                paintBreakpoint(g, p.at, chosen ? BreakpointLook::Chosen : focused ? BreakpointLook::Focused
                                         : matches(hoveredPoint_) ? BreakpointLook::Hovered : BreakpointLook::Plain, envelopeColour);
            }
        };
        const auto paintReplacement = [&](std::span<const AutomationMark> draft, float left, float rightEdge) {
            {
                juce::Graphics::ScopedSaveState outside(g);
                const auto x0 = static_cast<int>(std::clamp(std::floor(left), 0.f, right));
                const auto x1 = static_cast<int>(std::clamp(std::ceil(rightEdge), 0.f, right));
                g.excludeClipRegion({x0, 0, x1 - x0, getHeight()});
                paintStored();
            }
            // The draft is part of this lane's envelope: pale when the lane is not the one being edited.
            const float draftLeft = std::max(0.f, left);
            const float draftRight = std::min(right, std::max(rightEdge, left + 1.f));
            if (draftRight > draftLeft) {
                g.setColour(envelopeColour);
                strokeEnvelope(projection.path(draft, draftLeft, draftRight));
            }
        };
        if (dragLane && drag->spliceBounds && (drag->valueDelta != 0 || drag->timeDelta != 0)) {
            if (drag->timeDelta != 0 && env.data) {
                const auto [begin, end] = *drag->spliceBounds;
                const auto &stored = env.data->points;
                const auto floor = automationFloor(target);
                const auto first = std::lower_bound(stored.begin(), stored.end(), begin,
                                                    [](const auto &p, auto tick) { return p.time < tick; });
                const double beforeVal = first == stored.begin()
                    ? (stored.empty() ? view.root.automationCurrent(target) : stored.front().value)
                    : first != stored.end() && first->time == begin ? first->value
                    : envelopeValue(*env.data, begin, target.stepped, floor).value_or(stored.front().value);
                const auto atEnd = std::lower_bound(stored.begin(), stored.end(), end,
                                                    [](const auto &p, auto tick) { return p.time < tick; });
                const bool exactEnd = atEnd != stored.end() && atEnd->time == end;
                const double afterVal = exactEnd ? atEnd->value
                    : envelopeValue(*env.data, end, target.stepped, floor).value_or(beforeVal);
                std::erase_if(points, [&](const auto &p) { return p.time >= begin && p.time < end; });
                points.push_back(projection.mark(begin, beforeVal, kAutomationLinear));
                if (!exactEnd) {
                    const auto prevEnd = atEnd == stored.begin() ? stored.end() : std::prev(atEnd);
                    const auto endCurve = prevEnd != stored.end() ? prevEnd->curve : kAutomationLinear;
                    const auto endTension = prevEnd != stored.end() ? prevEnd->tension : 0.f;
                    points.push_back(projection.mark(end, afterVal, endCurve, endTension));
                }
                std::stable_sort(points.begin(), points.end(),
                                 [](const auto &a, const auto &b) { return a.time < b.time; });
            }
            std::vector<AutomationMark> draft;
            draft.reserve(dragLane->points.size());
            for (const auto &point : dragLane->points) {
                const auto value = automationDragValue(*env.lane, target, point.value, drag->valueDelta);
                draft.push_back(projection.mark(point.time + drag->timeDelta, value, point.curve, point.tension));
            }
            paintReplacement(draft, static_cast<float>(geo.x(drag->spliceBounds->first + drag->timeDelta)),
                             static_cast<float>(geo.x(drag->spliceBounds->second + drag->timeDelta)));
            continue;
        }
        const auto *stroke = automationStroke_ ? &*automationStroke_ : nullptr;
        if (!stroke || stroke->cancelled || stroke->track != body.track->id || stroke->target != target ||
            stroke->generation != view.root.committedGeneration() || !view.root.drawMode() || stroke->values.empty()) {
            paintStored();
            if (keyboard && !keyboard->address.point) {
                const juce::Point<float> at{static_cast<float>(geo.x(keyboard->tick)),
                    automationY(keyboard->value, range, body.top, body.scaleBottom)};
                paintBreakpoint(g, at, BreakpointLook::Chosen);
            }
            continue;
        }
        // The draft replaces just its time range in the lane until the stroke is committed.
        const auto left = static_cast<float>(geo.x(stroke->values.begin()->first));
        const auto end = static_cast<float>(geo.x(stroke->end));
        std::vector<AutomationMark> draft;
        draft.reserve(stroke->values.size());
        for (const auto &[tick, value] : stroke->values)
            draft.push_back(projection.mark(tick, value, stroke->target.stepped || stroke->held.contains(tick)
                                                             ? kAutomationHold : kAutomationLinear));
        paintReplacement(draft, left, end);
    }
}
bool ArrangementCanvas::beginAutomationStroke(const juce::MouseEvent &e) {
    const auto current = view.root.current();
    if (!current)
        return false;
    for (const auto &body : laneBodies()) {
        if (e.position.y < body.top || e.position.y > body.bottom)
            continue;
        // The second press of a double-click should not create a second edit.
        if (e.getNumberOfClicks() > 1)
            return true;
        auto target = body.target;
        if (!editableEnvelope(envelopeOf(*current, target))) {
            view.root.say("Draw Mode needs an envelope on the musical timeline.");
            return true;
        }
        auto &selection = view.geometry.selection;
        if (selection.track != body.track->id) {
            selection.track = body.track->id;
            selection.toTrack = 0;
            selection.picked.clear();
            selection.clip = 0;
            selection.pickedClips.clear();
            view.changed();
        }
        // Assigned, not emplace(): Clang 14 refuses a nested struct with default member initializers
        // there (CWG 1397), inside the class that declares it.
        automationStroke_ = AutomationStroke{};
        auto &stroke = *automationStroke_;
        stroke.track = body.track->id;
        stroke.generation = view.root.committedGeneration();
        stroke.target = std::move(target);
        stroke.top = body.top;
        stroke.bottom = body.scaleBottom;
        stroke.lastY = stroke.valueY = e.position.y;
        updateAutomationStroke(e);
        return true;
    }
    return false;
}
void ArrangementCanvas::updateAutomationStroke(const juce::MouseEvent &e) {
    auto &stroke = *automationStroke_;
    if (stroke.cancelled || stroke.generation != view.root.committedGeneration())
        return;
    const auto &geometry = view.geometry;
    const auto raw = geometry.tick(e.position.x);
    // SC-772: keep the shape of each written step when the grid key changes mid-stroke.
    const bool stepped = view.snaps(e.mods);
    const auto tick = stepped ? geometry.snap(raw, false) : raw;
    // Shift reduces the vertical travel without jumping when pressed or released.
    stroke.valueY = std::clamp(stroke.valueY + (e.position.y - stroke.lastY) * (e.mods.isShiftDown() ? 1.f / 25.f : 1.f),
                               stroke.top, stroke.bottom);
    stroke.lastY = e.position.y;
    last = e.position;
    const auto range = automationRange(stroke.target);
    const double value = automationValue(stroke.valueY, range, stroke.top, stroke.bottom);
    constexpr std::size_t kMaxStrokePoints = 16'384;
    const auto put = [&](std::int64_t at, double v) {
        stroke.values.insert_or_assign(at, v);
        if (stepped)
            stroke.held.insert(at);
        else
            stroke.held.erase(at);
        if (stroke.values.size() <= kMaxStrokePoints)
            return true;
        stroke.cancelled = true;
        view.root.say("Draw Mode stroke crossed too many grid cells.");
        return false;
    };
    if (stepped && !stroke.values.empty() && raw != stroke.lastTick) {
        const auto previousCell = geometry.snap(stroke.lastTick, false);
        const auto low = std::min(previousCell, tick), high = std::max(previousCell, tick);
        // Pointer events can skip cells in either direction. Fill the crossed cells from the
        // segment between the two events, as if each cell's leading edge had received an event.
        for (auto cell = geometry.nextGridLine(low, true); cell < high;) {
            const double t = static_cast<double>(cell - stroke.lastTick) / static_cast<double>(raw - stroke.lastTick);
            if (!put(cell, std::lerp(stroke.lastValue, value, t)))
                break;
            const auto next = geometry.nextGridLine(cell, true);
            if (next <= cell)
                break;
            cell = next;
        }
    }
    if (!stroke.cancelled && put(tick, value)) {
        stroke.lastTick = raw;
        stroke.lastValue = value;
        const auto lastTick = stroke.values.rbegin()->first;
        stroke.end = stroke.held.contains(lastTick) ? geometry.nextGridLine(lastTick, true) : lastTick + 1;
    }
    repaint();
}
std::optional<ArrangementCanvas::AutomationValueAddress> ArrangementCanvas::automationValueAt(
    juce::Point<float> at,bool snapToGrid,bool allowAdd) const {
    if(!view.root.automationMode())return std::nullopt;
    const auto current=view.root.current();
    if(!current)return std::nullopt;
    std::int64_t titleTrack = 0;
    ResizeEdge edge = ResizeEdge::None;
    if(barAt(juce::roundToInt(at.x),juce::roundToInt(at.y),titleTrack,edge))return std::nullopt;
    const auto hit=automationPointAt(at);
    if(!hit && !allowAdd)return std::nullopt;
    const auto bodies=laneBodies();
    const auto body=std::find_if(bodies.begin(),bodies.end(),[&](const auto &item) {
        return hit ? item.track->id == hit->track && item.target == hit->target
                   : at.y >= item.top && at.y <= item.bottom;
    });
    if(body==bodies.end())return std::nullopt;
    AutomationValueAddress result;
    result.track=body->track->id;
    result.target=body->target;
    const auto envelope=envelopeOf(*current,result.target);
    result.lane=envelope.lane?envelope.lane->id:0;
    result.data=envelope.data?envelope.data->id:0;
    result.anchor=at.roundToInt();
    if(hit) {
        if(!envelope.data)return std::nullopt;
        const auto point=std::find_if(envelope.data->points.begin(),envelope.data->points.end(),[&](const auto &item) {
            return item.id==hit->point;
        });
        if(point==envelope.data->points.end())return std::nullopt;
        result.point=point->id;result.tick=point->time;result.value=point->value;
    } else {
        if(!editableEnvelope(envelope))return std::nullopt;
        const auto raw=std::max<std::int64_t>(0,view.geometry.tick(at.x));
        result.tick=snapToGrid?view.geometry.snap(raw,false):raw;
        result.value=view.root.automationCurrent(result.target);
        if(envelope.data)result.value=envelopeValue(*envelope.data,result.tick,result.target.stepped, automationFloor(result.target)).value_or(result.value);
    }
    return result;
}

bool ArrangementCanvas::resolveAutomationValue(const AutomationValueAddress &address,const TrackEnvelope &envelope) const {
    if(!view.root.automationTargetShown(address.track,address.target) ||
       (envelope.lane?envelope.lane->id:0)!=address.lane ||
       (envelope.data?envelope.data->id:0)!=address.data)return false;
    if(!address.point)return editableEnvelope(envelope);
    return envelope.data && std::any_of(envelope.data->points.begin(),envelope.data->points.end(),[&](const auto &point) {
        return point.id==*address.point && point.time==address.tick && point.value==address.value;
    });
}

namespace {
constexpr std::pair<automation::Shape, const char *> kArrangementShapes[]{
    {automation::Shape::Sine, "Sine"}, {automation::Shape::Triangle, "Triangle"},
    {automation::Shape::Sawtooth, "Sawtooth"}, {automation::Shape::InverseSawtooth, "Inverse Sawtooth"},
    {automation::Shape::Square, "Square"},
    {automation::Shape::ExponentialRise, "Exponential Rise"}, {automation::Shape::ExponentialFall, "Exponential Fall"},
    {automation::Shape::LogarithmicRise, "Logarithmic Rise"}, {automation::Shape::LogarithmicFall, "Logarithmic Fall"},
    {automation::Shape::ADSR, "ADSR"},
};

bool discreteAutomationEnvelope(const AutomationTarget &target, const engine::AutomationLaneNode *lane) {
    return target.stepped || (lane && lane->valueDomain == "enum");
}
} // namespace

void ArrangementCanvas::automationContextMenu(const juce::MouseEvent &e) {
    const auto edit = automationValueAt(e.position, view.snaps(e.mods), true);
    const auto current = view.root.current();
    const auto envelope = edit && current ? envelopeOf(*current, edit->target) : TrackEnvelope{};
    const auto *lane = edit ? envelope.lane : view.automationLaneAt(e.y);
    const auto &geometry = view.geometry;
    const auto &selection = geometry.selection;
    auto [begin, end] = std::minmax(selection.start, selection.end);
    const auto at = geometry.tick(e.position.x);
    const bool useSelection = edit && hasAutomationSelection() && begin < end && begin <= at && at < end &&
        std::find(automationSelectionTargets_.begin(), automationSelectionTargets_.end(),
                  AutomationLaneKey{edit->track, edit->target}) != automationSelectionTargets_.end();
    std::int64_t rangeBegin = begin, rangeEnd = end;
    if (edit && !useSelection) {
        // For a point's menu, its tick is the local marker. Background
        // clicks already located the insert marker in the clicked lane.
        rangeBegin = edit->point ? edit->tick : selection.insert;
        if (rangeBegin < std::numeric_limits<std::int64_t>::max()) {
            const auto gridBegin = geometry.snap(rangeBegin, false);
            const auto cell = geometry.nextGridLine(gridBegin, true) - gridBegin;
            if (cell > 0 && cell <= std::numeric_limits<std::int64_t>::max() - rangeBegin)
                rangeEnd = rangeBegin + cell;
            else
                rangeEnd = rangeBegin;
        }
    }

    const bool simplifySelection = useSelection && automationSelectionTargets_.size() == 1 &&
                                   lane && envelope.data && envelope.data->points.size() >= 3 &&
        std::any_of(envelope.data->points.begin(), std::prev(envelope.data->points.end()),
                    [](const auto &point) { return point.curve != kAutomationHold; });
    const auto generation = view.root.committedGeneration();
    const juce::Component::SafePointer<ArrangementCanvas> safe(this);
    view.contextMenu(e.getScreenPosition(), false, lane,
                     [safe, edit, lane, rangeBegin, rangeEnd, generation, simplifySelection](juce::PopupMenu &menu) {
        if (safe == nullptr || !edit)
            return;
        menu.addSeparator();
        const auto name = juce::String::fromUTF8(edit->point ? "Edit Value\xE2\x80\xA6" : "Add Value\xE2\x80\xA6");
        menu.addItem(name, [safe, address = *edit] {
            if (safe != nullptr)
                safe->beginAutomationValueEdit(address);
        });
        if (rangeBegin < 0 || rangeEnd <= rangeBegin || (lane && lane->timeBase != 0))
            return;
        const bool discrete = discreteAutomationEnvelope(edit->target, lane);
        juce::PopupMenu shapes;
        for (const auto &[shape, label] : kArrangementShapes) {
            using Shape = automation::Shape;
            if (isSongTempo(edit->target) &&
                (shape == Shape::ExponentialRise || shape == Shape::ExponentialFall ||
                 shape == Shape::LogarithmicRise || shape == Shape::LogarithmicFall))
                continue;
            if (shape != automation::Shape::Square && discrete)
                continue;
            shapes.addItem(label, [safe, address = *edit, chosenShape = shape, rangeBegin, rangeEnd, generation] {
                if (safe != nullptr)
                    safe->insertAutomationShape(address, chosenShape, rangeBegin, rangeEnd, generation);
            });
        }
        menu.addSubMenu("Insert Shape", std::move(shapes));
        if (simplifySelection && !discrete)
            menu.addItem("Simplify Envelope", [safe, address = *edit, rangeBegin, rangeEnd, generation] {
                if (safe != nullptr)
                    safe->simplifyAutomationEnvelope(address, rangeBegin, rangeEnd, generation);
            });
    });
}

void ArrangementCanvas::insertAutomationShape(const AutomationValueAddress &address, automation::Shape shape,
                                              std::int64_t begin, std::int64_t end, std::uint64_t generation) {
    const auto current = view.root.current();
    if (!current || view.root.committedGeneration() != generation) {
        view.root.say("The envelope changed. Open Insert Shape again.");
        return;
    }
    const auto &target = address.target;
    const auto envelope = envelopeOf(*current, target);
    if (!resolveAutomationValue(address, envelope) || !editableEnvelope(envelope)) {
        view.root.say("That automation lane is no longer editable.");
        return;
    }
    if (shape != automation::Shape::Square &&
        discreteAutomationEnvelope(target, envelope.lane))
        return;

    const auto rate = view.root.editRate();
    const auto firstSample = automationSampleAtTick(begin, current->tempo.get(), rate);
    const auto lastSample = automationSampleAtTick(end, current->tempo.get(), rate);
    if (!std::isfinite(firstSample) || !std::isfinite(lastSample) || begin < 0 || end <= begin ||
        lastSample <= firstSample || lastSample > 0x1p50) {
        view.root.say("Select a time range that spans at least one audio sample.");
        return;
    }
    const auto low = envelope.lane && envelope.lane->minValue
        ? std::max(target.minimum, *envelope.lane->minValue) : target.minimum;
    const auto high = envelope.lane && envelope.lane->maxValue
        ? std::min(target.maximum, *envelope.lane->maxValue) : target.maximum;
    if (high < low) {
        view.root.say("The envelope has no values in the displayed range.");
        return;
    }

    const auto base = envelope.lane ? envelope.lane->defaultValue : view.root.automationCurrent(target);
    const auto valueAt = [&](std::int64_t tick) {
        return envelope.data ? envelopeValue(*envelope.data, tick, target.stepped, automationFloor(target)).value_or(base)
                             : base;
    };
    double before = valueAt(begin);
    if (envelope.data) {
        const auto &points = envelope.data->points;
        const auto first = std::lower_bound(points.begin(), points.end(), begin, [](const auto &point, auto tick) {
            return point.time < tick;
        });
        if (first != points.end() && first->time == begin)
            before = first->value; // the incoming value at a coincident boundary
    }
    const auto after = valueAt(end);
    using automation::Shape;
    const bool risingRamp = shape == Shape::ExponentialRise || shape == Shape::LogarithmicRise;
    const bool fallingRamp = shape == Shape::ExponentialFall || shape == Shape::LogarithmicFall;
    const bool ramp = risingRamp || fallingRamp;
    const bool adsr = shape == Shape::ADSR;
    automation::ShapeSpec spec;
    spec.shape = shape;
    spec.start = begin;
    spec.end = end;
    if (!adsr && !ramp) {
        spec.low = low;
        spec.high = high;
    }
    spec.stepsPerCycle = static_cast<std::uint32_t>(std::clamp<std::int64_t>(end - begin, 2, spec.stepsPerCycle));

    // A Volume or send lane draws and plays its values by height on the fader's scale (SC-513), so its
    // shape is generated as heights and each height turned back into dB: the lane draws the shape the
    // menu names. The ends of a shape keep their own values exactly.
    const auto range = automationRange(target);
    if (range.fader && !ramp && !adsr) {
        spec.low = 0;
        spec.high = 1;
    }
    // The foot is drawn and played at -70 dB, but a point the shape puts there is written as the fader's
    // bottom stop writes it: silence (SPEC §6.3.3), or the lane's own floor where it is stored above silence,
    // as a transform to the foot writes it. A low above the foot (a lane narrower than the fader) stays itself.
    const auto foot = range.fader && target.footIsSilence && low <= target.minimum
        ? std::max(kAutomationSilenceDb, envelope.lane && envelope.lane->minValue ? *envelope.lane->minValue
                                                                                   : kAutomationSilenceDb)
        : low;

    try {
        auto points = automation::generateShape(spec);
        if (ramp) {
            // Join the adjoining value at the end that the ramp eases towards or away from.
            points.front().value = risingRamp ? (after < low ? after : foot) : before;
            points.back().value = fallingRamp ? (before < low ? before : foot) : after;
        } else if (adsr) {
            // Scale the ADSR from the line between its adjoining values to the
            // top of the displayed range, using the generator's native phases.
            const auto beforeHeight = automationLevel(range, before), afterHeight = automationLevel(range, after);
            const auto highHeight = automationLevel(range, high);
            for (auto &point : points) {
                const auto fraction = static_cast<double>(point.time - begin) / static_cast<double>(end - begin);
                if (!range.fader)
                    point.value = std::lerp(std::lerp(before, after, fraction), high, point.value);
                else if (point.value >= 1)
                    point.value = high;
                else if (point.value <= 0 && fraction <= 0)
                    point.value = before;
                else if (point.value <= 0 && fraction >= 1)
                    point.value = after;
                else if (const auto height =
                             std::lerp(std::lerp(beforeHeight, afterHeight, fraction), highHeight, point.value);
                         height <= 0)
                    point.value = foot;
                else
                    point.value = automationLevelValue(range, height);
            }
        } else if (range.fader) {
            const auto lowHeight = automationLevel(range, low), highHeight = automationLevel(range, high);
            for (auto &point : points)
                point.value = point.value <= 0 ? foot
                    : point.value >= 1 ? high
                    : automationLevelValue(range, std::lerp(lowHeight, highHeight, point.value));
        }

        constexpr const char *label = "Insert Automation Shape";
        if (envelope.lane) {
            std::vector<automation::NativeSpliceKnot> knots;
            knots.reserve(points.size());
            for (const auto &point : points)
                knots.push_back({point, {}});
            if (view.root.replaceAutomationRange(envelope.lane->id, begin, end, knots, label))
                focusIfShowing(*this);
            return;
        }

        RowIds ids(view.root.editStore().db());
        const auto lane = automationLaneSpec(target, base, ids.next("automation_lanes"), true);
        auto knots = Payload::array();
        std::uint64_t pointId = 1;
        const auto add = [&](std::int64_t tick, double value, std::uint8_t curve, float tension) {
            knots.push_back({{"id", pointId++}, {"time", tick}, {"value", value},
                             {"curve", curve}, {"tension", tension}});
        };
        // Coincident knots preserve the control's original value on both sides.
        if (begin > 0)
            add(begin, lane.defaultValue, 0, 0.f);
        for (const auto &point : points)
            add(point.time, point.value, point.curve, point.tension);
        add(end, lane.defaultValue, 0, 0.f);
        auto create = automation::createLane(lane);
        auto write = automation::writePoints(ids.next("automation_data"), lane.id, nullptr, std::move(knots));
        create.label = write.label = label;
        if (view.root.submitEdits({std::move(create), std::move(write)}))
            focusIfShowing(*this);
    } catch (const std::exception &error) {
        view.root.say(error.what());
    }
}

void ArrangementCanvas::simplifyAutomationEnvelope(const AutomationValueAddress &address, std::int64_t begin,
                                                    std::int64_t end, std::uint64_t generation) {
    const auto current = view.root.current();
    if (!current || view.root.committedGeneration() != generation) {
        view.root.say("The envelope changed. Open Simplify Envelope again.");
        return;
    }
    const auto envelope = envelopeOf(*current, address.target);
    if (!envelope.lane || !envelope.data || !resolveAutomationValue(address, envelope) ||
        !editableEnvelope(envelope) || discreteAutomationEnvelope(address.target, envelope.lane))
        return;

    const auto tolerance = automation::kSimplifyRelativeTolerance * (address.target.maximum - address.target.minimum);
    if (view.root.simplifyAutomationRange(envelope.lane->id, begin, end, tolerance))
        focusIfShowing(*this);
}

void ArrangementCanvas::beginAutomationValueEdit(const AutomationValueAddress &address) {
    endAutomationValueEdit(false);
    const auto current=view.root.current();
    if(!current || current->findTrack(address.track)==nullptr ||
       !resolveAutomationValue(address,envelopeOf(*current,address.target))) {
        view.root.say("That automation point or lane changed. Select it again.");
        return;
    }
    clearAutomationValueReadout();
    automationValueAddress_=address;
    constexpr int width=116,height=24;
    const int left=std::clamp(address.anchor.x+8,0,std::max(0,getWidth()-width));
    const int top=std::clamp(address.anchor.y-12,0,std::max(0,getHeight()-height));
    automationValueEditor_.setBounds(left,top,width,height);
    automationValueEditor_.setText(automationValueText(address.target,address.value,true),false);
    automationValueEditor_.selectAll();
    automationValueEditor_.setVisible(true);
    focusIfShowing(automationValueEditor_);
}

void ArrangementCanvas::commitAutomationValue() {
    if(!automationValueAddress_)return;
    const auto address=*automationValueAddress_;
    const auto current=view.root.current();
    if(!current || current->findTrack(address.track)==nullptr) {
        endAutomationValueEdit();
        return;
    }
    const auto envelope=envelopeOf(*current,address.target);
    if(!resolveAutomationValue(address,envelope)) {
        view.root.say("That automation point or lane changed. Select it again.");
        endAutomationValueEdit();
        return;
    }
    const auto value=parseAutomationValue(automationValueEditor_.getText(),address.target);
    if(!value || !validExactAutomationValue(envelope,address.target,*value)) {
        view.root.say("Enter a value within the automation control's range.");
        return;
    }
    const auto &selection = view.geometry.selection;
    const auto [begin, end] = std::minmax(selection.start, selection.end);
    const bool selected = address.point && envelope.data && envelope.lane && hasAutomationSelection() &&
        begin <= address.tick && address.tick < end &&
        std::ranges::find(automationSelectionTargets_, AutomationLaneKey{address.track, address.target}) !=
            automationSelectionTargets_.end();
    bool done = false;
    if (selected) {
        const auto range = automationRange(address.target);
        const auto delta = steppedAutomationValue(range, *value) - address.value;
        std::vector<engine::AutomationPointNode> tempo;
        auto moved = Payload::array();
        for (auto point : envelope.data->points) {
            if (point.time < begin || point.time >= end)
                continue;
            const auto next = steppedAutomationValue(range, point.value + delta);
            if (!validExactAutomationValue(envelope, address.target, next)) {
                view.root.say("That change would move a selected breakpoint out of range.");
                return;
            }
            if (point.value == next)
                continue;
            if (isSongTempo(address.target)) {
                point.value = next;
                tempo.push_back(point);
            } else {
                moved.push_back({{"id", point.id}, {"time", point.time}, {"value", next}});
            }
        }
        if (!tempo.empty())
            done = view.root.editSongTempo(std::move(tempo), {}, "Edit Automation Point Value");
        else if (!moved.empty()) {
            auto request = automation::movePoints(address.data, address.lane, nullptr, std::move(moved));
            request.label = "Edit Automation Point Value";
            done = view.root.submitAutomationMove({std::move(request)}, std::array{envelope});
        } else
            done = true;
    } else {
        done = address.point
            ? view.root.moveAutomationPoint(address.track,address.target,*address.point,address.tick,*value,true)
            : view.root.addAutomationPoint(address.track,address.target,address.tick,*value,true);
    }
    if(!done)return;
    endAutomationValueEdit();
    showAutomationValue(address.target,*value,address.anchor.toFloat());
    view.changed();
}

void ArrangementCanvas::endAutomationValueEdit(bool refocus) {
    if(!automationValueAddress_)return;
    automationValueAddress_.reset();
    if (keyboardValueEditing_) {
        keyboardValueEditing_ = false;
        keyboardAutomationDraft_.reset();
        chosenPoint_.reset();
    }
    automationValueEditor_.setVisible(false);
    if(refocus)focusIfShowing(*this);
    repaint();
}

void ArrangementCanvas::resetAutomationValueInput() {
    chosenSegment_.reset();
    endAutomationValueEdit(false);
    keyboardAutomationLane_.reset();
    keyboardAutomationFocus_.reset();
    keyboardAutomationDraft_.reset();
    cancelAutomationAddDrag();
    clearAutomationValueReadout();
}

void ArrangementCanvas::showAutomationValue(const AutomationTarget &target, double value, juce::Point<float> at,
                                               bool dragging) {
    draggingAutomationValue_ = dragging;
    automationValueReadout_ = automationValueText(target, value, false, dragging);
    const auto font=look::font(look::fontBody,true);
    automationValueGlyphs_.clear();
    automationValueGlyphs_.addLineOfText(font,automationValueReadout_,0.f,0.f);
    const float width=juce::GlyphArrangement::getStringWidth(font,automationValueReadout_)+12.f;
    constexpr float height=20.f;
    const float x=std::clamp(at.x+9.f,0.f,std::max(0.f,static_cast<float>(getWidth())-width));
    const float y=std::clamp(at.y-height-4.f,0.f,std::max(0.f,static_cast<float>(getHeight())-height));
    automationValueReadoutBounds_={x,y,width,height};
    repaint();
}

void ArrangementCanvas::clearAutomationValueReadout() {
    if(automationValueReadout_.isEmpty())return;
    draggingAutomationValue_ = false;
    automationValueReadout_.clear();
    automationValueGlyphs_.clear();
    repaint();
}

void ArrangementCanvas::paintAutomationValueReadout(juce::Graphics &g) const {
    if(automationValueReadout_.isEmpty() || automationValueAddress_)return;
    if (draggingAutomationValue_) {
        g.setColour(look::ink.withAlpha(.35f));
        g.fillRect(automationValueReadoutBounds_.translated(2.f, 2.f));
        g.setColour(look::automationControlFill);
        g.fillRect(automationValueReadoutBounds_);
        g.setColour(look::ink);
        g.drawRect(automationValueReadoutBounds_, 1.f);
    } else {
        g.setColour(look::band);
        g.fillRoundedRectangle(automationValueReadoutBounds_, 3.f);
        g.setColour(look::rulerLabel);
    }
    automationValueGlyphs_.draw(g,juce::AffineTransform::translation(
        automationValueReadoutBounds_.getX()+6.f,automationValueReadoutBounds_.getY()+14.f));
}

bool ArrangementCanvas::hasAutomationSelection() const {
    const auto &selection=view.geometry.selection;
    // History restores time coordinates through the ordinary selection advisory.
    // A restored range on the same selected lanes keeps its envelope context.
    return view.root.automationMode() && automationSelection_ && !automationSelectionTargets_.empty() &&
           !view.loopSelected && view.selectedLocator == 0 && view.selectedMeter < 0 &&
           selection.track==automationSelection_->track && selection.toTrack==automationSelection_->toTrack &&
           selection.picked==automationSelection_->picked && selection.clip==0 && selection.pickedClips.empty() &&
           (selection.marked || selection.start!=selection.end);
}
void ArrangementCanvas::clearAutomationSelection(bool keepChosenPoint) {
    automationTransformHover_.reset();
    if (automationTransformDrag_)
        automationTransformDrag_->cancelled = true;
    automationSelection_.reset();
    automationSelectionAnchor_.reset();
    automationSelectionTargets_.clear();
    keyboardAutomationLane_.reset();
    keyboardAutomationFocus_.reset();
    keyboardAutomationDraft_.reset();
    if (!keepChosenPoint) {
        chosenPoint_.reset();
        chosenSegment_.reset();
        clearAutomationValueReadout();
    }
}
namespace {
constexpr float kAutomationTransformMinSize = 24.f;
constexpr float kAutomationTransformHandleSize = 7.f;
constexpr float kAutomationTransformHandleHit = 6.f;
constexpr float kAutomationTransformFineScale = .1f;
constexpr double kAutomationFineValueScale = 1. / 25.; // SC-551: Live's measured Shift drag

} // namespace

std::optional<ArrangementCanvas::AutomationTransformBounds> ArrangementCanvas::automationTransformBounds() const {
    if (!hasAutomationSelection() || view.root.drawMode() || automationSelectionTargets_.size() != 1)
        return std::nullopt;
    const auto &selection = view.geometry.selection;
    const auto [begin, end] = std::minmax(selection.start, selection.end);
    if (begin < 0 || begin == end || end > view.geometry.tick(std::numeric_limits<double>::max()))
        return std::nullopt;
    const auto &key = automationSelectionTargets_.front();
    const auto current = view.root.current();
    if (!current || !view.root.automationTargetShown(key.first, key.second))
        return std::nullopt;
    const auto envelope = envelopeOf(*current, key.second);
    if (!envelope.lane || !envelope.data || envelope.data->points.empty() || !editableEnvelope(envelope))
        return std::nullopt;
    for (const auto &body : laneBodies()) {
        if (body.track->id != key.first || body.target != key.second)
            continue;
        const AutomationTransformBounds bounds{{key.first, body.target}, envelope.lane->id, envelope.data->id, begin, end,
                                                body.top, body.scaleBottom, body.bottom};
        const auto box = automationTransformBox(bounds);
        if (box.getWidth() >= kAutomationTransformMinSize && box.getHeight() >= kAutomationTransformMinSize &&
            box.intersects(getLocalBounds().toFloat()))
            return bounds;
    }
    return std::nullopt;
}

juce::Rectangle<float> ArrangementCanvas::automationTransformBox(const AutomationTransformBounds &bounds) const {
    const auto &geo = view.geometry;
    const auto x = static_cast<float>(geo.x(bounds.begin));
    return {x, bounds.top, static_cast<float>(geo.x(bounds.end)) - x, bounds.bottom - bounds.top};
}

std::array<juce::Point<float>, 8> ArrangementCanvas::automationTransformHandles(
    const AutomationTransformBounds &bounds) const {
    const auto box = automationTransformBox(bounds);
    const auto centre = box.getCentre();
    return {box.getTopLeft(), {centre.x, box.getY()}, box.getTopRight(), {box.getRight(), centre.y},
            box.getBottomRight(), {centre.x, box.getBottom()}, box.getBottomLeft(), {box.getX(), centre.y}};
}

std::optional<ArrangementCanvas::AutomationTransformHandle> ArrangementCanvas::automationTransformHandleAt(
    const AutomationTransformBounds &bounds, juce::Point<float> position) const {
    if (position.y < bounds.top)
        return std::nullopt;
    const auto handles = automationTransformHandles(bounds);
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto handle = static_cast<AutomationTransformHandle>(i);
        if (bounds.target.second.stepped && handle != AutomationTransformHandle::Left &&
            handle != AutomationTransformHandle::Right)
            continue;
        const auto point = handles[i];
        if (point.y <= bounds.visibleBottom && position.y <= bounds.visibleBottom + kAutomationTransformHandleHit &&
            point.getDistanceFrom(position) <= kAutomationTransformHandleHit)
            return handle;
    }
    return std::nullopt;
}

bool ArrangementCanvas::beginAutomationTransform(const juce::MouseEvent &e) {
    if (e.mods.isPopupMenu())
        return false;
    const auto bounds = automationTransformBounds();
    const auto handle = bounds ? automationTransformHandleAt(*bounds, e.position) : std::nullopt;
    if (!handle)
        return false;
    if (e.getNumberOfClicks() == 1) {
        AutomationTransformDrag drag{*bounds, *handle, e.position, {}, bounds->begin, bounds->end};
        drag.generation = view.root.committedGeneration();
        automationTransformDrag_ = std::move(drag);
        view.followPaused = true;
        repaint();
    }
    return true;
}

void ArrangementCanvas::updateAutomationTransform(const juce::MouseEvent &e) {
    auto &drag = *automationTransformDrag_;
    if (drag.cancelled || drag.generation != view.root.committedGeneration())
        return;
    const auto motion = e.position - drag.lastPosition;
    drag.lastPosition = e.position;
    const auto handle = drag.handle;
    const bool horizontal = handle == AutomationTransformHandle::Left || handle == AutomationTransformHandle::Right;
    drag.distance += motion * (!horizontal && e.mods.isShiftDown() ? kAutomationTransformFineScale : 1.f);
    const bool mirrored = e.mods.isAltDown();
    const auto &source = drag.bounds;
    if (horizontal) {
        const auto &geo = view.geometry;
        const auto maxTick = geo.tick(std::numeric_limits<double>::max());
        const bool left = handle == AutomationTransformHandle::Left;
        const auto edge = left ? source.begin : source.end;
        const auto rawMotion = static_cast<double>(drag.distance.x) * textproj::kPPQ / geo.scale;
        const auto motionTicks = std::llround(std::clamp(rawMotion, -static_cast<double>(maxTick),
                                                        static_cast<double>(maxTick)));
        auto requested = std::clamp<std::int64_t>(edge + motionTicks, 0, maxTick);
        if (motionTicks != 0 && view.snaps(e.mods)) {
            const auto earlier = geo.snap(requested, false), later = geo.snap(requested, true);
            requested = requested - earlier <= later - requested ? earlier : later;
        }
        const auto half = (source.end - source.begin - 1) / 2;
        if (left) {
            const auto low = mirrored ? std::max(-source.begin, source.end - maxTick) : -source.begin;
            const auto high = mirrored ? half : source.end - source.begin - 1;
            const auto delta = std::clamp(requested - edge, low, high);
            drag.begin = source.begin + delta;
            drag.end = source.end - (mirrored ? delta : 0);
        } else {
            const auto low = mirrored ? -half : source.begin - source.end + 1;
            const auto high = mirrored ? std::min(source.begin, maxTick - source.end) : maxTick - source.end;
            const auto delta = std::clamp(requested - edge, low, high);
            drag.end = source.end + delta;
            drag.begin = source.begin - (mirrored ? delta : 0);
        }
    } else {
        const bool upper = handle == AutomationTransformHandle::Top || handle == AutomationTransformHandle::TopLeft ||
                           handle == AutomationTransformHandle::TopRight;
        const bool centre = handle == AutomationTransformHandle::Top || handle == AutomationTransformHandle::Bottom;
        const bool left = handle == AutomationTransformHandle::TopLeft || handle == AutomationTransformHandle::BottomLeft;
        const auto maximumInward = centre && mirrored ? .5 : 1.;
        const auto raw = -static_cast<double>(drag.distance.y) / (source.bottom - source.top);
        const auto delta = upper ? std::clamp(raw, -maximumInward, 1.0) : std::clamp(raw, -1.0, maximumInward);
        const std::size_t chosenEdge = upper ? 1u : 0u, oppositeEdge = 1u - chosenEdge;
        drag.values = {0.0, 1.0, 0.0, 1.0};
        if (centre || left)
            drag.values[chosenEdge] += delta;
        if (centre || !left)
            drag.values[chosenEdge + 2] += delta;
        if (mirrored) {
            if (centre || !left)
                drag.values[oppositeEdge] -= delta;
            if (centre || left)
                drag.values[oppositeEdge + 2] -= delta;
        }
    }
    repaint();
}

void ArrangementCanvas::finishAutomationTransform(const juce::MouseEvent &e) {
    const bool moved = pressMoved(e);
    if (moved)
        updateAutomationTransform(e);
    auto drag = std::move(*automationTransformDrag_);
    automationTransformDrag_.reset();
    repaint();
    const auto bounds = automationTransformBounds();
    if (!bounds || drag.cancelled || !moved ||
        drag.generation != view.root.committedGeneration() || drag.bounds.target != bounds->target ||
        drag.bounds.laneId != bounds->laneId || drag.bounds.dataId != bounds->dataId ||
        drag.bounds.begin != bounds->begin || drag.bounds.end != bounds->end)
        return;

    // SC-552: Shift on a side handle pushes the automation after the selection instead of cutting it, as Live.
    const bool pushLater = e.mods.isShiftDown() && (drag.handle == AutomationTransformHandle::Left ||
                                                    drag.handle == AutomationTransformHandle::Right);
    edit::AutomationTransform transform{bounds->begin, bounds->end, drag.begin, drag.end, std::nullopt, pushLater};
    if (drag.values != std::array<double, 4>{0.0, 1.0, 0.0, 1.0}) {
        const auto range = automationRange(bounds->target.second);
        // The handles move by the lane's own height; a fader's lane is drawn on the fader's scale (SC-513),
        // so its edges go to the edit as heights on that scale.
        const auto value = [&](double fraction) {
            return range.fader ? fraction : std::lerp(range.minimum, range.maximum, fraction);
        };
        transform.values = edit::AutomationValueTransform{range.minimum, range.maximum,
            value(drag.values[0]), value(drag.values[1]), value(drag.values[2]), value(drag.values[3]), range.fader};
    } else if (drag.begin == bounds->begin && drag.end == bounds->end) {
        return;
    }
    const auto label = drag.handle == AutomationTransformHandle::Left || drag.handle == AutomationTransformHandle::Right ||
        drag.handle == AutomationTransformHandle::Top || drag.handle == AutomationTransformHandle::Bottom
        ? "Stretch Automation" : "Skew Automation";
    if (view.root.transformAutomationRange(bounds->laneId, transform, label))
        selectAutomationSpan(drag.begin, drag.end);
}

void ArrangementCanvas::paintAutomationTransform(juce::Graphics &g) const {
    if (!automationTransformDrag_ && !automationTransformHover_)
        return;
    const auto bounds = automationTransformBounds();
    if (!bounds)
        return;
    g.setColour(look::handleChosen);
    // A resting handle is a light square, the one under the mouse takes the chosen-handle fill, and the
    // dragged one is dark.
    const auto paintHandle = [&](juce::Point<float> at, bool pressed, bool underMouse) {
        const auto marker = juce::Rectangle<float>(kAutomationTransformHandleSize, kAutomationTransformHandleSize)
                                .withCentre(at);
        g.setColour(pressed ? look::ink : underMouse ? look::handleChosen : look::automationControlFill);
        g.fillRect(marker);
        g.setColour(look::ink);
        g.drawRect(marker, 1.f);
    };
    if (automationTransformDrag_) {
        const auto &drag = *automationTransformDrag_;
        if (drag.cancelled || drag.generation != view.root.committedGeneration() ||
            drag.bounds.target != bounds->target || drag.bounds.laneId != bounds->laneId ||
            drag.bounds.dataId != bounds->dataId)
            return;
        const auto &geo = view.geometry;
        const float x0 = static_cast<float>(geo.x(drag.begin)), x1 = static_cast<float>(geo.x(drag.end));
        const auto y = [&](std::size_t edge) {
            return bounds->bottom - static_cast<float>(drag.values[edge]) * (bounds->bottom - bounds->top);
        };
        juce::Path outline;
        outline.startNewSubPath(x0, y(1));
        outline.lineTo(x1, y(3));
        outline.lineTo(x1, y(2));
        outline.lineTo(x0, y(0));
        outline.closeSubPath();
        g.strokePath(outline, juce::PathStrokeType(1.f));
        const auto midpoint = [](float a, float b) { return std::midpoint(a, b); };
        const std::array<juce::Point<float>, 8> handles{{
            {x0, y(1)}, {midpoint(x0, x1), midpoint(y(1), y(3))}, {x1, y(3)}, {x1, midpoint(y(2), y(3))},
            {x1, y(2)}, {midpoint(x0, x1), midpoint(y(0), y(2))}, {x0, y(0)}, {x0, midpoint(y(0), y(1))},
        }};
        const auto active = static_cast<std::size_t>(drag.handle);
        if (active % 2 == 0 && (drag.values[0] != drag.values[2] || drag.values[1] != drag.values[3])) {
            g.setColour(look::ink);
            g.drawLine({handles[active], handles[(active + 4) % handles.size()]}, 1.f);
        }
        paintHandle(handles[active], true, false);
        return;
    }
    const auto box = automationTransformBox(*bounds);
    if (!box.expanded(kAutomationTransformHandleHit).contains(*automationTransformHover_) ||
        automationTransformHover_->y > bounds->visibleBottom + kAutomationTransformHandleHit)
        return;
    juce::Graphics::ScopedSaveState keep(g);
    g.reduceClipRegion(0, 0, getWidth(), juce::roundToInt(bounds->visibleBottom + kAutomationTransformHandleSize));
    g.drawRect(box, 1.f);
    const auto handles = automationTransformHandles(*bounds);
    const auto hovered = automationTransformHandleAt(*bounds, *automationTransformHover_);
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto handle = static_cast<AutomationTransformHandle>(i);
        if (bounds->target.second.stepped && handle != AutomationTransformHandle::Left &&
            handle != AutomationTransformHandle::Right)
            continue;
        if (handles[i].y > bounds->visibleBottom)
            continue;
        paintHandle(handles[i], false, hovered == handle);
    }
}

bool ArrangementCanvas::automationLaneSelected(const LaneBody &body) const {
    return std::any_of(automationSelectionTargets_.begin(), automationSelectionTargets_.end(), [&](const auto &lane) {
        return lane.first == body.track->id && lane.second == body.target;
    });
}
void ArrangementCanvas::rememberAutomationSelection(const AutomationLaneKey &destination, bool restart) {
    const auto lanes = allAutomationLanes();
    const auto to = std::find(lanes.begin(), lanes.end(), destination);
    if (to == lanes.end())
        return;
    if (restart)
        automationSelectionAnchor_ = destination;
    if (!automationSelectionAnchor_)
        return;
    const auto from = std::find(lanes.begin(), lanes.end(), *automationSelectionAnchor_);
    if (from == lanes.end())
        return;
    const auto anchorIndex = static_cast<std::size_t>(from - lanes.begin());
    const auto destinationIndex = static_cast<std::size_t>(to - lanes.begin());
    automationSelectionTargets_.clear();
    for (std::size_t i = std::min(anchorIndex, destinationIndex); i <= std::max(anchorIndex, destinationIndex); ++i)
        automationSelectionTargets_.push_back(lanes[i]);
    automationSelection_ = view.geometry.selection;
}
bool ArrangementCanvas::automationSelectionDown(const juce::MouseEvent &e) {
    if (!view.root.automationMode())
        return false;
    const auto bodies = laneBodies();
    const auto body = std::find_if(bodies.begin(), bodies.end(),
                                   [&](const auto &lane) { return e.position.y >= lane.top && e.position.y <= lane.bottom; });
    if (body == bodies.end())
        return false;

    auto &sel = view.geometry.selection;
    const auto track = body->track->id;
    const auto raw = std::max<std::int64_t>(0, view.geometry.tick(e.x));
    const bool snap = view.snaps(e.mods);
    const bool extending = hasAutomationSelection() && e.mods.isShiftDown() && !e.mods.isPopupMenu();
    if (e.mods.isPopupMenu() && hasAutomationSelection() && raw >= std::min(sel.start, sel.end) &&
        raw < std::max(sel.start, sel.end) &&
        automationLaneSelected(*body)) {
        automationContextMenu(e);
        return true;
    }
    if (extending) {
        if (sel.start == sel.end)
            sel.start = sel.insert;
        sel.end = snap ? view.geometry.snap(raw, raw >= sel.start) : raw;
        sel.toTrack = track == sel.track ? 0 : track;
    } else {
        const auto tick = snap ? view.geometry.snap(raw, false) : raw;
        sel = {};
        sel.track = track;
        sel.insert = sel.start = sel.end = tick;
        sel.marked = true;
    }
    rememberAutomationSelection({body->track->id, body->target}, !extending);
    if (!extending && !e.mods.isPopupMenu()) {
        if (body->top >= static_cast<float>(view.geometry.rowTop(view.reader(), track) + view.geometry.heightFor(track)))
            view.selectAutomationLane(track, body->target);
        else
            view.clearLaneZoom(); // the envelope over the track's clips: the track is chosen
    }
    if (!extending && !e.mods.isPopupMenu())
        view.locate();
    view.changed();
    if (e.mods.isPopupMenu())
        automationContextMenu(e);
    else
        beginDragAutoRepeat(ArrangementView::kAutoRepeatMs);
    return true;
}
std::optional<AutomationTarget> ArrangementCanvas::automationCommandTarget() const {
    if (!view.root.automationMode())
        return std::nullopt;
    if (chosenPoint_ && hasKeyboardFocus(true) && automationPickIsCurrent(*chosenPoint_))
        return chosenPoint_->target;
    if (hasAutomationSelection()) {
        if (automationSelectionTargets_.size() == 1) {
            const auto &[track, target] = automationSelectionTargets_.front();
            if (view.root.automationTargetShown(track, target))
                return target;
        }
        return std::nullopt;
    }
    const auto track = view.geometry.selection.track;
    if (view.geometry.shown(track) && !view.geometry.foldedTracks.contains(track) &&
        view.root.automationOverlayShown(track))
        return view.root.automationTarget(track);
    return std::nullopt;
}
std::optional<std::vector<automation::LaneSpec>> ArrangementCanvas::automationRangeLanes() const {
    const auto current = view.root.current();
    if (!current || !hasAutomationSelection())
        return std::nullopt;
    std::vector<automation::LaneSpec> lanes;
    for (const auto &[track, target] : automationSelectionTargets_) {
        if (current->findTrack(track) == nullptr || !view.geometry.shown(track) ||
            !view.root.automationTargetShown(track,target))
            return std::nullopt;
        const auto envelope = envelopeOf(*current, target);
        automation::LaneSpec spec;
        spec.id = envelope.lane ? envelope.lane->id : 0;
        spec.ownerKind = target.ownerKind;
        spec.ownerId = target.ownerId;
        spec.paramRef = target.paramRef;
        spec.paramName = target.paramName;
        spec.timeBase = envelope.lane ? envelope.lane->timeBase : 0;
        spec.valueDomain = target.valueDomain;
        spec.unit = target.unit;
        spec.defaultValue = writtenAutomationValue(target, view.root.automationCurrent(target));
        spec.minValue = target.footIsSilence ? kAutomationSilenceDb : target.minimum;
        spec.maxValue = target.maximum;
        lanes.push_back(std::move(spec));
    }
    return lanes;
}
void ArrangementCanvas::selectAutomationSpan(std::int64_t begin, std::int64_t end) {
    if (begin != end || !keyboardAutomationDraft_ || keyboardAutomationDraft_->address.point) {
        chosenPoint_.reset();
        chosenSegment_.reset();
        keyboardAutomationDraft_.reset();
        clearAutomationValueReadout();
    }
    auto &sel = view.geometry.selection;
    sel.insert = sel.start = begin;
    sel.end = end;
    sel.marked = true;
    automationSelection_ = sel;
    view.changed();
}
bool ArrangementCanvas::beginSingleAutomationDrag(const AutomationPick &pick, const juce::MouseEvent &e) {
    if (!automationPickIsCurrent(pick))
        return false;
    const auto current = view.root.current();
    const auto envelope = envelopeOf(*current, pick.target);
    if (!editableEnvelope(envelope))
        return false;
    const auto &points = envelope.data->points;
    const auto point = std::find_if(points.begin(), points.end(), [&](const auto &entry) {
        return entry.id == pick.point && entry.time == pointTick_ && entry.value == pointValue_;
    });
    const auto bodies = laneBodies();
    const auto body = std::find_if(bodies.begin(), bodies.end(), [&](const auto &candidate) {
        return candidate.track->id == pick.track && candidate.target == pick.target;
    });
    if (point == points.end() || body == bodies.end())
        return false;

    AutomationDrag drag;
    drag.origin = drag.lastPointer = e.mouseDownPosition;
    drag.anchorTick = point->time;
    drag.anchorData = pick.data;
    drag.height = std::max(1.f, body->scaleBottom - body->top);
    drag.generation = view.root.committedGeneration();
    drag.lanes.push_back({pick.track, pick.lane, pick.data, pick.target,
        {{point->id, point->time, point->value, point->curve, point->tension}}, {point->time}, {}});
    automationDrag_ = std::move(drag);
    return true;
}

bool ArrangementCanvas::beginSelectedAutomationDrag(const AutomationPick &pick, const juce::MouseEvent &e) {
    if (!hasAutomationSelection() || e.mods.isCommandDown())
        return false;

    const auto &selection = view.geometry.selection;
    const auto [begin, end] = std::minmax(selection.start, selection.end);
    if (begin == end)
        return false;
    const auto bodies = laneBodies();
    const auto body = std::find_if(bodies.begin(), bodies.end(), [&](const auto &candidate) {
        return candidate.track->id == pick.track && candidate.target == pick.target;
    });
    const auto current = view.root.current();
    if (!current || body == bodies.end() || !automationLaneSelected(*body))
        return false;

    AutomationDrag drag;
    drag.origin = drag.lastPointer = e.position;
    drag.height = std::max(1.f, body->scaleBottom - body->top);
    drag.generation = view.root.committedGeneration();
    drag.movesSelection = true;
    bool capturedAnchor = false;
    for (const auto &[track, target] : automationSelectionTargets_) {
        if (!view.root.automationTargetShown(track, target))
            return false;
        const auto envelope = envelopeOf(*current, target);
        if (!envelope.data || !envelope.lane || !editableEnvelope(envelope))
            continue;
        AutomationDragLane lane{track, envelope.lane->id, envelope.data->id, target, {}, {}, {}};
        const auto &points = envelope.data->points;
        const auto first = std::lower_bound(points.begin(), points.end(), begin,
                                            [](const auto &point, auto tick) { return point.time < tick; });
        for (auto point = first; point != points.end() && point->time < end; ++point) {
            lane.points.push_back({point->id, point->time, point->value, point->curve, point->tension});
            lane.pointTimes.push_back(point->time);
            if (track == pick.track && target == pick.target && lane.lane == pick.lane && lane.data == pick.data &&
                point->id == pick.point) {
                drag.anchorTick = point->time;
                drag.anchorData = pick.data;
                capturedAnchor = true;
            }
        }
        if (!lane.points.empty()) {
            std::sort(lane.points.begin(), lane.points.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
            drag.lanes.push_back(std::move(lane));
        }
    }
    if (!capturedAnchor)
        return false;
    automationDrag_ = std::move(drag);
    return true;
}

bool ArrangementCanvas::beginAutomationSegmentDrag(const juce::MouseEvent &e) {
    if (e.getNumberOfClicks() > 1 || e.mods.isCommandDown())
        return false;
    constexpr float lineHit = 4.f, segmentHit = 8.f;
    const auto at = e.position;
    const auto segment = automationSegmentAt(at, segmentHit);
    if (!segment || (segment->distance <= lineHit && !e.mods.isShiftDown()))
        return false;
    const auto current = view.root.current();
    const auto &geometry = view.geometry;
    const auto &body = segment->body;
    const auto envelope = envelopeOf(*current, body.target);
    const auto &points = envelope.data->points;
    const auto &leftPoint = points[segment->rightIndex - 1], &rightPoint = points[segment->rightIndex];
    const auto range = automationRange(body.target);

    AutomationDrag drag;
    drag.origin = drag.lastPointer = at;
    drag.anchorTick = geometry.tick(at.x);
    drag.height = std::max(1.f, body.scaleBottom - body.top);
    drag.generation = view.root.committedGeneration();
    drag.segment = AutomationSegmentPick{segment->left, segment->right};
    drag.anchorData = envelope.data->id;
    AutomationDragLane lane{body.track->id, envelope.lane->id, envelope.data->id, body.target, {}, {}, {}};
    const auto [begin, end] = std::minmax(geometry.selection.start, geometry.selection.end);
    if (hasAutomationSelection() && automationLaneSelected(body) &&
        begin <= drag.anchorTick && drag.anchorTick < end) {
        drag.spliceBounds.emplace(begin, end);

        const auto boundary = [&](std::int64_t tick, auto next) {
            if (next == points.begin())
                return AutomationDragPoint{0, tick, next->value, 0, 0.f};
            const auto &previous = *(next - 1);
            double value = previous.value;
            if (next != points.end() && tick != previous.time && !range.stepped && previous.curve != 0) {
                const auto phase = static_cast<double>(tick - previous.time) /
                                   static_cast<double>(next->time - previous.time);
                value = automationSegmentValue(previous.value, next->value, phase, previous.curve,
                                               previous.tension, previous.curveSlice ? &*previous.curveSlice : nullptr,
                                               automationFloor(body.target));
            }
            const auto curve = next == points.end() || range.stepped ? std::uint8_t{0} : previous.curve;
            return AutomationDragPoint{0, tick, value, curve, previous.tension};
        };
        // Begin takes the settled value after any coincident points. End takes the incoming
        // value before the untouched envelope resumes, which matters at a held step.
        const auto afterBegin = std::upper_bound(points.begin(), points.end(), begin,
                                                [](auto tick, const auto &point) { return tick < point.time; });
        const auto beforeEnd = std::lower_bound(points.begin(), points.end(), end,
                                                [](const auto &point, auto tick) { return point.time < tick; });
        lane.points.push_back(boundary(begin, afterBegin));
        for (auto point = afterBegin; point != beforeEnd; ++point)
            lane.points.push_back({point->id, point->time, point->value, point->curve, point->tension});
        lane.points.push_back(boundary(end, beforeEnd));
    } else if (segment->held) {
        lane.pointTimes = {leftPoint.time};
        lane.points = {{leftPoint.id, leftPoint.time, leftPoint.value, leftPoint.curve, leftPoint.tension}};
    } else {
        lane.pointTimes = {leftPoint.time, rightPoint.time};
        lane.points = {{leftPoint.id, leftPoint.time, leftPoint.value, leftPoint.curve, leftPoint.tension},
                       {rightPoint.id, rightPoint.time, rightPoint.value, rightPoint.curve, rightPoint.tension}};
        if (lane.points[0].id > lane.points[1].id)
            std::swap(lane.points[0], lane.points[1]);
    }
    drag.lanes.push_back(std::move(lane));
    automationDrag_ = std::move(drag);
    return true;
}

void ArrangementCanvas::updateOverwrittenAutomationPoints(AutomationDrag &drag, const engine::Snapshot &current) {
    const auto delta = drag.timeDelta;
    for (auto &lane : drag.lanes) {
        lane.overwritten.clear();
        const auto envelope = envelopeOf(current, lane.target);
        if (delta == 0 || lane.pointTimes.empty() || !envelope.data)
            continue;
        const auto low = lane.pointTimes.front() + std::min<std::int64_t>(0, delta);
        const auto high = lane.pointTimes.back() + std::max<std::int64_t>(0, delta);
        const auto &points = envelope.data->points;
        std::optional<std::size_t> leftIndex, rightIndex;
        if (drag.segment && !drag.spliceBounds) {
            for (std::size_t i = 0; i < points.size(); ++i) {
                if (points[i].id == drag.segment->left.point)
                    leftIndex = i;
                if (points[i].id == drag.segment->right.point)
                    rightIndex = i;
            }
        }
        auto point = std::lower_bound(points.begin(), points.end(), low, [](const auto &entry, auto tick) {
            return entry.time < tick;
        });
        for (; point != points.end() && point->time <= high; ++point) {
            if (std::ranges::binary_search(lane.points, point->id, {}, &AutomationDragPoint::id))
                continue;
            const auto &times = lane.pointTimes;
            // Erase stationary points swept by a moved point, plus any coincident step point
            // on the side a horizontally dragged segment crosses over.
            bool crossed;
            if (delta > 0) {
                const auto after = std::lower_bound(times.begin(), times.end(), point->time);
                crossed = after != times.begin() && point->time - *std::prev(after) <= delta;
                if (!crossed && rightIndex && static_cast<std::size_t>(point - points.begin()) > *rightIndex &&
                    point->time <= points[*rightIndex].time + delta)
                    crossed = true;
            } else {
                const auto next = std::upper_bound(times.begin(), times.end(), point->time);
                crossed = next != times.end() && *next - point->time <= -delta;
                if (!crossed && leftIndex && static_cast<std::size_t>(point - points.begin()) < *leftIndex &&
                    point->time >= points[*leftIndex].time + delta)
                    crossed = true;
            }
            if (crossed)
                lane.overwritten.push_back(point->id);
        }
        std::sort(lane.overwritten.begin(), lane.overwritten.end());
    }
}

void ArrangementCanvas::updateAutomationDrag(const juce::MouseEvent &e) {
    auto &drag = *automationDrag_;
    const auto current = view.root.current();
    if (drag.cancelled || !current || !view.root.automationMode() ||
        drag.generation != view.root.committedGeneration())
        return;

    auto step = e.position - drag.lastPointer;
    drag.lastPointer = e.position;
    if (step == juce::Point<float>{})
        return;
    if (!e.mods.isShiftDown()) {
        drag.shiftAxis = AutomationDrag::Axis::Undecided;
        drag.pendingShift = {};
    } else {
        if (drag.shiftAxis == AutomationDrag::Axis::Undecided) {
            drag.pendingShift += step;
            if (drag.pendingShift.getDistanceFromOrigin() < kAutomationDragSlop)
                return;
            step = drag.pendingShift;
            drag.pendingShift = {};
            drag.shiftAxis = std::abs(step.x) >= std::abs(step.y)
                ? AutomationDrag::Axis::Horizontal : AutomationDrag::Axis::Vertical;
        }
        if (drag.shiftAxis == AutomationDrag::Axis::Horizontal)
            step.y = 0;
        else
            step.x = 0;
    }

    const auto &geo = view.geometry;
    constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    auto minimumTime = -limit, maximumTime = limit;
    double minimumValue = -1, maximumValue = 1;
    for (const auto &lane : drag.lanes) {
        const auto range = automationRange(lane.target);
        for (const auto &point : lane.points) {
            minimumTime = std::max(minimumTime, -point.time);
            maximumTime = std::min(maximumTime, limit - point.time);
            const auto normalized = automationLevel(range, point.value);
            minimumValue = std::max(minimumValue, -normalized);
            maximumValue = std::min(maximumValue, 1 - normalized);
        }
    }
    if (drag.movesSelection) {
        minimumTime = std::max(minimumTime, -std::min(geo.selection.start, geo.selection.end));
        maximumTime = std::min(maximumTime, limit - std::max(geo.selection.start, geo.selection.end));
    }
    if (step.x != 0) {
        drag.horizontalTravel += step.x;
        const auto travelled = geo.tick(drag.origin.x + drag.horizontalTravel) - geo.tick(drag.origin.x);
        const auto wanted = drag.anchorTick + std::clamp(travelled, -drag.anchorTick, limit - drag.anchorTick);
        auto tick = wanted;
        if (travelled != 0) {
            if (view.snaps(e.mods))
                tick = geo.snap(wanted, false);
            const auto anchor = std::find_if(drag.lanes.begin(), drag.lanes.end(), [&](const auto &lane) {
                return lane.data == drag.anchorData;
            });
            if (anchor != drag.lanes.end() && !drag.spliceBounds) {
                const auto envelope = envelopeOf(*current, anchor->target);
                if (envelope.data) {
                    const auto x = geo.x(wanted);
                    auto best = static_cast<double>(kAutomationNeighborSnap);
                    const auto &points = envelope.data->points;
                    auto point = std::lower_bound(points.begin(), points.end(), geo.tick(x - best),
                        [](const auto &entry, auto at) { return entry.time < at; });
                    for (; point != points.end() && geo.x(point->time) <= x + kAutomationNeighborSnap; ++point) {
                        const auto distance = std::abs(geo.x(point->time) - x);
                        if (distance < best &&
                            !std::ranges::binary_search(anchor->points, point->id, {}, &AutomationDragPoint::id)) {
                            best = distance;
                            tick = point->time;
                        }
                    }
                }
            }
        }
        const auto timeDelta = std::clamp(tick - drag.anchorTick, minimumTime, maximumTime);
        if (timeDelta != drag.timeDelta) {
            drag.timeDelta = timeDelta;
            updateOverwrittenAutomationPoints(drag, *current);
        }
    }
    // Shift moves values finely, as measured in Live. Integrating pointer steps
    // keeps the value steady when Shift is pressed or released mid-drag.
    const auto vertical = -static_cast<double>(step.y) / std::max(1.f, drag.height);
    drag.valueDelta = std::clamp(drag.valueDelta + vertical * (e.mods.isShiftDown() ? kAutomationFineValueScale : 1.),
                                 minimumValue, maximumValue);
    if (!drag.movesSelection && !drag.segment) {
        const auto &lane = drag.lanes.front();
        const auto envelope = envelopeOf(*current, lane.target);
        if (envelope.lane)
            showAutomationValue(lane.target,
                automationDragValue(*envelope.lane, lane.target, lane.points.front().value, drag.valueDelta),
                e.position, true);
    } else {
        for (const auto &lane : drag.lanes) {
            if (lane.points.empty() || (drag.movesSelection && lane.data != drag.anchorData))
                continue;
            // A selected point keeps the readout on its own lane. A segment
            // follows the endpoint nearest the mouse, even across its middle.
            const auto distance = [&](const auto &point) {
                return drag.movesSelection ? std::abs(geo.x(point.time) - geo.x(drag.anchorTick))
                                           : std::abs(geo.x(point.time + drag.timeDelta) - e.position.x);
            };
            const auto nearest = std::ranges::min_element(lane.points, {}, distance);
            const auto envelope = envelopeOf(*current, lane.target);
            if (envelope.lane)
                showAutomationValue(lane.target,
                    automationDragValue(*envelope.lane, lane.target, nearest->value, drag.valueDelta), e.position, true);
            break;
        }
    }
    repaint();
}

bool ArrangementCanvas::commitAutomationDrag(const AutomationDrag &drag) {
    const auto current = view.root.current();
    if (drag.cancelled || !current || !view.root.automationMode() ||
        drag.generation != view.root.committedGeneration() || (drag.timeDelta == 0 && drag.valueDelta == 0))
        return false;
    std::vector<OpRequest> requests;
    std::vector<TrackEnvelope> envelopes;
    for (const auto &lane : drag.lanes) {
        const auto envelope = envelopeOf(*current, lane.target);
        if (!view.root.automationTargetShown(lane.track, lane.target) || !editableEnvelope(envelope) ||
            !envelope.lane || !envelope.data || envelope.lane->id != lane.lane || envelope.data->id != lane.data) {
            view.root.say("That automation lane changed during the drag.");
            return false;
        }

        if (drag.spliceBounds) {
            const auto [begin, end] = *drag.spliceBounds;
            std::vector<automation::NativeSpliceKnot> knots;
            knots.reserve(lane.points.size());
            for (const auto &point : lane.points) {
                const auto value = automationDragValue(*envelope.lane, lane.target, point.value, drag.valueDelta);
                knots.push_back({{point.time + drag.timeDelta, value, point.tension, point.curve, 0, 0, 0}, {}});
            }
            const auto from = begin + drag.timeDelta, to = end + drag.timeDelta;
            const bool movedRange = drag.timeDelta != 0
                ? view.root.moveAutomationRange(lane.lane, begin, end, from, to, knots, "Move Automation Segment")
                : view.root.replaceAutomationRange(lane.lane, from, to, knots, "Move Automation Segment");
            if (!movedRange)
                return false;
            if (drag.timeDelta != 0)
                selectAutomationSpan(from, to);
            return true;
        }

        if (isSongTempo(lane.target)) {
            if (drag.lanes.size() != 1) {
                view.root.say("Move Song Tempo separately from the other envelopes.");
                return false;
            }
            std::vector<engine::AutomationPointNode> moved;
            for (const auto &point : lane.points) {
                const auto value = automationDragValue(*envelope.lane, lane.target, point.value, drag.valueDelta);
                moved.push_back({point.id, point.time + drag.timeDelta, value, point.tension, point.curve});
            }
            return view.root.editSongTempo(std::move(moved), lane.overwritten,
                                           drag.segment ? "Move Automation Segment" : "Moving Breakpoints");
        }
        auto points = Payload::array();
        for (const auto &point : lane.points) {
            const auto value = automationDragValue(*envelope.lane, lane.target, point.value, drag.valueDelta);
            if (drag.timeDelta != 0 || value != point.value)
                points.push_back({{"id", point.id}, {"time", point.time + drag.timeDelta}, {"value", value}});
        }
        if (!points.empty()) {
            envelopes.push_back(envelope);
            const char *label = drag.segment ? "Move Automation Segment" : "Moving Breakpoints";
            if (!lane.overwritten.empty()) {
                auto remove = automation::deletePoints(lane.data, lane.lane, nullptr, Payload(lane.overwritten));
                remove.label = label;
                requests.push_back(std::move(remove));
            }
            auto move = automation::movePoints(lane.data, lane.lane, nullptr, std::move(points));
            move.label = label;
            requests.push_back(std::move(move));
        }
    }
    if (requests.empty() || !view.root.submitAutomationMove(std::move(requests), envelopes))
        return false;
    if (drag.movesSelection && drag.timeDelta != 0) {
        const auto &selection = view.geometry.selection;
        selectAutomationSpan(selection.start + drag.timeDelta, selection.end + drag.timeDelta);
    }
    return true;
}

float ArrangementCanvas::AutomationCurveDrag::tensionAt(float y) const noexcept {
    const auto delta = (y - originY) / kCurveTensionDragPixels;
    return std::clamp(initialTension + delta * direction, -1.f, 1.f);
}

std::optional<ArrangementCanvas::AutomationCurvePreview>
ArrangementCanvas::automationCurvePreview(const LaneBody &body, const TrackEnvelope &envelope) const {
    if (!automationCurveDrag_ || view.root.drawMode() || !envelope.lane || !envelope.data)
        return std::nullopt;
    const auto &drag = *automationCurveDrag_;
    if (drag.cancelled || drag.generation != view.root.committedGeneration() ||
        drag.tension == drag.initialTension || drag.left.track != body.track->id ||
        drag.left.target != body.target || drag.left.lane != envelope.lane->id || drag.left.data != envelope.data->id)
        return std::nullopt;
    const auto shape = drag.tension == 0 ? engine::CurveShape::Linear : engine::CurveShape::Bezier;
    return AutomationCurvePreview{drag.left.point, static_cast<std::uint8_t>(shape), drag.tension};
}

void ArrangementCanvas::commitAutomationCurve(const AutomationPick &left, std::uint64_t right,
                                              std::uint8_t shape, float tension) {
    if (!view.root.automationMode() || view.root.drawMode() || !automationPickIsCurrent(left))
        return;
    const auto current = view.root.current();
    const auto envelope = envelopeOf(*current, left.target);
    if (!editableEnvelope(envelope))
        return;
    const auto &points = envelope.data->points;
    const auto point = std::find_if(points.begin(), points.end(), [&](const auto &value) {
        return value.id == left.point;
    });
    if (point == points.end() || std::next(point) == points.end() || std::next(point)->id != right ||
        (point->curve == shape && point->tension == tension))
        return;
    auto request = automation::setCurve(left.data, left.lane, nullptr, Payload::array({left.point}), shape, tension);
    request.label = shape == static_cast<std::uint8_t>(engine::CurveShape::Linear) ? "Straighten Automation Segment"
                                                                                : "Bend Automation Segment";
    if (isSongTempo(left.target)) {
        auto changed = *point;
        changed.curve = shape;
        changed.tension = tension;
        if (view.root.editSongTempo({changed}, {}, request.label.c_str()))
            view.changed();
    } else if (view.root.submitEdits({std::move(request)}))
        view.changed();
}

void ArrangementCanvas::finishAutomationPointClick(const AutomationPick &pick) {
    if (automationPointClick_ == AutomationPointClick::None || !automationPickIsCurrent(pick))
        return;
    const auto current = view.root.current();
    if (!current)
        return;
    const auto envelope = envelopeOf(*current, pick.target);
    if (!envelope.data)
        return;
    const auto point = std::find_if(envelope.data->points.begin(), envelope.data->points.end(),
                                    [&](const auto &entry) { return entry.id == pick.point; });
    if (point == envelope.data->points.end())
        return;
    const auto tick = point->time;
    if (automationPointClick_ == AutomationPointClick::Delete) {
        chosenPoint_.reset();
        suppressAutomationDoubleClick_ = view.root.deleteAutomationPoint(pick.track, pick.target, pick.point);
        if (suppressAutomationDoubleClick_) {
            focusAutomationKeyboardLane({pick.track, pick.target}, tick);
            clearAutomationValueReadout();
        }
        return;
    }
    focusAutomationKeyboardLane({pick.track, pick.target}, tick, pick);
    chosenPoint_ = pick;
}

bool ArrangementCanvas::automationDown(const juce::MouseEvent &e) {
    // With Draw Mode off, a plain breakpoint click deletes and a drag moves it
    // (Live 12 manual 26.7.1). Alt-click selects it at the insert marker (41.5.2).
    if (!view.root.automationMode() || e.mods.isPopupMenu())
        return false;
    std::int64_t titleTrack = 0;
    ResizeEdge titleEdge = ResizeEdge::None;
    if (barAt(e.x, e.y, titleTrack, titleEdge) != nullptr)
        return false;
    if (view.root.drawMode())
        return beginAutomationStroke(e);
    const auto at = e.position;
    const auto current = view.root.current();
    if (!current)
        return false;
    if (const auto hit = automationPointAt(at)) {
        chosenPoint_ = hit;
        const auto mods = e.mods.withoutMouseButtons();
        if (!e.mods.isMiddleButtonDown() && !e.mods.isRightButtonDown()) {
            if (!mods.isAnyModifierKeyDown())
                automationPointClick_ = AutomationPointClick::Delete;
            else if (mods == juce::ModifierKeys(juce::ModifierKeys::altModifier))
                automationPointClick_ = AutomationPointClick::Select;
        }
        if (beginSelectedAutomationDrag(*hit, e))
            return true;
        pointDrag_ = hit;
        pointTick_ = 0;
        if (const auto env = envelopeOf(*current, hit->target); env.data != nullptr)
            for (const auto &point : env.data->points)
                if (point.id == hit->point) {
                    pointTick_ = point.time;
                    pointValue_ = point.value;
                    break;
                }
        repaint();
        return true;
    }
    if (e.mods.withoutMouseButtons() == juce::ModifierKeys(juce::ModifierKeys::altModifier)) {
        if (const auto segment = automationSegmentAt(at, kAutomationCurveHitPixels);
            segment && !segment->held && segment->diagonal) {
            const float tension = segment->curve == static_cast<std::uint8_t>(engine::CurveShape::Bezier)
                                      ? segment->tension : 0.f;
            automationCurveDrag_ = AutomationCurveDrag{segment->left, segment->right.point,
                view.root.committedGeneration(), at.y, tension, tension,
                segment->rightValue > segment->leftValue ? 1.f : -1.f};
            return true;
        }
    }
    if (beginAutomationSegmentDrag(e))
        return true;
    // Shift extends and Ctrl/Cmd picks, as without the mode.
    if (e.mods.isShiftDown() || e.mods.isCommandDown())
        return false;
    // A click splits the authored curve in place. A drag can place the new point off the line.
    const auto line = automationLineAt(at);
    if (!line)
        return false;
    // A double-click's second press adds nothing more.
    if (e.getNumberOfClicks() > 1)
        return true;
    const auto track = line->track->id;
    const auto &target = line->target;
    const auto raw = std::max<std::int64_t>(0, view.geometry.tick(at.x));
    const auto tick = view.snaps(e.mods) ? view.geometry.snap(raw, false) : raw;
    const auto env = envelopeOf(*current, target);
    auto value = view.root.automationCurrent(target);
    if (env.data)
        value = envelopeValue(*env.data, tick, target.stepped, automationFloor(target)).value_or(value);
    // The draft is painted with the envelope, and only the final point becomes an edit.
    automationAddDrag_ = AutomationAddDrag{target, track, tick, value, view.root.committedGeneration(),
                                          !editableEnvelope(env), {}};
    automationAddDrag_->segment = automationSegmentAt(at, 4.f).has_value();
    repaint();
    return true;
}
bool ArrangementCanvas::automationAddDragIsCurrent() const {
    return automationAddDrag_ && !automationAddDrag_->cancelled && view.root.automationMode() && !view.root.drawMode() &&
           automationAddDrag_->generation == view.root.committedGeneration() &&
           view.root.automationTargetShown(automationAddDrag_->track, automationAddDrag_->target);
}
void ArrangementCanvas::cancelDrags() {
    bool changed = false;
    if (curveDrag_) {
        curveDrag_->cancelled = true;
        changed = true;
    }
    if (curveBoxDrag_) {
        curveBoxDrag_.reset();
        changed = true;
    }
    if (curveShapeDrag_) {
        curveShapeDrag_->cancelled = true;
        changed = true;
    }
    if (fadeDrag_) {
        fadeDragCancelled_ = true;
        fadeDragTargets_.clear();
        clearFadeDragCount();
        changed = true;
    }
    if (rangeDrag_) {
        rangeDrag_->cancelled = true;
        changed = true;
    }
    if (takeGesture_) {
        takeGesture_.reset();
        changed = true;
    }
    if (automationAddDrag_) {
        cancelAutomationAddDrag();
        changed = true;
    }
    if (automationTransformDrag_) {
        automationTransformDrag_->cancelled = true;
        changed = true;
    }
    if (automationCurveDrag_) {
        automationCurveDrag_->cancelled = true;
        changed = true;
    }
    if (pointDrag_) {
        pointDrag_.reset();
        chosenPoint_.reset();
        contextMenuPress_ = true;
        clearAutomationValueReadout();
        changed = true;
    }
    if (automationDrag_) {
        automationDrag_->cancelled = true;
        changed = true;
    }
    if (automationStroke_) {
        automationStroke_->cancelled = true;
        changed = true;
    }
    if (moving_ != 0 || resizing_ != 0 || panning || lanePress_) {
        moving_ = resizing_ = 0;
        keyResize_ = false;
        panning = false;
        lanePress_ = false;
        movingAcross_.clear();
        movingToNewTrack_ = copying_ = selectOnUp_ = clipMoveStarted_ = false;
        toggleOnUp_ = 0;
        contextMenuPress_ = true;
        changed = true;
    }
    if (changed)
        repaint();
}
void ArrangementCanvas::cancelAutomationAddDrag() {
    if (!automationAddDrag_ || automationAddDrag_->cancelled)
        return;
    automationAddDrag_->cancelled = true;
    clearAutomationValueReadout();
    repaint();
}
void ArrangementCanvas::updateAutomationAddDrag(const juce::MouseEvent &e) {
    if (!automationAddDragIsCurrent()) {
        cancelAutomationAddDrag();
        return;
    }
    auto &drag = *automationAddDrag_;
    drag.segment = false;
    for (const auto &body : laneBodies())
        if (body.track->id == drag.track && body.target == drag.target) {
            const auto raw = std::max<std::int64_t>(0, view.geometry.tick(e.position.x));
            drag.tick = view.snaps(e.mods) ? view.geometry.snap(raw, false) : raw;
            drag.value = automationValue(e.position.y, automationRange(drag.target), body.top, body.scaleBottom);
            showAutomationValue(drag.target, writtenAutomationValue(drag.target, drag.value), e.position, true);
            break;
        }
}
std::optional<ArrangementCanvas::AutomationSegmentHit> ArrangementCanvas::automationSegmentAt(
    juce::Point<float> at, float maxDistance) const {
    const auto current = view.root.current();
    if (!current)
        return std::nullopt;
    const auto &geometry = view.geometry;
    std::optional<AutomationSegmentHit> hit;
    for (const auto &body : laneBodies()) {
        if (at.y < body.top || at.y > body.bottom)
            continue;
        const auto envelope = envelopeOf(*current, body.target);
        if (!envelope.data || !envelope.lane || !editableEnvelope(envelope))
            continue;
        const auto &points = envelope.data->points;
        // The horizontal extensions outside the authored knots aren't editable segments.
        const auto right = std::upper_bound(points.begin(), points.end(), at.x, [&](float x, const auto &point) {
            return static_cast<double>(x) < geometry.x(point.time);
        });
        if (right == points.begin() || right == points.end())
            continue;
        const auto &leftPoint = *(right - 1), &rightPoint = *right;
        const auto range = automationRange(body.target);
        const AutomationCurveProjection projection{geometry, range, body.top, body.scaleBottom,
            automationFloor(body.target)};
        const auto from = projection.mark(leftPoint.time, leftPoint.value, leftPoint.curve, leftPoint.tension,
                                          leftPoint.curveSlice ? &*leftPoint.curveSlice : nullptr);
        const auto to = projection.mark(rightPoint.time, rightPoint.value);
        const auto path = projection.segmentPath(from, to, 0.f, static_cast<float>(getWidth()));
        if (path.isEmpty())
            continue;
        juce::Point<float> nearest;
        path.getNearestPoint(at, nearest);
        const float distance = nearest.getDistanceFrom(at);
        if (distance > maxDistance || (hit && hit->distance <= distance))
            continue;
        const auto pick = [&](const auto &point) {
            return AutomationPick{body.track->id, point.id, body.target, envelope.lane->id, envelope.data->id};
        };
        hit = AutomationSegmentHit{body, pick(leftPoint), pick(rightPoint), leftPoint.value, rightPoint.value,
            leftPoint.curve, leftPoint.tension, distance, static_cast<std::size_t>(right - points.begin()),
            projection.held(from), from.at.y != to.at.y};
    }
    return hit;
}

std::optional<ArrangementCanvas::LaneBody> ArrangementCanvas::automationLineAt(juce::Point<float> at) const {
    // The lane whose envelope, as paintAutomation draws it, passes within a few pixels of `at`.
    const auto current = view.root.current();
    if (!current)
        return std::nullopt;
    constexpr float kLineHit = 4.f;
    for (const auto &body : laneBodies()) {
        if (at.y < body.top - kLineHit || at.y > body.bottom + kLineHit)
            continue;
        const auto &target = body.target;
        const auto range = automationRange(target);
        const auto env = envelopeOf(*current, target);
        const AutomationCurveProjection projection{view.geometry, range, body.top, body.scaleBottom,
            automationFloor(target)};
        std::vector<AutomationMark> points;
        if (env.data != nullptr)
            for (const auto &p : env.data->points)
                points.push_back(projection.mark(p.time, p.value, p.curve, p.tension,
                                                 p.curveSlice ? &*p.curveSlice : nullptr));
        if (points.empty())
            points.push_back(projection.mark(0, view.root.automationCurrent(target)));
        juce::Point<float> nearest;
        projection.path(points, 0, static_cast<float>(getWidth())).getNearestPoint(at, nearest);
        if (nearest.getDistanceFrom(at) <= kLineHit)
            return body;
    }
    return std::nullopt;
}
const engine::ClipNode *ArrangementCanvas::selectedAudioClipForVolumeCurve() const {
    const auto &selection = view.geometry.selection;
    if (view.takeSelection) {
        const auto &take = *view.takeSelection;
        if (const auto *track = view.reader().findTrack(take.track))
            for (const auto &clip : track->takeClips)
                if (clip->audio && clip->laneId == take.lane && take.start >= clip->posTicks &&
                    take.start - clip->posTicks < clip->lengthTicks)
                    return clip.get();
        return nullptr;
    }
    if (selection.clip != 0)
        if (const auto *track = view.reader().findTrack(selection.track))
            for (const auto &clip : track->clips)
                if (clip->id == selection.clip && clip->audio)
                    return clip.get();
    return nullptr;
}

bool ArrangementCanvas::canToggleSelectedClipVolumeCurve() const { return selectedAudioClipForVolumeCurve() != nullptr; }

bool ArrangementCanvas::toggleSelectedClipVolumeCurve() {
    if (const auto *clip = selectedAudioClipForVolumeCurve()) {
        toggleClipVolumeCurve(clip->id);
        return true;
    }
    return false;
}

void ArrangementCanvas::toggleClipVolumeCurve(std::int64_t clip) {
    if (!visibleClipVolumeCurves_.erase(clip))
        visibleClipVolumeCurves_.insert(clip);
    repaint();
}

const engine::ClipNode *ArrangementCanvas::clipVolumeCurveButtonAt(juce::Point<int> at) const {
    if (!getLocalBounds().contains(at) || moving_ || resizing_ || renamingClip_)
        return nullptr;
    const auto &geo = view.geometry;
    const auto rows = geo.rows(view.reader());
    int top = 0;
    const auto row = geo.rowAt(view.reader(), at.y, &top);
    if (row >= rows.size())
        return nullptr;
    const auto &track = *rows[row].track;
    const auto *clips = &track.clips;
    std::optional<std::int64_t> lane;
    const int offset = at.y - top;
    if (offset >= geo.heightFor(track.id)) {
        const int takeOffset = offset - geo.stackHeightFor(track.id);
        const auto lanes = geo.takeLanes(track);
        if (takeOffset < 0 || static_cast<std::size_t>(takeOffset / ArrangementGeometry::takeLaneHeight) >= lanes.size())
            return nullptr;
        top = at.y - takeOffset % ArrangementGeometry::takeLaneHeight;
        lane = lanes[static_cast<std::size_t>(takeOffset / ArrangementGeometry::takeLaneHeight)].id;
        clips = &track.takeClips;
    }
    if (at.y < top + 1 || at.y >= top + 1 + kClipBarHeight)
        return nullptr;
    for (auto it = clips->rbegin(); it != clips->rend(); ++it) {
        const auto &clip = **it;
        if (clip.laneId != lane)
            continue;
        const double x = geo.x(clip.posTicks), end = geo.x(clip.posTicks + clip.lengthTicks);
        if (at.x < x || at.x >= end)
            continue;
        if (!clip.audio)
            return nullptr;
        const bool problem = hasPlaybackProblem(clip.id) || view.root.clipMediaOffline(clip) ||
                             (view.root.clipPlaybackUnavailable && view.root.clipPlaybackUnavailable(clip.id));
        const float left = static_cast<float>(std::max(-1., x));
        const float right = static_cast<float>(std::min(end, static_cast<double>(getWidth() + 1)));
        return clipVolumeCurveButtonBounds(left, right, static_cast<float>(top + 1), problem).contains(at.toFloat())
                   ? &clip : nullptr;
    }
    return nullptr;
}

std::vector<ArrangementCanvas::ClipBody> ArrangementCanvas::clipBodies() const {
    // Every clip drawn, where it is drawn: the same walk as the paint, the foot over the tracks
    // scrolled under it.
    std::vector<ClipBody> out;
    const auto &geo = view.geometry;
    const auto rows = geo.rows(view.reader());
    const auto foot = geo.footStart(rows);
    const int footY = geo.footTop(view.reader());
    int top = -geo.scrollY;
    for (const auto row : rows) {
        if (row.position == foot)
            top = footY;
        const auto *t = row.track;
        const int h = geo.heightFor(t->id);
        // A track scrolled under the returns' and Main's foot is cut at its top, as the paint covers
        // it there: nothing under the foot is hit (barAt's rule).
        const float bottom = static_cast<float>(row.position < foot && foot < rows.size() ? std::min(top + h - 3, footY) : top + h - 3);
        const float bodyTop = static_cast<float>(top + 1 + kClipBarHeight);
        if (h > 0 && bottom > bodyTop)
            for (const auto &c : t->clips)
                if (c)
                    out.push_back({t, c.get(), static_cast<float>(geo.x(c->posTicks)),
                                   static_cast<float>(geo.x(c->posTicks + c->lengthTicks)), bodyTop, bottom});
        top += geo.rowHeight(*t);
    }
    return out;
}
bool ArrangementCanvas::fadeHandlesShown(const engine::ClipNode &c) const {
    return c.audio && (showFades || (fadeDrag_ && !fadeDragCancelled_ &&
                       (fadeDrag_->clip == c.id || std::ranges::find(fadeDragTargets_, c.id, &FadeDragTarget::clip) != fadeDragTargets_.end())) ||
                       (!view.root.automationMode() && (c.id == hoverClip_ || view.geometry.clipSelected(c.id))));
}
void ArrangementCanvas::fadesOf(const engine::ClipNode &c, engine::ClipFadeHandles &in, engine::ClipFadeHandles &out,
                                std::optional<double> &inTension, std::optional<double> &outTension) const {
    in = fadeHandles(c, true);
    out = fadeHandles(c, false);
    inTension = c.fadeInTension;
    outTension = c.fadeOutTension;
    if (!fadeDrag_ || fadeDragCancelled_)
        return;
    if (fadeJoin_.ok)
        for (const auto &join : fadeJoin_.opened) {
            if (join.left == c.id) out = {};
            if (join.right == c.id) in = {};
        }
    const auto changed = std::ranges::find(fadeDragTargets_, c.id, &FadeDragTarget::clip);
    if (changed == fadeDragTargets_.end())
        return;
    if (fadeDrag_->curve && changed->bentShape.empty())
        (fadeDrag_->in ? inTension : outTension) = fadeTension_;
    else if (!fadeDrag_->curve)
        (fadeDrag_->in ? in : out) = changed->handles;
}

std::span<const engine::FadeShapePoint> ArrangementCanvas::fadeShapeOf(const engine::ClipNode &clip, bool in) const {
    if (fadeDrag_ && !fadeDragCancelled_ && fadeDrag_->in == in) {
        const auto target = std::ranges::find(fadeDragTargets_, clip.id, &FadeDragTarget::clip);
        if (target != fadeDragTargets_.end() && !target->bentShape.empty()) return target->bentShape;
    }
    return clip.manualFadeShapes ? std::span<const engine::FadeShapePoint>{(*clip.manualFadeShapes)[in ? 0 : 1]}
                                 : std::span<const engine::FadeShapePoint>{};
}

clip_edit::FadeRelation ArrangementCanvas::heldFadeRelation() const noexcept {
    return fadeDragPicked_.value_or(clip_edit::fadeDragRelation(fadeDragShift_, shiftFadeRelation_));
}
void ArrangementCanvas::planHeldFadeDrag() {
    if (!fadeDrag_ || fadeDragCancelled_ || !fadeDragMoved_)
        return;
    const auto at = fadeDragAtTick_;
    const bool leftward = juce::roundToInt(fadeDragPointer_.x) < fadeFromX_;
    if (const auto current = view.root.current()) {
        const auto clips = view.geometry.selectedClips();
        const auto relation = heldFadeRelation();
        if (!fadeDrag_->curve) {
            clip_edit::FadeSideEdit side;
            (fadeDrag_->start ? side.start : side.length) = clip_edit::TimePoint{0, fadeTicks_};
            fadeDragRecipe_ = {};
            (fadeDrag_->in ? fadeDragRecipe_.in : fadeDragRecipe_.out) = std::move(side);
            fadeDragRecipe_.relation = relation;
            fadeDragRecipe_.gradeReversed = leftward;
            fadeDragRecipe_.pointer = clip_edit::TimePoint{0, at};
        }
        std::vector<clip_edit::CrossfadePlan::Join> joins;
        fadeDragTargets_ = planFadeDrag(*current, clips, fadeDrag_->clip, fadeDrag_->in, fadeDrag_->start,
            fadeTicks_, at, relation, leftward, fadeDrag_->curve ? std::optional{fadeTension_} : std::nullopt,
            fadeTension_ - fadeTensionFrom_, joins);
        fadeJoin_ = {};
        if (!joins.empty()) {
            std::vector<std::int64_t> pairIds;
            for (const auto &join : joins) {
                pairIds.push_back(join.left);
                pairIds.push_back(join.right);
            }
            fadeJoin_ = clip_edit::prepareCrossfade(view.root.editStore(), pairIds, {}, 1, {}, view.root.editRate(), joins);
        }
    }
    showFadeDragCount();
    repaint();
}
namespace {
constexpr float kFadeChooserGap = 16.f;     // from the pointer's tip to the tag, as the sheet sets it
constexpr float kFadeChooserTagHeight = 20.f;
constexpr float kFadeChooserRow = 18.f;
constexpr float kFadeChooserWidth = 196.f;
} // namespace
std::optional<ArrangementCanvas::FadeDragChooser> ArrangementCanvas::fadeDragChooser() const {
    // Only across a selection: one clip's fade drags as Live's, with no tag.
    if (!fadeDrag_ || fadeDragCancelled_ || !fadeDragMoved_ || fadeDragAudioClips_ < 2)
        return std::nullopt;
    FadeDragChooser shown;
    shown.count = fadeDragTargets_.size();
    shown.relation = heldFadeRelation();
    shown.picked = fadeDragPicked_.has_value();
    // The tag: the side, the held clip's fade as it will be, and how many clips change (sheet fades-1, 1).
    auto words = juce::String(fadeDrag_->in ? "Fade in" : "Fade out");
    if (fadeDrag_->curve) {
        words << "  curve";
    } else if (const auto snapshot = view.root.current()) {
        std::int64_t fadeLength = fadeTicks_;
        if (const auto held = std::ranges::find(fadeDragTargets_, fadeDrag_->clip, &FadeDragTarget::clip);
            held != fadeDragTargets_.end())
            fadeLength = fadeDrag_->start ? held->handles.zeroTicks : held->handles.peakTicks;
        if (const auto *heldClip = fadeEditorClip(*snapshot, fadeDrag_->clip)) {
            // Measured from the clip's edge the fade runs from, through the song's tempo.
            const auto edge = fadeDrag_->in ? heldClip->posTicks : heldClip->posTicks + heldClip->lengthTicks;
            const auto inner = fadeDrag_->in ? edge + fadeLength : edge - fadeLength;
            const auto *tempoMap = view.reader().tempo();
            const double seconds = tempoMap != nullptr
                                       ? std::abs(tempoMap->ticksToSeconds(edge) - tempoMap->ticksToSeconds(inner))
                                       : static_cast<double>(fadeLength) * .5 / static_cast<double>(textproj::kPPQ);
            words << "  " << fadeLengthText(seconds * 1000., false);
        }
    }
    words << "  " << juce::String(juce::CharPointer_UTF8("\xc3\x97")) << juce::String(static_cast<juce::int64>(shown.count));
    shown.text = words;
    const auto tagFont = look::font(look::fontSmall);
    const float tagWidth = juce::GlyphArrangement::getStringWidth(tagFont, words) + 16.f;
    const bool offers = !fadeDrag_->curve;
    const float boxWidth = offers ? std::max(tagWidth, kFadeChooserWidth) : tagWidth;
    const float listHeight = offers ? kFadeChooserRow * static_cast<float>(kFadeSharing.size()) + 8.f : 0.f;
    const float wholeHeight = kFadeChooserTagHeight + (offers ? 4.f + listHeight : 0.f);
    // Beside the pointer, turned to its other side where the lanes end.
    float boxX = fadeDragPointer_.x + kFadeChooserGap;
    if (boxX + boxWidth > static_cast<float>(getWidth()))
        boxX = fadeDragPointer_.x - kFadeChooserGap - boxWidth;
    float boxY = fadeDragPointer_.y - 6.f;
    if (boxY + wholeHeight > static_cast<float>(getHeight()))
        boxY = static_cast<float>(getHeight()) - wholeHeight;
    boxX = std::max(0.f, boxX);
    boxY = std::max(0.f, boxY);
    shown.tag = {boxX, boxY, tagWidth, kFadeChooserTagHeight};
    if (offers)
        shown.list = {boxX, boxY + kFadeChooserTagHeight + 4.f, boxWidth, listHeight};
    return shown;
}
void ArrangementCanvas::paintFadeDragChooser(juce::Graphics &g) const {
    const auto shown = fadeDragChooser();
    if (!shown)
        return;
    const auto frameBox = [&g](juce::Rectangle<float> area) {
        g.setColour(look::display);
        g.fillRoundedRectangle(area, 4.f);
        g.setColour(look::buttonHoverEdge);
        g.drawRoundedRectangle(area.reduced(.5f), 4.f, 1.f);
    };
    frameBox(shown->tag);
    g.setFont(look::font(look::fontSmall));
    g.setColour(look::display.contrasting(.85f));
    g.drawText(shown->text, shown->tag.withTrimmedLeft(8.f), juce::Justification::centredLeft, false);
    if (shown->list.isEmpty())
        return;
    frameBox(shown->list);
    const auto shiftGives = clip_edit::fadeDragRelation(true, shiftFadeRelation_);
    for (std::size_t i = 0; i < kFadeSharing.size(); ++i) {
        const auto rowArea = juce::Rectangle<float>(shown->list.getX(), shown->list.getY() + 4.f + kFadeChooserRow * static_cast<float>(i),
                                                    shown->list.getWidth(), kFadeChooserRow);
        const bool inUse = kFadeSharing[i].first == shown->relation;
        // A ring for each, filled in the accent for the one in use, as the sheet's relations are marked.
        const auto ring = juce::Rectangle<float>(8.f, 8.f).withCentre({rowArea.getX() + 12.f, rowArea.getCentreY()});
        g.setColour(inUse ? look::accent : look::display.contrasting(.6f));
        g.drawEllipse(ring, 1.4f);
        if (inUse)
            g.fillEllipse(ring.reduced(2.f));
        g.setColour(inUse ? look::display.contrasting() : look::display.contrasting(.85f));
        g.drawText(kFadeSharing[i].second, rowArea.withTrimmedLeft(22.f).withTrimmedRight(44.f), juce::Justification::centredLeft, true);
        // Its key, and Shift beside the one Shift gives.
        g.setColour(look::display.contrasting(.6f));
        auto keyText = juce::String(static_cast<int>(i) + 1);
        if (kFadeSharing[i].first == shiftGives)
            keyText = "Shift  " + keyText;
        g.drawText(keyText, rowArea.withTrimmedRight(8.f), juce::Justification::centredRight, false);
    }
}
// ADR-0273 d20, reading, his to strike. The plan and submit do not depend on
// the count or on the Status Bar retaining this message.
void ArrangementCanvas::showFadeDragCount() {
    if (fadeDragTargets_.empty()) {
        clearFadeDragCount();
        return;
    }
    const auto count = fadeDragTargets_.size();
    const auto status = std::to_string(count) + (count == 1 ? " clip will change" : " clips will change");
    if (fadeDragStatus_ != status) {
        fadeDragStatus_ = status;
        view.root.say(status);
    }
}
void ArrangementCanvas::clearFadeDragCount() {
    if (!fadeDragStatus_.empty() && view.root.error() == fadeDragStatus_)
        view.root.say({});
    fadeDragStatus_.clear();
}
void ArrangementCanvas::paintFades(juce::Graphics &g, const engine::ClipNode &c, float left, float right, float top,
                                   float bottom) const {
    // Live's fades (the manual's Adjusted Fades figure): the part of the clip the fade takes away
    // darkened above its curve, the curve drawn; with the handles shown, a square at each fade's
    // peak and a diamond on each curve.
    if (bottom - top < 8.f || right - left < 4.f)
        return;
    engine::ClipFadeHandles in, out;
    std::optional<double> inTension, outTension;
    fadesOf(c, in, out, inTension, outTension);
    const auto &geo = view.geometry;
    const auto x = [&](bool incoming, std::int64_t ticks) {
        return static_cast<float>(geo.x(incoming ? c.posTicks + ticks : c.posTicks + c.lengthTicks - ticks));
    };
    const float xIn = x(true, in.peakTicks), xOut = x(false, out.peakTicks);
    const float startIn = x(true, in.zeroTicks), startOut = x(false, out.zeroTicks);
    const auto curveY = [&](double shape) { return bottom - static_cast<float>(shape) * (bottom - top); };
    constexpr float visibleLeft = -2.f;
    const float visibleRight = static_cast<float>(getWidth()) + 2.f;
    const auto nearView = [&](float at, float radius) {
        return at + radius >= visibleLeft && at - radius <= visibleRight;
    };
    const auto draw = [&](float x0, float x1, bool fadeIn, std::int64_t curve, const std::optional<double> &tension, bool joining = false) {
        const auto width = static_cast<double>(x1) - x0;
        const float from = std::max(x0, visibleLeft), to = std::min(x1, visibleRight);
        if (width < 1. || to <= from)
            return;
        juce::Path line, shade;
        const auto points = joining ? std::span<const engine::FadeShapePoint>{} : fadeShapeOf(c, fadeIn);
        // At close zoom even a short fade can span millions of pixels. Sample the visible
        // section only, using the original endpoints to evaluate its shape.
        const int steps = std::max(2, static_cast<int>((to - from) / 3.f));
        for (int i = 0; i <= steps; ++i) {
            const float px = from + (static_cast<float>(i) / static_cast<float>(steps)) * (to - from);
            const double u = (static_cast<double>(px) - x0) / width;
            const float py = curveY(engine::clipFadeShape(fadeIn ? u : 1.0 - u, curve, tension, points));
            if (i == 0)
                line.startNewSubPath(px, py);
            else
                line.lineTo(px, py);
        }
        shade = line;
        shade.lineTo(to, top);
        shade.lineTo(from, top);
        shade.closeSubPath();
        g.setColour(look::ink.withAlpha(0.22f));
        g.fillPath(shade);
        g.setColour(look::ink.withAlpha(0.85f));
        g.strokePath(line, juce::PathStrokeType(1.f));
    };
    const bool bendingIn = fadeDrag_ && fadeDrag_->curve && fadeDrag_->in && inTension != c.fadeInTension;
    const bool bendingOut = fadeDrag_ && fadeDrag_->curve && !fadeDrag_->in && outTension != c.fadeOutTension;
    const auto inCurve = bendingIn ? kBentFadeCurve : c.fadeInCurve, outCurve = bendingOut ? kBentFadeCurve : c.fadeOutCurve;
    g.setColour(look::ink.withAlpha(0.22f));
    const auto shadeOutside = [&](float from, float to) {
        from = std::max(from, visibleLeft);
        to = std::min(to, visibleRight);
        if (to > from)
            g.fillRect(from, top, to - from, bottom - top);
    };
    shadeOutside(left, startIn);
    shadeOutside(startOut, right);
    draw(startIn, xIn, true, inCurve, inTension);
    draw(xOut, startOut, false, outCurve, outTension);
    if (fadeDrag_ && !fadeDragCancelled_ && fadeJoin_.ok)
        for (const auto &join : fadeJoin_.opened) {
            if ((fadeDrag_->in ? join.left : join.right) != c.id) continue;
            const auto a = static_cast<float>(geo.x(join.beginTicks)), b = static_cast<float>(geo.x(join.endTicks));
            draw(a, b, false, 1, {}, true);
            draw(a, b, true, 1, {}, true);
        }
    if (!fadeHandlesShown(c))
        return;
    const auto &active = fadeDrag_ ? fadeDrag_ : selectedFade_;
    if (active && active->clip == c.id) {
        const auto limit = active->start ? (active->in ? in.peakTicks : out.peakTicks) : fadePeakLimit(c, active->in);
        const float at = x(active->in, limit);
        if (nearView(at, 1.f)) {
            constexpr float dashes[] = {2.f, 2.f};
            g.setColour(look::ink.withAlpha(.8f));
            g.drawDashedLine({at, top, at, bottom}, dashes, 2);
        }
    }
    const auto square = [&](float horizontal, float y, bool chosen) {
        if (!nearView(horizontal, 4.f))
            return;
        const auto box = juce::Rectangle<float>(horizontal - 3.5f, y, 7.f, 7.f);
        g.setColour(chosen ? look::handleChosen : look::handle);
        g.fillRect(box);
        g.setColour(look::ink);
        g.drawRect(box, 1.f);
    };
    const auto diamond = [&](float horizontal, float y, bool chosen) {
        if (!nearView(horizontal, 5.f))
            return;
        juce::Path d;
        d.addQuadrilateral(horizontal, y - 4.f, horizontal + 4.f, y, horizontal, y + 4.f, horizontal - 4.f, y);
        g.setColour(chosen ? look::handleChosen : look::handle);
        g.fillPath(d);
        g.setColour(look::ink);
        g.strokePath(d, juce::PathStrokeType(1.f));
    };
    const auto chosen = [&](bool fadeIn, bool curve, bool start = false) {
        return active && active->clip == c.id && active->in == fadeIn && active->curve == curve && active->start == start;
    };
    square(std::max(left + 3.5f, xIn), top, chosen(true, false));
    square(std::min(right - 3.5f, xOut), top, chosen(false, false));
    if (in.peakTicks > in.zeroTicks) {
        square(std::max(left + 3.5f, startIn), bottom - 7.f, chosen(true, false, true));
        diamond((startIn + xIn) / 2.f, curveY(engine::clipFadeShape(0.5, inCurve, inTension, fadeShapeOf(c, true))),
                chosen(true, true));
    }
    if (out.peakTicks > out.zeroTicks) {
        square(std::min(right - 3.5f, startOut), bottom - 7.f, chosen(false, false, true));
        diamond((xOut + startOut) / 2.f, curveY(engine::clipFadeShape(0.5, outCurve, outTension, fadeShapeOf(c, false))),
                chosen(false, true));
    }
}
std::optional<juce::Point<float>> ArrangementCanvas::fadeHandlePoint(const FadeHandle &h) const {
    for (const auto &b : clipBodies())
        if (b.clip->id == h.clip)
            return fadeHandlePoint(h, b);
    return std::nullopt;
}
std::optional<juce::Point<float>> ArrangementCanvas::fadeHandlePoint(const FadeHandle &h, const ClipBody &b) const {
    const auto &c = *b.clip;
    if (c.id != h.clip || !fadeHandlesShown(c) || b.bottom - b.top < 8.f)
        return std::nullopt;
    engine::ClipFadeHandles in, out;
    std::optional<double> inTension, outTension;
    fadesOf(c, in, out, inTension, outTension);
    const auto handles = h.in ? in : out;
    if ((h.start || h.curve) && handles.peakTicks <= handles.zeroTicks)
        return std::nullopt;
    const auto point = [&](std::int64_t ticks) {
        return static_cast<float>(view.geometry.x(h.in ? c.posTicks + ticks : c.posTicks + c.lengthTicks - ticks));
    };
    const auto peak = point(handles.peakTicks), start = point(handles.zeroTicks);
    if (!h.curve) {
        const auto raw = h.start ? start : peak;
        return juce::Point<float>(h.in ? std::max(b.left + 3.5f, raw) : std::min(b.right - 3.5f, raw),
                                  h.start ? b.bottom - 3.5f : b.top + 3.5f);
    }
    const bool bending = fadeDrag_ && !fadeDragCancelled_ && fadeDrag_->curve && fadeDrag_->in == h.in &&
                         (h.in ? inTension != c.fadeInTension : outTension != c.fadeOutTension);
    const auto curve = bending ? kBentFadeCurve : h.in ? c.fadeInCurve : c.fadeOutCurve;
    const auto shape = engine::clipFadeShape(0.5, curve, h.in ? inTension : outTension, fadeShapeOf(c, h.in));
    return juce::Point<float>((start + peak) / 2.f, b.bottom - static_cast<float>(shape) * (b.bottom - b.top));
}
std::optional<bool> ArrangementCanvas::fadeLineAt(juce::Point<float> at) const {
    for (const auto &b : clipBodies()) {
        const auto &c = *b.clip;
        if (!c.audio || b.bottom - b.top < 8.f || at.x < b.left - kFadeLineHitPixels ||
            at.x > b.right + kFadeLineHitPixels || at.y < b.top - kFadeLineHitPixels ||
            at.y > b.bottom + kFadeLineHitPixels)
            continue;
        // Its handles, where they show.
        if (const auto handle = fadeHandleAt(juce::roundToInt(at.x), juce::roundToInt(at.y));
            handle && handle->clip == c.id) {
            const auto point = fadeHandlePoint(*handle, b);
            if (point && point->getDistanceFrom(at) <= kFadeLineHitPixels + 2.f)
                return handle->in;
        }
        // The line as paintFades draws it, sampled near the point.
        engine::ClipFadeHandles in, out;
        std::optional<double> inTension, outTension;
        fadesOf(c, in, out, inTension, outTension);
        for (const bool fadeIn : {true, false}) {
            const auto &h = fadeIn ? in : out;
            if (h.peakTicks <= h.zeroTicks)
                continue;
            const auto x = [&](std::int64_t ticks) {
                return static_cast<float>(view.geometry.x(fadeIn ? c.posTicks + ticks : c.posTicks + c.lengthTicks - ticks));
            };
            const float x0 = fadeIn ? x(h.zeroTicks) : x(h.peakTicks), x1 = fadeIn ? x(h.peakTicks) : x(h.zeroTicks);
            const float width = x1 - x0;
            const float from = std::max(x0, at.x - kFadeLineHitPixels), to = std::min(x1, at.x + kFadeLineHitPixels);
            if (width < 1.f || to < from)
                continue;
            const auto points = fadeShapeOf(c, fadeIn);
            const auto curve = fadeIn ? c.fadeInCurve : c.fadeOutCurve;
            const auto &tension = fadeIn ? inTension : outTension;
            for (float px = from;; px = std::min(to, px + .5f)) {
                const double u = static_cast<double>(px - x0) / static_cast<double>(width);
                const auto shape = engine::clipFadeShape(fadeIn ? u : 1.0 - u, curve, tension, points);
                const float py = b.bottom - static_cast<float>(shape) * (b.bottom - b.top);
                if (juce::Point<float>(px, py).getDistanceFrom(at) <= kFadeLineHitPixels)
                    return fadeIn;
                if (px >= to)
                    break;
            }
        }
    }
    return std::nullopt;
}
std::optional<ArrangementCanvas::FadeHandle> ArrangementCanvas::fadeHandleAt(int x, int y) const {
    const juce::Point<float> at(static_cast<float>(x), static_cast<float>(y));
    std::optional<FadeHandle> nearest;
    float distance = 6.f;
    for (const auto &b : clipBodies()) {
        if (!fadeHandlesShown(*b.clip))
            continue;
        for (const bool in : {true, false})
            for (const auto &h : {FadeHandle{b.clip->id, b.track->id, in, true},
                                  FadeHandle{b.clip->id, b.track->id, in, false},
                                  FadeHandle{b.clip->id, b.track->id, in, false, true}}) {
                if (const auto p = fadeHandlePoint(h, b); p && p->getDistanceFrom(at) < distance) {
                    distance = p->getDistanceFrom(at);
                    nearest = h;
                }
            }
    }
    return nearest;
}
void ArrangementCanvas::mouseExit(const juce::MouseEvent &) {
    if (std::exchange(curveShapeHover_, std::nullopt))
        repaint();
    if (automationTransformHover_) {
        automationTransformHover_.reset();
        repaint();
    }
    if (!pointDrag_ && !automationDrag_) clearAutomationValueReadout();
    hoverAutomationPoint({});
    if (hoverClip_ != 0) {
        hoverClip_ = 0;
        repaint();
    }
}
bool ArrangementCanvas::beginClipRename(std::int64_t clip) {
    // The clip and its track as they are now, not as this window last drew them.
    const auto now = view.root.current();
    if (!now || clip == 0)
        return false;
    const engine::TrackNode *track = nullptr;
    const engine::ClipNode *node = nullptr;
    for (const auto &t : now->tracks)
        for (const auto &c : t->clips)
            if (c->id == clip) {
                track = t.get();
                node = c.get();
            }
    if (track == nullptr || node == nullptr)
        return false;
    // Its title bar where this window draws it, scrolled into sight first.
    auto &geo = view.geometry;
    if (geo.reveal(view.reader(), track->id))
        view.applyView();
    const int top = geo.rowTop(view.reader(), track->id);
    if (top < -kClipBarHeight || top >= getHeight())
        return false;
    const int left = std::max(0, static_cast<int>(geo.drawableX(node->posTicks)));
    const int right = std::min(getWidth(), static_cast<int>(geo.drawableX(node->posTicks + node->lengthTicks)));
    renamingClip_ = clip;
    clipEditor.setBounds(left, top + 1, std::max(120, right - left), 20);
    clipEditor.setText(juce::String::fromUTF8(node->name.c_str()), false);
    clipEditor.selectAll();
    clipEditor.setVisible(true);
    if (clipEditor.isShowing())
        focusIfShowing(clipEditor);
    repaint();
    return true;
}
bool ArrangementCanvas::commitClipRename() {
    const auto id = renamingClip_;
    if (id == 0)
        return false;
    const auto text = clipEditor.getText().trim().toStdString();
    const auto now = view.root.current();
    if (!now)
        return false;
    for (const auto &t : now->tracks)
        for (const auto &c : t->clips)
            if (c->id == id)
                return c->name == text || view.root.submitEdit("clip.setName", {{"id", id}, {"name", text}}, "Change Value");
    return false; // gone while it was being renamed
}
void ArrangementCanvas::endClipRename() {
    renamingClip_ = 0;
    clipEditor.setVisible(false);
    if (isShowing())
        focusIfShowing(*this);
    repaint();
}
void ArrangementCanvas::focusLost(FocusChangeType) {
    cancelAutomationAddDrag();
    clearReleasedFadeHandles();
}
void ArrangementCanvas::clearReleasedFadeHandles() {
    if (showFades && !shortcutKeyDown(view.root.input, showFadesKey_)) {
        showFades = false;
        repaint();
    }
}
bool ArrangementCanvas::keyStateChanged(bool down) {
    clearReleasedFadeHandles();
    return !keyResizing() && view.menuKeyChanged(down, false);
}
void ArrangementCanvas::paintClipVolumeCurve(juce::Graphics &g, const engine::ClipNode &clip, float left, float right,
                                              float top, float bottom) const {
    if (bottom - top < 4.f)
        return;
    const auto rate = clip.audio->mediaInfo ? clip.audio->mediaInfo->sampleRate.value_or(0) : 0;
    if (rate <= 0)
        return;
    const ClipSourceMap source(clip, view.reader().tempo(), static_cast<double>(rate), view.root.editRate());
    const auto points = volumeCurveOf(clip);
    const float unity = top + (bottom - top) * .35f;
    const auto bounds = g.getClipBounds();
    const auto [from, to] = ArrangementGeometry::visibleColumns(left, right, bounds.getX(), bounds.getRight());
    juce::Path line;
    std::optional<double> prior;
    for (int x = from; x < to; ++x) {
        const float at = static_cast<float>(x) + .5f;
        const auto frame = source.frameAt(view.geometry.tick(at));
        if (!frame) {
            prior.reset();
            continue;
        }
        const auto db = clip_volume::decibels(points, *frame);
        const float y = db >= 0. ? unity - (unity - top - 1.f) * static_cast<float>(db / clip_volume::kMaxDb)
                                 : bottom - 1.f - (bottom - 1.f - unity) * static_cast<float>(std::pow(10., db / 20.));
        const bool wrap = prior && clip.loopEnabled && (clip.audio->reverse ? *frame > *prior : *frame < *prior);
        if (!prior || wrap)
            line.startNewSubPath(at, y);
        else
            line.lineTo(at, y);
        prior = frame;
    }
    g.setColour(look::ink.withAlpha(.27f));
    g.drawHorizontalLine(juce::roundToInt(unity), left, right);
    g.setColour(look::ink.withAlpha(.8f));
    g.strokePath(line, juce::PathStrokeType(2.f));
    g.setColour(look::handleChosen);
    g.strokePath(line, juce::PathStrokeType(1.f));
    // Its points (sheet fades-3, 1): a dot on the line at each, as many as there are.
    if (const auto shown = curveView(clip, left, right, top, bottom))
        for (const auto &point : points)
            for (const float x : shown->xsOf(point.sourceFrame)) {
                const auto dot = juce::Rectangle<float>(7.f, 7.f).withCentre({x, shown->y(point.db)});
                g.setColour(look::handleChosen);
                g.fillEllipse(dot);
                g.setColour(look::ink);
                g.drawEllipse(dot, 1.f);
            }
}

// The curve as painted: the source frame under each column of the clip and the height of a level.
float ArrangementCanvas::CurveView::y(double level) const {
    if (level >= 0.)
        return unity - (unity - top - 1.f) * static_cast<float>(std::min(level, clip_volume::kMaxDb) / clip_volume::kMaxDb);
    return bottom - 1.f - (bottom - 1.f - unity) * static_cast<float>(std::pow(10., level / 20.));
}
double ArrangementCanvas::CurveView::db(float at) const {
    if (at <= unity) {
        const float span = unity - top - 1.f;
        return span > 0.f ? std::clamp(clip_volume::kMaxDb * static_cast<double>((unity - at) / span), 0., clip_volume::kMaxDb)
                          : 0.;
    }
    const float span = bottom - 1.f - unity;
    const double gain = span > 0.f ? std::clamp(static_cast<double>((bottom - 1.f - at) / span), 0., 1.) : 1.;
    return gain <= 0. ? clip_volume::kMinDb : std::max(clip_volume::kMinDb, 20. * std::log10(gain));
}
std::optional<double> ArrangementCanvas::CurveView::frameAt(float x) const {
    const double column = std::floor(static_cast<double>(x)) - from;
    if (!(column >= 0. && column < static_cast<double>(frames.size())))
        return std::nullopt;
    return frames[static_cast<std::size_t>(column)];
}
std::vector<float> ArrangementCanvas::CurveView::xsOf(double frame) const {
    // Every place the clip plays that frame: once, or once a pass of a loop.
    std::vector<float> out;
    // A point at the clip's first or last frame lies up to a column outside the columns' centres.
    for (std::size_t c = 0; c + 1 < frames.size(); ++c) {
        const auto &a = frames[c], &b = frames[c + 1];
        if (!a || !b || *a == *b || wraps[c + 1])
            continue;
        const bool opensRun = c == 0 || !frames[c - 1] || wraps[c];
        const bool closesRun = c + 2 == frames.size() || !frames[c + 2] || wraps[c + 2];
        const double t = (frame - *a) / (*b - *a);
        if ((t >= 0. && t < 1.) || (opensRun && t >= -1. && t < 0.) || (closesRun && t >= 1. && t <= 2.))
            out.push_back(static_cast<float>(from) + static_cast<float>(c) + .5f + static_cast<float>(t));
    }
    return out;
}
int ArrangementCanvas::CurveView::passAt(float x) const {
    if (wraps.empty())
        return 0;
    const double column = std::floor(static_cast<double>(x)) - from;
    const auto lastColumn = static_cast<double>(wraps.size() - 1);
    const auto at = static_cast<std::ptrdiff_t>(std::min(lastColumn, std::max(0., column)));
    return static_cast<int>(std::count(wraps.begin(), wraps.begin() + at + 1, true));
}
std::vector<float> ArrangementCanvas::CurveView::xsOfSorted(std::span<const std::uint64_t> sortedFrames) const {
    std::vector<float> out;
    for (std::size_t c = 0; c + 1 < frames.size(); ++c) {
        const auto &a = frames[c], &b = frames[c + 1];
        if (!a || !b || *a == *b || wraps[c + 1])
            continue;
        const double low = std::min(*a, *b), high = std::max(*a, *b);
        for (auto hit = std::ranges::lower_bound(sortedFrames, static_cast<std::uint64_t>(std::max(0., std::ceil(low))));
             hit != sortedFrames.end() && static_cast<double>(*hit) < high; ++hit)
            out.push_back(static_cast<float>(from) + static_cast<float>(c) + .5f +
                          static_cast<float>((static_cast<double>(*hit) - *a) / (*b - *a)));
    }
    std::ranges::sort(out);
    return out;
}
std::optional<ArrangementCanvas::CurveView> ArrangementCanvas::curveView(const engine::ClipNode &clip, float left,
                                                                         float right, float top, float bottom) const {
    if (!clip.audio || bottom - top < 4.f)
        return std::nullopt;
    const auto rate = clip.audio->mediaInfo ? clip.audio->mediaInfo->sampleRate.value_or(0) : 0;
    if (rate <= 0)
        return std::nullopt;
    const ClipSourceMap source(clip, view.reader().tempo(), static_cast<double>(rate), view.root.editRate());
    CurveView out;
    out.left = left;
    out.right = right;
    out.top = top;
    out.bottom = bottom;
    out.unity = top + (bottom - top) * .35f;
    const auto [from, to] = ArrangementGeometry::visibleColumns(left, right, 0, getWidth());
    out.from = from;
    for (int x = from; x < to; ++x) {
        const auto frame = source.frameAt(view.geometry.tick(static_cast<float>(x) + .5f));
        // A loop's wrap starts a new pass, as the painted line does.
        const auto *prior = out.frames.empty() ? nullptr : &out.frames.back();
        out.wraps.push_back(frame && prior && *prior && clip.loopEnabled &&
                            (clip.audio->reverse ? *frame > **prior : *frame < **prior));
        out.frames.push_back(frame);
    }
    return out;
}
std::span<const clip_volume::Point> ArrangementCanvas::volumeCurveOf(const engine::ClipNode &clip) const {
    if (curveDrag_ && !curveDrag_->cancelled && curveDrag_->kind == CurveDrag::Kind::Line)
        for (const auto &mate : curveDrag_->lineMates)
            if (mate.clip == clip.id)
                return mate.points;
    if (curveDrag_ && !curveDrag_->cancelled && curveDrag_->clip == clip.id)
        return curveDrag_->points;
    if (curveShapeDrag_ && !curveShapeDrag_->cancelled && curveShapeDrag_->frame.clip == clip.id)
        return curveShapeDrag_->points;
    return clip.volumeCurve ? std::span<const clip_volume::Point>(*clip.volumeCurve) : std::span<const clip_volume::Point>{};
}
std::vector<std::int64_t> ArrangementCanvas::volumeCurveLineMoveClips() const {
    std::vector<std::int64_t> out;
    if (curveDrag_ && !curveDrag_->cancelled && curveDrag_->kind == CurveDrag::Kind::Line)
        for (const auto &mate : curveDrag_->lineMates)
            out.push_back(mate.clip);
    return out;
}
std::vector<juce::Point<float>> ArrangementCanvas::volumeCurvePointsOnScreen(std::int64_t clip) const {
    std::vector<juce::Point<float>> out;
    for (const auto &b : clipBodies())
        if (b.clip->id == clip)
            if (const auto shown = curveView(*b.clip, b.left, b.right, b.top, b.bottom))
                for (const auto &point : volumeCurveOf(*b.clip))
                    for (const float x : shown->xsOf(point.sourceFrame))
                        out.emplace_back(x, shown->y(point.db));
    return out;
}
std::optional<float> ArrangementCanvas::volumeCurveLineY(std::int64_t clip, float x) const {
    for (const auto &b : clipBodies())
        if (b.clip->id == clip)
            if (const auto shown = curveView(*b.clip, b.left, b.right, b.top, b.bottom))
                if (const auto frame = shown->frameAt(x))
                    return shown->y(clip_volume::decibels(volumeCurveOf(*b.clip), *frame));
    return std::nullopt;
}
bool ArrangementCanvas::beginCurveGesture(const juce::MouseEvent &e) {
    if (e.mods.isPopupMenu() || !e.mods.isLeftButtonDown() || view.root.automationMode())
        return false;
    for (const auto &b : clipBodies()) {
        const auto &c = *b.clip;
        if (!c.audio || !clipVolumeCurveVisible(c.id) || e.position.x < b.left || e.position.x >= b.right ||
            e.position.y < b.top || e.position.y >= b.bottom || view.root.clipMediaOffline(c))
            continue;
        const auto shown = curveView(c, b.left, b.right, b.top, b.bottom);
        if (!shown)
            return false;
        const auto current = volumeCurveOf(c);
        CurveDrag drag;
        drag.clip = c.id;
        drag.before.assign(current.begin(), current.end());
        drag.points = drag.before;
        drag.fromY = e.position.y;
        // A point under the pointer: a drag moves it, a double-click removes it.
        std::optional<std::size_t> hit;
        float nearest = 6.f;
        for (std::size_t i = 0; i < drag.points.size(); ++i)
            for (const float x : shown->xsOf(drag.points[i].sourceFrame))
                if (const auto d = e.position.getDistanceFrom({x, shown->y(drag.points[i].db)}); d < nearest) {
                    nearest = d;
                    hit = i;
                }
        if (hit) {
            if (e.getNumberOfClicks() >= 2 && lastCurveAdd_ && lastCurveAdd_->clip == c.id &&
                lastCurveAdd_->sourceFrame == drag.points[*hit].sourceFrame &&
                lastCurveAdd_->txn == undoHeadTxn()) {
                // The second click of a double-click on the line, on the point its first click added:
                // the double-click leaves the line as it was, and no step of Undo.
                const auto addedTxn = lastCurveAdd_->txn;
                lastCurveAdd_.reset();
                if (view.root.settleHeldEdits() && view.root.takeBackOwnStep(addedTxn))
                    return true;
            }
            if (e.getNumberOfClicks() >= 2) {
                drag.points.erase(drag.points.begin() + static_cast<std::ptrdiff_t>(*hit));
                if (*hit > 0)
                    drag.points[*hit - 1].curveSlice.reset(); // its stretch now runs to the next point
                auto request = clip_volume::set(c.id, drag.points);
                request.label = "Delete Volume Point";
                view.root.submitEdits({std::move(request)});
                return true;
            }
            drag.index = *hit;
            curveDrag_ = std::move(drag);
            view.followPaused = true;
            repaint();
            return true;
        }
        const auto frame = shown->frameAt(e.position.x);
        if (e.mods.isCommandDown()) {
            // Ctrl/Cmd and a drag draws freehand, once the pointer has really moved; let go without
            // moving, the press was a Ctrl/Cmd+click on the clip (mouseUp).
            drag.kind = CurveDrag::Kind::Draw;
            drag.pressMods = e.mods;
            curveDrag_ = std::move(drag);
            view.followPaused = true;
            return true;
        }
        if (!frame || std::abs(e.position.y - shown->y(clip_volume::decibels(drag.points, *frame))) > 4.f)
            return false;
        if (e.mods.isAltDown()) {
            // The stretch between the two points either side of the pointer bends; outside them, none.
            const auto after = std::ranges::upper_bound(drag.points, *frame, {}, &clip_volume::Point::sourceFrame);
            if (after == drag.points.begin() || after == drag.points.end())
                return false;
            drag.kind = CurveDrag::Kind::Bend;
            drag.index = static_cast<std::size_t>(after - drag.points.begin()) - 1;
            drag.tensionFrom = drag.points[drag.index].tension;
            // Which way a larger tension moves the line under the pointer: up is louder.
            auto probe = drag.points;
            probe[drag.index].curveSlice.reset();
            const double step = drag.tensionFrom > 0. ? -.25 : .25;
            const double plain = clip_volume::decibels(probe, *frame);
            probe[drag.index].tension = drag.tensionFrom + step;
            const double bent = clip_volume::decibels(probe, *frame);
            drag.bendSign = (bent - plain) * step >= 0. ? 1. : -1.;
            curveDrag_ = std::move(drag);
            view.followPaused = true;
            return true;
        }
        // Several audio clips selected with this one (sheet fades-3, 3): a drag from the line moves the line of
        // all of them, so a press there holds every selected clip's line; a click with no drag still adds a point.
        if (const auto snapshot = view.root.current(); snapshot && view.geometry.clipSelected(c.id)) {
            const auto chosen = view.geometry.selectedClips();
            std::vector<CurveDrag::LineMate> mates;
            std::set<std::int64_t> starts;
            for (const auto &laneTrack : snapshot->tracks)
                if (laneTrack)
                    for (const auto &mateClip : laneTrack->clips) {
                        if (!mateClip || !mateClip->audio || mateClip->lengthTicks <= 0 ||
                            std::ranges::find(chosen, mateClip->id) == chosen.end())
                            continue;
                        CurveDrag::LineMate mate;
                        mate.clip = mateClip->id;
                        mate.startsAt = fadeTimelineStart(*snapshot, *mateClip);
                        if (mateClip->volumeCurve)
                            mate.before = *mateClip->volumeCurve;
                        mate.points = mate.before;
                        // A line not yet drawn starts at the clip's first frame heard.
                        const auto mateRate =
                            mateClip->audio->mediaInfo ? mateClip->audio->mediaInfo->sampleRate.value_or(0) : 0;
                        std::optional<double> firstFrame;
                        if (mateRate > 0)
                            firstFrame = ClipSourceMap(*mateClip, view.reader().tempo(), static_cast<double>(mateRate),
                                                       view.root.editRate())
                                             .frameAt(mateClip->posTicks);
                        const auto initial = firstFrame.value_or(static_cast<double>(mateClip->audio->sourceStartFrames));
                        mate.initialFrame = std::isfinite(initial) ? std::max(0., initial) : 0.;
                        starts.insert(mate.startsAt);
                        mates.push_back(std::move(mate));
                    }
            if (mates.size() >= 2) {
                drag.lineFromDb = clip_volume::decibels(drag.points, *frame);
                drag.lineFirstStart = *starts.begin();
                drag.lineLastStart = *starts.rbegin();
                drag.lineDistinctStarts = starts.size();
                // Graded: the move grows towards the end of the selection the held clip is nearer, so the line
                // under the pointer follows it most closely.
                const auto heldMate = std::ranges::find(mates, c.id, &CurveDrag::LineMate::clip);
                if (heldMate != mates.end()) {
                    const auto fromFirst = static_cast<long double>(heldMate->startsAt) - static_cast<long double>(drag.lineFirstStart);
                    const auto toLast = static_cast<long double>(drag.lineLastStart) - static_cast<long double>(heldMate->startsAt);
                    drag.lineGradeReversed = fromFirst < toLast;
                }
                drag.lineMates = std::move(mates);
            }
        }
        // A click on the line adds a point at its level, and the drag goes on with it.
        if (drag.points.empty())
            drag.points.push_back({*frame, 0.});
        else
            (void)clip_volume::subdivide(drag.points, *frame);
        const auto at = std::ranges::lower_bound(drag.points, *frame, {}, &clip_volume::Point::sourceFrame);
        drag.index = static_cast<std::size_t>(at - drag.points.begin());
        drag.added = drag.changed = at != drag.points.end() && drag.points.size() != drag.before.size();
        curveDrag_ = std::move(drag);
        view.followPaused = true;
        repaint();
        return true;
    }
    return false;
}
void ArrangementCanvas::dragCurve(const juce::MouseEvent &e) {
    auto &d = *curveDrag_;
    if (d.cancelled)
        return;
    const ClipBody *body = nullptr;
    const auto bodies = clipBodies();
    for (const auto &b : bodies)
        if (b.clip->id == d.clip)
            body = &b;
    if (body == nullptr)
        return;
    const auto shown = curveView(*body->clip, body->left, body->right, body->top, body->bottom);
    if (!shown)
        return;
    const float minX = std::max(body->left, 0.f);
    const float maxX = std::max(minX, body->right - 1.f);
    const float x = std::clamp(e.position.x, minX, maxX);
    const double db = shown->db(std::clamp(e.position.y, body->top, body->bottom));
    // Several clips held from the line: the drag moves their lines, and the point the press added goes.
    if (d.kind == CurveDrag::Kind::Point && !d.lineMates.empty() && movedPastSlop(e)) {
        d.kind = CurveDrag::Kind::Line;
        d.added = false;
    }
    switch (d.kind) {
    case CurveDrag::Kind::Line: {
        const double moveDb = db - d.lineFromDb;
        for (auto &mate : d.lineMates) {
            const auto grade = e.mods.isShiftDown()
                                   ? static_cast<double>(clip_edit::fadeGrade(mate.startsAt, d.lineFirstStart, d.lineLastStart,
                                                                              d.lineDistinctStarts, d.lineGradeReversed))
                                   : 1.;
            mate.points = clip_volume::moveLevel(mate.before, moveDb * grade, mate.initialFrame);
            if (mate.clip == d.clip)
                d.points = mate.points;
        }
        d.changed = true;
        break;
    }
    case CurveDrag::Kind::Point: {
        // A point moves only once the pointer has really moved: a click with a slip of a pixel or a held
        // press leaves it where it is, so a double-click on it is one step, the delete.
        if (!pressMoved(e) || d.index >= d.points.size())
            return;
        auto &point = d.points[d.index];
        if (const auto frame = shown->frameAt(x)) {
            // Between its neighbours: the points keep their order.
            const double low = d.index > 0 ? std::nextafter(d.points[d.index - 1].sourceFrame, HUGE_VAL) : 0.;
            const double high = d.index + 1 < d.points.size() ? std::nextafter(d.points[d.index + 1].sourceFrame, -HUGE_VAL)
                                                              : HUGE_VAL;
            if (low <= high)
                point.sourceFrame = std::clamp(*frame, low, high);
        }
        point.db = db;
        point.curveSlice.reset();
        if (d.index > 0)
            d.points[d.index - 1].curveSlice.reset();
        d.changed = true;
        break;
    }
    case CurveDrag::Kind::Bend: {
        if (!pressMoved(e))
            return;
        const double bend = (d.fromY - e.position.y) / 60.;
        auto &point = d.points[d.index];
        point.tension = std::clamp(d.tensionFrom + d.bendSign * bend, -1., 1.);
        point.curveSlice.reset();
        d.changed = true;
        break;
    }
    case CurveDrag::Kind::Draw: {
        if (!d.drawing) {
            if (!movedPastSlop(e))
                return;
            d.drawing = true;
            // The stroke starts where the press was.
            const float pressX = std::clamp(e.mouseDownPosition.x, minX, maxX);
            if (const auto pressed = shown->frameAt(pressX)) {
                d.drawn.emplace_back(*pressed, shown->db(std::clamp(e.mouseDownPosition.y, body->top, body->bottom)));
                d.drawnX = pressX;
            }
        }
        const auto frame = shown->frameAt(x);
        if (!frame)
            return;
        if (!d.drawn.empty() && d.drawn.back().first != *frame) {
            const double prevFrame = d.drawn.back().first;
            const double sweepLo = std::min(prevFrame, *frame);
            const double sweepHi = std::max(prevFrame, *frame);
            std::erase_if(d.drawn, [&](const auto &sample) {
                return (sample.first > sweepLo && sample.first < sweepHi) || sample.first == *frame;
            });
        }
        if (d.drawn.empty() || (d.drawn.back().first != *frame && std::abs(x - d.drawnX) >= 4.f)) {
            d.drawn.emplace_back(*frame, db);
            d.drawnX = x;
        } else {
            d.drawn.back() = {*frame, db};
        }
        // The stroke replaces the points under it, a point every few pixels.
        auto [low, high] = std::ranges::minmax(d.drawn | std::views::keys);
        d.points.clear();
        for (const auto &point : d.before)
            if (point.sourceFrame < low || point.sourceFrame > high)
                d.points.push_back(point);
        for (const auto &[frameDrawn, level] : d.drawn)
            if (std::ranges::find(d.points, frameDrawn, &clip_volume::Point::sourceFrame) == d.points.end())
                d.points.push_back({frameDrawn, level});
        std::ranges::sort(d.points, {}, &clip_volume::Point::sourceFrame);
        for (auto &point : d.points)
            if (point.sourceFrame >= low && point.sourceFrame <= high)
                point.curveSlice.reset();
        if (const auto before = std::ranges::lower_bound(d.points, low, {}, &clip_volume::Point::sourceFrame);
            before != d.points.begin())
            before[-1].curveSlice.reset();
        d.changed = true;
        break;
    }
    }
    repaint();
}
void ArrangementCanvas::endCurveGesture() {
    auto d = std::exchange(curveDrag_, std::nullopt);
    lastCurveAdd_.reset();
    repaint();
    if (!d || d->cancelled || !d->changed)
        return;
    using Kind = CurveDrag::Kind;
    if (d->kind == Kind::Line) {
        // Every line it moved, one batch: one step of Undo.
        std::vector<OpRequest> requests;
        for (const auto &mate : d->lineMates)
            if (mate.points != mate.before) {
                auto request = clip_volume::set(mate.clip, mate.points);
                request.label = "Move Volume Curve";
                requests.push_back(std::move(request));
            }
        if (!requests.empty())
            view.root.submitEdits(std::move(requests));
        return;
    }
    if (d->points == d->before)
        return;
    auto request = clip_volume::set(d->clip, d->points);
    const bool added = d->kind == Kind::Point && d->added;
    request.label = d->kind == Kind::Bend   ? "Bend Volume Curve"
                    : d->kind == Kind::Draw ? "Draw Volume Curve"
                    : d->added              ? "Add Volume Point"
                                            : "Move Volume Point";
    if (view.root.submitEdits({std::move(request)}) && added && d->index < d->points.size())
        if (const auto txn = undoHeadTxn(); txn != 0)
            lastCurveAdd_ = CurveAdd{d->clip, d->points[d->index].sourceFrame, txn};
}
std::int64_t ArrangementCanvas::undoHeadTxn() const {
    try {
        const auto step = History(view.root.editStore()).nextUndo();
        return step ? step->txnId : 0;
    } catch (const std::exception &) {
        return 0;
    }
}

// Shaping part of the curve (sheet fades-3, 2; ADR-0273 d9): Cubase's gestures, set out as the Arrangement's
// automation transform sets out its own, with the sheet's handles.
namespace {
constexpr float kCurveShapeHandleRadius = 6.f;
constexpr float kCurveShapeHandleHit = 7.f;
constexpr float kCurveShapeMinWidth = 24.f;
constexpr float kCurveShapeMargin = 8.f; // the box stands a little outside the first and last points picked
constexpr float kCurveShapeMinBox = 8.f;
constexpr float kCurveShapeFineScale = .1f;
constexpr double kCurveRangeRampSeconds = .01; // the short ramp at each side of a stretch of time

double clampCurveDb(double level) { return std::clamp(level, clip_volume::kMinDb, clip_volume::kMaxDb); }

// After levels change at the same frames: a stretch whose two ends moved by the same amount keeps the cut
// shape it carries; any other loses it, since the op wants a cut to meet its ends.
void keepCurveSlices(const clip_volume::Envelope &unshaped, clip_volume::Envelope &shaped) {
    for (std::size_t i = 0; i + 1 < shaped.size() && i + 1 < unshaped.size(); ++i) {
        auto &cut = shaped[i].curveSlice;
        if (!cut)
            continue;
        const double moveHere = shaped[i].db - unshaped[i].db, moveNext = shaped[i + 1].db - unshaped[i + 1].db;
        if (moveHere == 0. && moveNext == 0.)
            continue;
        if (std::abs(moveHere - moveNext) < 1e-12) {
            cut->sourceFirst += moveHere;
            cut->sourceLast += moveHere;
            if (cut->sourceFirst >= clip_volume::kMinDb && cut->sourceFirst <= clip_volume::kMaxDb &&
                cut->sourceLast >= clip_volume::kMinDb && cut->sourceLast <= clip_volume::kMaxDb)
                continue;
        }
        cut.reset();
    }
}

void ensureCurveKnot(clip_volume::Envelope &curvePoints, double at) {
    if (std::ranges::find(curvePoints, at, &clip_volume::Point::sourceFrame) != curvePoints.end() ||
        clip_volume::subdivide(curvePoints, at))
        return;
    // Refused where a cut would not fall inside its stretch: a plain knot at the line's level.
    const auto level = clip_volume::decibels(curvePoints, at);
    const auto place = std::ranges::lower_bound(curvePoints, at, {}, &clip_volume::Point::sourceFrame);
    if (place != curvePoints.begin())
        std::prev(place)->curveSlice.reset();
    curvePoints.insert(place, clip_volume::Point{at, level});
}

// A stretch of time raised or lowered: its points move by the same amount, with a straight ramp at each side.
clip_volume::Envelope raiseCurveRange(const clip_volume::Envelope &unshaped, double low, double high, double ramp,
                                      double delta) {
    auto knotted = unshaped;
    const double outerLow = std::max(0., low - ramp), outerHigh = high + ramp;
    if (knotted.empty())
        knotted.push_back(clip_volume::Point{outerLow, 0.});
    for (const double at : {outerLow, low, high, outerHigh})
        ensureCurveKnot(knotted, at);
    std::erase_if(knotted, [&](const clip_volume::Point &p) {
        return (p.sourceFrame > outerLow && p.sourceFrame < low) || (p.sourceFrame > high && p.sourceFrame < outerHigh);
    });
    for (auto &p : knotted)
        if ((p.sourceFrame == outerLow && outerLow < low) || p.sourceFrame == high) {
            p.tension = 0.;
            p.curveSlice.reset();
        }
    auto raised = knotted;
    for (auto &p : raised)
        if (p.sourceFrame >= low && p.sourceFrame <= high)
            p.db = clampCurveDb(p.db + delta);
    keepCurveSlices(knotted, raised);
    return raised;
}
} // namespace

std::optional<ArrangementCanvas::CurveShapeFrame> ArrangementCanvas::curveShapeFrame() const {
    if (view.root.automationMode())
        return std::nullopt;
    const auto bodies = clipBodies();
    const auto usable = [&](const ClipBody &b) {
        return b.clip->audio && clipVolumeCurveVisible(b.clip->id) && !view.root.clipMediaOffline(*b.clip) &&
               b.bottom - b.top >= 16.f;
    };
    const auto boxed = [](const ClipBody &b, float x0, float x1) {
        const float inset = std::min(6.f, (b.bottom - b.top) / 8.f);
        return juce::Rectangle<float>::leftTopRightBottom(x0, b.top + inset, x1, b.bottom - inset);
    };
    if (curvePick_) {
        for (const auto &b : bodies) {
            if (b.clip->id != curvePick_->clip || !usable(b))
                continue;
            const auto shown = curveView(*b.clip, b.left, b.right, b.top, b.bottom);
            if (!shown)
                return std::nullopt;
            const auto curvePoints = volumeCurveOf(*b.clip);
            // While a handle is dragged the points picked are where the drag has put them (Stretch in time
            // moves them), so the box follows them for the whole drag.
            std::vector<double> pickedFrames;
            if (curveShapeDrag_ && curveShapeDrag_->frame.clip == curvePick_->clip && !curveShapeDrag_->frame.range &&
                !curveShapeDrag_->pickedAfter.empty()) {
                pickedFrames = curveShapeDrag_->pickedAfter;
                std::ranges::sort(pickedFrames);
            } else {
                pickedFrames = curvePick_->frames;
            }
            const int pass = shown->passAt(static_cast<float>(view.geometry.x(curvePick_->passTick)));
            CurveShapeFrame frame;
            frame.clip = b.clip->id;
            float lowX = std::numeric_limits<float>::max(), highX = std::numeric_limits<float>::lowest();
            for (std::size_t i = 0; i < curvePoints.size(); ++i) {
                if (!std::ranges::binary_search(pickedFrames, curvePoints[i].sourceFrame))
                    continue;
                std::optional<float> drawnAt;
                for (const float x : shown->xsOf(curvePoints[i].sourceFrame))
                    if (shown->passAt(x) == pass && x >= b.left - 1.f && x <= b.right + 1.f) {
                        drawnAt = x;
                        break;
                    }
                if (!drawnAt)
                    return std::nullopt; // the points picked are not all on screen in that pass
                frame.picked.push_back(i);
                if (*drawnAt < lowX) {
                    lowX = *drawnAt;
                    frame.frameLeft = curvePoints[i].sourceFrame;
                }
                if (*drawnAt > highX) {
                    highX = *drawnAt;
                    frame.frameRight = curvePoints[i].sourceFrame;
                }
            }
            if (frame.picked.empty() || frame.picked.size() != pickedFrames.size())
                return std::nullopt;
            frame.spanLeft = lowX;
            frame.spanRight = highX;
            const float grow = std::max(kCurveShapeMargin, (kCurveShapeMinWidth - (highX - lowX)) / 2.f);
            frame.box = boxed(b, lowX - grow, highX + grow);
            return frame;
        }
        return std::nullopt;
    }
    // A stretch of time: the time selection on one track, across one clip whose curve is shown.
    const auto &sel = view.geometry.selection;
    if (!sel.marked || sel.start == sel.end || sel.clip != 0 || !sel.pickedClips.empty() || !sel.picked.empty() ||
        (sel.toTrack != 0 && sel.toTrack != sel.track))
        return std::nullopt;
    const auto [begin, end] = std::minmax(sel.start, sel.end);
    std::optional<CurveShapeFrame> found;
    for (const auto &b : bodies) {
        if (b.track->id != sel.track || !usable(b))
            continue;
        const auto &c = *b.clip;
        const auto low = std::max(begin, c.posTicks), high = std::min(end, c.posTicks + c.lengthTicks);
        if (low >= high)
            continue;
        if (found)
            return std::nullopt; // across two clips: no one stretch
        const auto rate = c.audio->mediaInfo ? c.audio->mediaInfo->sampleRate.value_or(0) : 0;
        if (rate <= 0)
            return std::nullopt;
        const ClipSourceMap source(c, view.reader().tempo(), static_cast<double>(rate), view.root.editRate());
        const auto across = source.framesAcross(low, high);
        if (across.repeats || !(across.first.to > across.first.from))
            return std::nullopt;
        const auto &geo = view.geometry;
        const float x0 = std::max(b.left, static_cast<float>(geo.x(low)));
        const float x1 = std::min(b.right, static_cast<float>(geo.x(high)));
        if (x1 - x0 < 2.f)
            return std::nullopt;
        CurveShapeFrame frame;
        frame.clip = c.id;
        frame.range = true;
        frame.spanLeft = x0;
        frame.spanRight = x1;
        frame.frameLeft = across.first.from;
        frame.frameRight = across.first.to;
        frame.box = boxed(b, x0, x1);
        found = std::move(frame);
    }
    return found;
}

std::optional<juce::Point<float>> ArrangementCanvas::curveShapeHandlePoint(const CurveShapeFrame &frame,
                                                                           VolumeCurveHandle handle) const {
    using Handle = VolumeCurveHandle;
    const auto &box = frame.box;
    if (frame.range)
        return handle == Handle::RangeLevel ? std::optional{juce::Point<float>{box.getCentreX(), box.getY()}}
                                            : std::nullopt;
    switch (handle) {
    case Handle::TiltLeft:
        return box.getTopLeft();
    case Handle::MoveAll:
        return juce::Point<float>{box.getX() + box.getWidth() * .25f, box.getY()};
    case Handle::Scale:
        return juce::Point<float>{box.getCentreX(), box.getY()};
    case Handle::TiltRight:
        return box.getTopRight();
    case Handle::ScaleMiddle:
        return juce::Point<float>{box.getRight(), box.getCentreY()};
    case Handle::StretchTime:
        return juce::Point<float>{box.getCentreX(), box.getBottom()};
    case Handle::RangeLevel:
        break;
    }
    return std::nullopt;
}

std::optional<ArrangementCanvas::VolumeCurveHandle> ArrangementCanvas::curveShapeHandleAt(const CurveShapeFrame &frame,
                                                                                         juce::Point<float> at) const {
    std::optional<VolumeCurveHandle> nearest;
    float within = kCurveShapeHandleHit;
    for (int h = 0; h <= static_cast<int>(VolumeCurveHandle::RangeLevel); ++h) {
        const auto handle = static_cast<VolumeCurveHandle>(h);
        if (const auto point = curveShapeHandlePoint(frame, handle))
            if (const auto distance = point->getDistanceFrom(at); distance <= within) {
                within = distance;
                nearest = handle;
            }
    }
    return nearest;
}

std::optional<juce::Rectangle<float>> ArrangementCanvas::volumeCurveShapingBox() const {
    const auto frame = curveShapeFrame();
    return frame ? std::optional{frame->box} : std::nullopt;
}

std::optional<juce::Point<float>> ArrangementCanvas::volumeCurveHandlePoint(VolumeCurveHandle handle) const {
    const auto frame = curveShapeFrame();
    return frame ? curveShapeHandlePoint(*frame, handle) : std::nullopt;
}

clip_volume::Envelope ArrangementCanvas::shapedVolumeCurve(const CurveShapeDrag &drag,
                                                           std::vector<double> &pickedAfter) const {
    using Handle = VolumeCurveHandle;
    const auto &unshaped = drag.before;
    const auto &frame = drag.frame;
    const float rise = drag.distance.y;
    // The level a point at this level is dragged to: the pointer's travel on the curve's own scale.
    const auto follow = [&](double level) {
        return rise == 0.f ? level : drag.shown.db(drag.shown.y(level) + rise);
    };
    pickedAfter.clear();
    if (frame.range) {
        if (drag.handle != Handle::RangeLevel || !(drag.sampleRate > 0.))
            return unshaped;
        const double low = std::min(frame.frameLeft, frame.frameRight), high = std::max(frame.frameLeft, frame.frameRight);
        const double reference = clip_volume::decibels(unshaped, (low + high) / 2.);
        const double delta = follow(reference) - reference;
        return delta == 0. ? unshaped
                           : raiseCurveRange(unshaped, low, high, kCurveRangeRampSeconds * drag.sampleRate, delta);
    }
    if (frame.picked.empty() || frame.picked.back() >= unshaped.size())
        return unshaped;
    double quietest = clip_volume::kMaxDb, loudest = clip_volume::kMinDb, sum = 0., leftLevel = 0., rightLevel = 0.;
    for (const auto i : frame.picked) {
        const auto &p = unshaped[i];
        pickedAfter.push_back(p.sourceFrame);
        quietest = std::min(quietest, p.db);
        loudest = std::max(loudest, p.db);
        sum += p.db;
        if (p.sourceFrame == frame.frameLeft)
            leftLevel = p.db;
        if (p.sourceFrame == frame.frameRight)
            rightLevel = p.db;
    }
    // A handle dragged back to where it was pressed gives the curve as it was, bit for bit: a factor of one still
    // rounds (anchor + (level - anchor) * 1 is not always the level), and a drag that changes nothing writes nothing.
    if (drag.handle == Handle::StretchTime ? drag.distance.x == 0.f : rise == 0.f)
        return unshaped;
    const double mean = sum / static_cast<double>(frame.picked.size());
    const double width = frame.frameRight - frame.frameLeft; // negative where the clip plays its audio reversed
    const auto along = [&](double at) { return width == 0. ? .5 : std::clamp((at - frame.frameLeft) / width, 0., 1.); };
    // Up spreads, down squeezes: half the box's height doubles the distances, or takes them all away.
    const double contrast =
        std::max(0., 1. - 2. * static_cast<double>(rise) / std::max(1., static_cast<double>(frame.box.getHeight())));
    auto shaped = unshaped;
    switch (drag.handle) {
    case Handle::MoveAll: {
        const double delta = follow(loudest) - loudest;
        for (const auto i : frame.picked)
            shaped[i].db = clampCurveDb(unshaped[i].db + delta);
        break;
    }
    case Handle::Scale:
        // Around the quietest point picked: the louder a point, the more it moves.
        if (loudest - quietest > 1e-9) {
            const double factor = std::max(0., (follow(loudest) - quietest) / (loudest - quietest));
            for (const auto i : frame.picked)
                shaped[i].db = clampCurveDb(quietest + (unshaped[i].db - quietest) * factor);
        }
        break;
    case Handle::TiltLeft:
    case Handle::TiltRight: {
        const bool leftSide = drag.handle == Handle::TiltLeft;
        const double reference = leftSide ? leftLevel : rightLevel;
        const double delta = follow(reference) - reference;
        for (const auto i : frame.picked) {
            const double t = along(unshaped[i].sourceFrame);
            const double weight = width == 0. ? 1. : leftSide ? 1. - t : t;
            if (weight == 0.)
                continue; // the end held stays exactly where it is
            shaped[i].db = clampCurveDb(drag.sideOnly ? mean + (unshaped[i].db - mean) * (1. + (contrast - 1.) * weight)
                                                      : unshaped[i].db + delta * weight);
        }
        break;
    }
    case Handle::ScaleMiddle:
        for (const auto i : frame.picked)
            shaped[i].db = clampCurveDb(mean + (unshaped[i].db - mean) * contrast);
        break;
    case Handle::StretchTime: {
        // The same shape over a longer or shorter stretch: the first point picked stays, every point up to the
        // last moves in proportion, and what a longer stretch now covers is overwritten, as automation's is.
        const float spanWidth = frame.spanRight - frame.spanLeft;
        if (width == 0. || spanWidth < 1.f)
            return unshaped;
        // The handle at the bottom's middle stays under the pointer: the far end moves twice as far.
        double scale =
            std::max(.02, static_cast<double>(spanWidth + 2.f * drag.distance.x) / static_cast<double>(spanWidth));
        if (width < 0.)
            scale = std::min(scale, frame.frameLeft / -width); // no frame before the file's start
        const double span = std::abs(width), reach = span * scale;
        clip_volume::Envelope stretched;
        bool skipped = false;
        for (const auto &p : unshaped) {
            const double offset = p.sourceFrame - frame.frameLeft;
            const double ahead = width > 0. ? offset : -offset;
            auto moved = p;
            if (ahead >= 0. && ahead <= span) {
                moved.sourceFrame = frame.frameLeft + offset * scale;
            } else if (ahead > span && ahead <= reach) {
                skipped = true;
                continue;
            }
            if (std::exchange(skipped, false) && !stretched.empty())
                stretched.back().curveSlice.reset(); // its stretch now runs to another point
            stretched.push_back(moved);
        }
        if (!stretched.empty())
            stretched.back().curveSlice.reset();
        for (std::size_t i = 1; i < stretched.size(); ++i)
            if (!(stretched[i].sourceFrame > stretched[i - 1].sourceFrame))
                return unshaped;
        for (auto &at : pickedAfter)
            at = frame.frameLeft + (at - frame.frameLeft) * scale;
        return stretched;
    }
    case Handle::RangeLevel:
        break;
    }
    keepCurveSlices(unshaped, shaped);
    return shaped;
}

bool ArrangementCanvas::beginCurveShaping(const juce::MouseEvent &e) {
    if (e.mods.isPopupMenu() || !e.mods.isLeftButtonDown() || view.root.automationMode())
        return false;
    const auto frame = curveShapeFrame();
    const auto handle = frame ? curveShapeHandleAt(*frame, e.position) : std::nullopt;
    if (!handle)
        return false;
    for (const auto &b : clipBodies()) {
        if (b.clip->id != frame->clip)
            continue;
        auto shown = curveView(*b.clip, b.left, b.right, b.top, b.bottom);
        if (!shown || !b.clip->audio->mediaInfo)
            return false;
        CurveShapeDrag drag;
        drag.frame = *frame;
        drag.handle = *handle;
        drag.shown = std::move(*shown);
        const auto current = volumeCurveOf(*b.clip);
        drag.before.assign(current.begin(), current.end());
        drag.points = drag.before;
        drag.lastPosition = e.position;
        drag.sampleRate = static_cast<double>(b.clip->audio->mediaInfo->sampleRate.value_or(0));
        drag.generation = view.root.committedGeneration();
        curveShapeDrag_ = std::move(drag);
        view.followPaused = true;
        repaint();
        return true;
    }
    return false;
}

void ArrangementCanvas::dragCurveShaping(const juce::MouseEvent &e) {
    auto &drag = *curveShapeDrag_;
    if (drag.cancelled || drag.generation != view.root.committedGeneration())
        return;
    if (!drag.pastSlop) {
        if (!movedPastSlop(e))
            return;
        drag.pastSlop = true;
    }
    const auto motion = e.position - drag.lastPosition;
    drag.lastPosition = e.position;
    const bool sideways = drag.handle == VolumeCurveHandle::StretchTime;
    // Shift: finer, as on the automation transform's handles.
    drag.distance += motion * (!sideways && e.mods.isShiftDown() ? kCurveShapeFineScale : 1.f);
    // Back where it was pressed: exactly no distance, whatever the sum of the steps there rounded to.
    for (float *axis : {&drag.distance.x, &drag.distance.y})
        if (std::abs(*axis) < 1e-3f)
            *axis = 0.f;
    drag.sideOnly = e.mods.isAltDown() &&
                    (drag.handle == VolumeCurveHandle::TiltLeft || drag.handle == VolumeCurveHandle::TiltRight);
    std::vector<double> after;
    drag.points = shapedVolumeCurve(drag, after);
    drag.pickedAfter = std::move(after);
    repaint();
}

void ArrangementCanvas::endCurveShaping() {
    auto drag = std::exchange(curveShapeDrag_, std::nullopt);
    repaint();
    if (!drag || drag->cancelled || drag->generation != view.root.committedGeneration() || drag->points == drag->before)
        return;
    using Handle = VolumeCurveHandle;
    const bool up = drag->distance.y < 0.f;
    const char *label = "Move Volume Points";
    switch (drag->handle) {
    case Handle::MoveAll:
        break;
    case Handle::Scale:
        label = "Scale Volume Points";
        break;
    case Handle::TiltLeft:
    case Handle::TiltRight:
        label = !drag->sideOnly ? "Tilt Volume Points" : up ? "Spread Volume Points" : "Squeeze Volume Points";
        break;
    case Handle::ScaleMiddle:
        label = "Scale Volume Points Around the Middle";
        break;
    case Handle::StretchTime:
        label = "Stretch Volume Points";
        break;
    case Handle::RangeLevel:
        label = up ? "Raise Volume Range" : "Lower Volume Range";
        break;
    }
    auto request = clip_volume::set(drag->frame.clip, drag->points);
    request.label = label;
    if (view.root.submitEdits({std::move(request)}) && curvePick_ && !drag->frame.range && !drag->pickedAfter.empty()) {
        std::ranges::sort(drag->pickedAfter);
        curvePick_->frames = std::move(drag->pickedAfter); // the points stay picked where the drag left them
    }
}

void ArrangementCanvas::beginCurveBox(const juce::MouseEvent &e) {
    curveBoxDrag_.reset();
    if (view.root.automationMode() || !e.mods.isLeftButtonDown() || e.mods.isPopupMenu() || e.mods.isCommandDown() ||
        e.mods.isAltDown() || e.mods.isCtrlDown())
        return;
    for (const auto &b : clipBodies())
        if (b.clip->audio && clipVolumeCurveVisible(b.clip->id) && e.position.x >= b.left && e.position.x < b.right &&
            e.position.y >= b.top && e.position.y < b.bottom && !view.root.clipMediaOffline(*b.clip)) {
            curveBoxDrag_ = CurveBoxDrag{b.clip->id, e.position, e.position, e.mods.isShiftDown()};
            return;
        }
}

void ArrangementCanvas::finishCurveBox(const juce::MouseEvent &e) {
    const auto boxDrag = std::exchange(curveBoxDrag_, std::nullopt);
    repaint();
    // A press that never moved past the shared drag threshold is a click, not a box (a held press is no drag).
    if (!boxDrag || boxDrag->extending || boxDrag->strayedOffClip || e.mods.isShiftDown() || !pressMoved(e))
        return;
    // A drag that reached other tracks is the ordinary time selection across them, never a box.
    if (const auto &drawnSelection = view.geometry.selection;
        drawnSelection.toTrack != 0 && drawnSelection.toTrack != drawnSelection.track)
        return;
    for (const auto &b : clipBodies()) {
        if (b.clip->id != boxDrag->clip)
            continue;
        const auto shown = curveView(*b.clip, b.left, b.right, b.top, b.bottom);
        if (!shown)
            return;
        const auto area = juce::Rectangle<float>(boxDrag->from, e.position)
                              .getIntersection(juce::Rectangle<float>::leftTopRightBottom(b.left, b.top, b.right, b.bottom));
        if (area.getHeight() < kCurveShapeMinBox || area.getWidth() < 2.f)
            return;
        const int pass = shown->passAt(area.getX());
        std::vector<double> chosen;
        for (const auto &point : volumeCurveOf(*b.clip))
            for (const float x : shown->xsOf(point.sourceFrame)) {
                const float y = shown->y(point.db);
                if (x >= area.getX() && x <= area.getRight() && y >= area.getY() && y <= area.getBottom() &&
                    shown->passAt(x) == pass) {
                    chosen.push_back(point.sourceFrame);
                    break;
                }
            }
        if (chosen.empty())
            return; // no point in the box: the drag made a stretch of time
        curvePick_ = CurvePick{b.clip->id, view.geometry.tick(static_cast<double>(area.getX())), std::move(chosen)};
        // The box picked points, not time: the time selection the drag made goes back to the press.
        auto &sel = view.geometry.selection;
        sel.end = sel.start;
        sel.toTrack = 0;
        return;
    }
}

void ArrangementCanvas::snapSelectionToHits(const juce::MouseEvent &e) {
    // ADR-0273 d9: with Shift held the selection runs from one detected hit to the next, the hits the Sample
    // Editor shows (its onset map, built for the audio on first asking).
    if (!curveBoxDrag_ || view.waveforms == nullptr)
        return;
    const auto &boxDrag = *curveBoxDrag_;
    for (const auto &b : clipBodies()) {
        if (b.clip->id != boxDrag.clip)
            continue;
        const auto &c = *b.clip;
        const auto hits = view.waveforms->transients(*c.audio);
        const auto shown = curveView(c, b.left, b.right, b.top, b.bottom);
        if (!hits || hits->empty() || !shown)
            return;
        auto xs = shown->xsOfSorted(*hits);
        std::erase_if(xs, [&](float x) { return x < b.left || x > b.right; });
        auto &geo = view.geometry;
        auto &sel = geo.selection;
        const std::int64_t clipStart = c.posTicks, clipEnd = c.posTicks + c.lengthTicks;
        const auto tickOf = [&](std::optional<float> x, std::int64_t otherwise) {
            return x ? std::clamp(geo.tick(static_cast<double>(*x)), clipStart, clipEnd) : otherwise;
        };
        const float anchor = boxDrag.extending ? static_cast<float>(geo.x(sel.start)) : boxDrag.from.x;
        const float pointer = e.position.x;
        std::optional<float> fromHit, toHit;
        if (pointer >= anchor) {
            if (const auto it = std::ranges::upper_bound(xs, anchor); it != xs.begin())
                fromHit = *std::prev(it);
            const float after = fromHit.value_or(b.left);
            for (const float x : xs)
                if (x > after && x >= pointer) {
                    toHit = x;
                    break;
                }
            if (!boxDrag.extending)
                sel.start = tickOf(fromHit, clipStart);
            sel.end = tickOf(toHit, clipEnd);
        } else {
            if (const auto it = std::ranges::lower_bound(xs, anchor); it != xs.end())
                fromHit = *it;
            const float ahead = fromHit.value_or(b.right);
            for (auto it = xs.rbegin(); it != xs.rend(); ++it)
                if (*it < ahead && *it <= pointer) {
                    toHit = *it;
                    break;
                }
            if (!boxDrag.extending)
                sel.start = tickOf(fromHit, clipEnd);
            sel.end = tickOf(toHit, clipStart);
        }
        sel.toTrack = 0;
        return;
    }
}

void ArrangementCanvas::paintCurveShaping(juce::Graphics &g, const engine::ClipNode &clip, float left, float right,
                                          float top, float bottom) const {
    const auto white = look::textBright;
    const auto body = juce::Rectangle<float>::leftTopRightBottom(left, top, right, bottom);
    // The drag box over points, as the sheet draws the box: a faint fill inside a white line.
    if (curveBoxDrag_ && curveBoxDrag_->clip == clip.id && !curveBoxDrag_->extending &&
        !curveBoxDrag_->strayedOffClip && curveBoxDrag_->from.getDistanceFrom(curveBoxDrag_->to) >= 4.f) {
        const auto &boxDrag = *curveBoxDrag_;
        const auto area = juce::Rectangle<float>(boxDrag.from, boxDrag.to).getIntersection(body);
        if (area.getHeight() >= kCurveShapeMinBox) {
            g.setColour(white.withAlpha(.06f));
            g.fillRect(area);
            g.setColour(white);
            g.drawRect(area, 1.f);
        }
    }
    if (curvePick_ ? curvePick_->clip != clip.id : view.geometry.selection.start == view.geometry.selection.end)
        return;
    const auto frame = curveShapeFrame();
    if (!frame || frame->clip != clip.id)
        return;
    if (!frame->range) {
        g.setColour(white.withAlpha(.06f));
        g.fillRect(frame->box);
        g.setColour(white);
        g.drawRect(frame->box, 1.2f);
    }
    if (curveShapeDrag_)
        return; // while a handle is dragged, the line and the sound show what it does
    for (int h = 0; h <= static_cast<int>(VolumeCurveHandle::RangeLevel); ++h) {
        const auto handle = static_cast<VolumeCurveHandle>(h);
        if (const auto point = curveShapeHandlePoint(*frame, handle)) {
            const auto dot =
                juce::Rectangle<float>(2.f * kCurveShapeHandleRadius, 2.f * kCurveShapeHandleRadius).withCentre(*point);
            g.setColour(curveShapeHover_ == handle ? look::handleChosen : white);
            g.fillEllipse(dot);
            g.setColour(look::ink);
            g.drawEllipse(dot, 1.5f);
        }
    }
}

void ArrangementCanvas::paintWaveform(juce::Graphics &g, const engine::ClipNode &clip, bool muted, std::int64_t pos, float left,
                                      float right, float top, float bottom, std::optional<juce::Colour> selectorInk) const {
    // Live's audio clip (manual 6.1, chapter 9): its waveform across the body, each channel in a
    // band of its own, inside the clip's source window only. The colour is ADI's until measured.
    if (!clip.audio || bottom - top < 4.f || right <= left)
        return;
    const auto peaks = view.waveforms != nullptr ? view.waveforms->peaks(*clip.audio) : nullptr;
    const auto *finest = peaks ? &peaks->finest() : nullptr;
    if (!clip.loopEnabled && (!finest || finest->channels == 0))
        return;
    const auto rate = finest ? static_cast<double>(finest->sampleRate)
                             : clip.audio->mediaInfo ? static_cast<double>(clip.audio->mediaInfo->sampleRate.value_or(0)) : 0.;
    if (!(rate > 0.))
        return;
    const auto *snapshot = view.reader().get();
    const auto tickAt = [&](double x) {
        if (!selectorInk)
            return view.geometry.tick(x);
        const double fraction = (x - static_cast<double>(left)) / static_cast<double>(right - left);
        return pos + static_cast<std::int64_t>(fraction * static_cast<double>(clip.lengthTicks));
    };
    auto moved = clip;
    moved.posTicks = pos; // drawn where a drag would put it
    const ClipSourceMap source(moved, snapshot != nullptr ? snapshot->tempo.get() : nullptr, rate, view.root.editRate());
    const float zoom = selectorInk ? 1.f : view.waveformZoomScale();
    const auto gain = std::abs(clip.gainDb) <= 120.f ? std::pow(10.f, clip.gainDb / 20.f) * zoom : 0.f;
    const auto waveColour = selectorInk.value_or(look::ink.withAlpha(muted ? 0.4f : 0.85f));
    g.setColour(waveColour);
    const int limit = selectorInk ? static_cast<int>(right) : getWidth();
    const auto [from, to] = ArrangementGeometry::visibleColumns(left, right, 0, limit);
    const auto curve = volumeCurveOf(clip); // a gesture's points while one is in hand: the sound as it will be
    if (!clip.loopEnabled && curve.empty()) {
        paintPeakColumns(g, *peaks, from, to, top, bottom, finest->channels, {},
                         [&](int x) { return source.frameAt(tickAt(static_cast<double>(x))); }, static_cast<double>(finest->frames), gain);
        return;
    }
    const auto channels = finest ? finest->channels : 0;
    const float band = channels > 0 ? (bottom - top) / static_cast<float>(channels) : 0.f;
    for (int x = from; x < to; ++x) {
        const double rightEdge = std::min(static_cast<double>(x + 1), static_cast<double>(right));
        const auto column = source.framesAcross(tickAt(static_cast<double>(x)), tickAt(rightEdge));
        // Peak bins summarize samples. Bound their scaled extrema by the envelope across
        // this source interval. Scale each side of a loop wrap before merging its peaks.
        const auto firstGain = clipVolumeGainRange(curve, column.first);
        const auto secondGain = column.repeats ? clipVolumeGainRange(curve, column.second) : ClipVolumeGainRange{};
        for (std::uint32_t ch = 0; ch < channels; ++ch) {
            auto span = peakSpan(*peaks, column.first.from, column.first.to, ch);
            if (span)
                *span = firstGain.scale(*span);
            if (column.repeats)
                if (auto wrapped = peakSpan(*peaks, column.second.from, column.second.to, ch)) {
                    *wrapped = secondGain.scale(*wrapped);
                    if (span)
                        mergePeakBins(*span, *wrapped);
                    else
                        span = wrapped;
                }
            if (span)
                paintPeakColumn(g, x, ch, top, band, *span, gain);
        }
        // At overview scales several short repeats can share one pixel and one boundary mark.
        if (!selectorInk && column.repeats && x + 1 < to) {
            paintLoopTurn(g, x + 1, top, bottom, muted);
            g.setColour(waveColour);
        }
    }
}
void ArrangementCanvas::paintLiveMidiTake(juce::Graphics &g, const LiveMidiTake &take, const engine::TrackNode &track,
                                         std::size_t trackNumber, int y, int height) const {
    const auto &geo = view.geometry;
    const double x0 = geo.x(take.start), x1 = geo.x(take.end);
    if (take.end <= take.start || x1 < 0 || x0 > getWidth())
        return;
    const float left = static_cast<float>(std::max(-1., x0));
    const float right = static_cast<float>(std::min(x1, static_cast<double>(getWidth() + 1)));
    const float top = static_cast<float>(y + 1), width = std::max(1.f, right - left);
    g.setColour(look::record);
    g.fillRect(left, top, width, static_cast<float>(height - 4));
    g.setColour(look::record.darker(0.3f));
    g.fillRect(left, top, width, static_cast<float>(kClipBarHeight));
    if (right - left > 6.f) {
        g.setColour(look::ink);
        g.setFont(look::font(look::fontSmall));
        g.drawText(juce::String::fromUTF8(displayName(track.name, trackNumber).c_str()),
                   juce::Rectangle<float>(left + 3.f, top, right - left - 5.f, static_cast<float>(kClipBarHeight)),
                   juce::Justification::centredLeft, false);
    }
    const float noteTop = top + static_cast<float>(kClipBarHeight);
    const float noteHeight = static_cast<float>(y + height - 3) - noteTop;
    if (!take.notes.empty() && right > left && noteHeight >= 4.f) {
        const auto [low, high] = std::minmax_element(take.notes.begin(), take.notes.end(),
                                                    [](const LiveMidiNote &a, const LiveMidiNote &b) {
                                                        return a.key < b.key;
                                                    });
        const int range = high->key - low->key + 1;
        const int keys = std::max(12, range), lowest = low->key - (keys - range) / 2;
        const float inner = noteHeight - 2.f;
        const float pitch = inner / static_cast<float>(keys);
        const float thick = std::clamp(pitch - (pitch >= 3.f ? 1.f : 0.f), 1.f, 4.f);
        g.setColour(look::ink.withAlpha(0.9f));
        for (const auto &note : take.notes) {
            const float start = std::max(left, static_cast<float>(geo.x(note.start)));
            const float end = std::min(right, static_cast<float>(geo.x(note.end)));
            if (end <= start)
                continue;
            const float noteY = noteTop + 1.f + inner - (static_cast<float>(note.key - lowest) + 1.f) * pitch +
                                (pitch - thick) * .5f;
            g.fillRect(start, noteY, std::min(std::max(1.f, end - start), right - start), thick);
        }
    }
    g.setColour(look::record.darker(0.5f));
    g.drawRect(left, top, width, static_cast<float>(height - 4), 1.f);
}
void ArrangementCanvas::paintNotes(juce::Graphics &g, const engine::ClipNode &clip, bool muted, std::int64_t pos,
                                   std::int64_t clipEnd, float left, float right, float top, float bottom) const {
    if (bottom <= top || right <= left || !clip.midiPreview)
        return;
    const auto &held = *clip.midiPreview;
    const auto &geo = view.geometry;
    const auto visibleStart = std::max(pos, geo.tick(left));
    const auto visibleEnd = std::min(clipEnd, geo.tick(right) + 1);
    const auto period = held.loopLength;
    const auto offset = held.startMarker;
    const auto loopStart = held.loopStart;
    const auto loopEnd = loopStart + period;

    // The same source phase as MIDI playback: a lead-in plays once, or we
    // enter partway through the loop if the start marker is inside it.
    const auto firstRepeat = period <= 0 ? 0 : offset < loopStart ? loopEnd - offset : -((offset - loopStart) % period);
    // Below pixel resolution, one occurrence per column suffices. Begin at
    // the visible repeat so a long clip can be scrolled without replaying its prefix.
    const auto stride = period > 0
                            ? std::max<std::int64_t>(1, (geo.tick(left + 1.) - geo.tick(left)) / period)
                            : 1;
    const auto firstVisiblePass = [&](std::int64_t start) {
        return visibleStart > start && period > 0 ? (visibleStart - start) / period : 0;
    };
    if (period > 0) {
        const auto firstTurn = pos + (firstRepeat > 0 ? firstRepeat : firstRepeat + period);
        for (auto turn = firstTurn + firstVisiblePass(firstTurn) * period; turn < visibleEnd; turn += period * stride) {
            const int x = juce::roundToInt(geo.drawableX(turn));
            if (static_cast<float>(x) > left && static_cast<float>(x) < right)
                paintLoopTurn(g, x, top, bottom, muted);
        }
    }
    if (bottom - top < 4.f || held.bars.empty())
        return;

    // The keys in use over the body's height, never fewer than an octave so one note is not a slab.
    const int keys = std::max(12, held.high - held.low + 1);
    const int lowest = held.low - (keys - (held.high - held.low + 1)) / 2;
    const float inner = bottom - top - 2.f;
    const float pitch = inner / static_cast<float>(keys);
    const float thick = std::clamp(pitch - (pitch >= 3.f ? 1.f : 0.f), 1.f, 4.f);
    auto bar = [&](std::int64_t start, std::int64_t end, const engine::MidiClipPreview::Bar &n) {
        if (end <= std::max(start, visibleStart) || start >= visibleEnd)
            return;
        const float x0 = std::max(left, static_cast<float>(geo.x(std::max(start, pos)))),
                    x1 = std::min(right, static_cast<float>(geo.x(std::min(end, clipEnd))));
        if (x1 <= x0)
            return;
        const float y = top + 1.f + inner - (static_cast<float>(n.key - lowest) + 1.f) * pitch + (pitch - thick) * .5f;
        g.setColour(look::ink.withAlpha(muted || !n.active ? 0.35f : 0.9f));
        g.fillRect(x0, y, std::min(std::max(1.f, x1 - x0), right - x0), thick);
    };
    for (const auto &n : held.bars) {
        const auto noteEnd = n.start + n.duration;
        if (period <= 0 || offset < loopStart)
            bar(pos + n.start - offset, pos + (period > 0 ? std::min(noteEnd, loopEnd) : noteEnd) - offset, n);
        if (period > 0 && n.start < loopEnd && noteEnd > loopStart) {
            const auto start = pos + firstRepeat + std::max(n.start, loopStart) - loopStart;
            const auto duration = std::min(noteEnd, loopEnd) - std::max(n.start, loopStart);
            // Keep one prior pass in case its tail crosses the viewport's left edge.
            const auto first = start + std::max<std::int64_t>(0, firstVisiblePass(start) - 1) * period;
            for (auto at = first; at < visibleEnd; at += period * stride)
                bar(at, at + duration, n);
        }
    }
}
void ArrangementCanvas::paintGroupLane(juce::Graphics &g, std::size_t at, int y, int h, juce::Colour colour) const {
    // Live's group track (manual 18.3, its figure of a folded group): a darker lane, and in it an
    // overview of the clips of every track the group holds, at any depth, a thin row each, in
    // the group's colour. Folded or not. The rows share the lane's height, so a taller group row
    // shows a taller overview, as a track's clips grow with its height (the director, 4 December).
    const auto &geo = view.geometry;
    const auto rows = geo.rows(view.reader());
    g.setColour(look::ink.withAlpha(0.16f));
    g.fillRect(0, y, getWidth(), h - 2);
    const auto depth = rows[at].place.depth;
    std::size_t held = 0;
    for (auto i = at + 1; i < rows.size() && rows[i].place.depth > depth; ++i)
        if (!rows[i].place.group)
            ++held;
    if (held == 0)
        return;
    const float pitch = static_cast<float>(h - 6) / static_cast<float>(held);
    const float bar = pitch >= 4.f ? pitch - 2.f : std::max(1.f, pitch);
    float top = static_cast<float>(y) + 3.f;
    g.setColour(colour.brighter(0.2f));
    for (auto i = at + 1; i < rows.size() && rows[i].place.depth > depth; ++i) {
        if (rows[i].place.group)
            continue;
        for (const auto &c : rows[i].track->clips) {
            const double x = geo.x(c->posTicks), end = geo.x(c->posTicks + c->lengthTicks);
            if (end < 0 || x > getWidth())
                continue;
            const float left = static_cast<float>(std::max(-1., x));
            g.fillRect(left, top, std::max(1.f, static_cast<float>(std::min(end, getWidth() + 1.)) - left), bar);
        }
        top += pitch;
    }
}
void ArrangementCanvas::mouseDown(const juce::MouseEvent &e) {
    view.dismissInlineEditors();
    pressMoved_ = false;
    lanePress_ = false;
    focusIfShowing(*this);
    view.takeHeaderTarget.reset();
    takeGesture_.reset();
    clipVolumeCurveButtonPressed_ = false;
    curvePress_ = false;
    curveDrag_.reset();
    curveShapePress_ = false;
    curveShapeDrag_.reset();
    curveBoxDrag_.reset();
    if (e.mods == juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier))
        if (const auto *clip = clipVolumeCurveButtonAt(e.getPosition())) {
            clipVolumeCurveButtonPressed_ = true;
            if (e.getNumberOfClicks() == 1)
                toggleClipVolumeCurve(clip->id);
            return;
        }
    if (e.getNumberOfClicks() == 1)
        emptyTrackDoubleClicked_ = false;
    emptyTrackPress_ = e.mods == juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) &&
                       !(view.root.automationMode() && view.root.drawMode()) && inEmptyTrackArea(e.getPosition());
    emptyTrackClick_ = emptyTrackPress_ && (e.getNumberOfClicks() == 1 || emptyTrackClick_);
    // An extra press in the same click series can now land on the track just added.
    if (emptyTrackPress_ || emptyTrackDoubleClicked_)
        return;
    if (view.loopSelected || view.selectedLocator != 0) {
        view.loopSelected = false; // a click in the lanes lets the brace and a locator go
        view.selectedLocator = 0;
        view.scrub.repaint();
        view.repaint();
    }
    if (view.selectedMeter >= 0) {
        view.selectedMeter = -1; // a click in the lanes lets a selected marker go
        view.scrub.repaint();
    }
    last = e.position;
    moving_ = resizing_ = 0;
    clipMoveStarted_ = false;
    rangeDrag_.reset();
    copying_ = false;
    draggingTimeRange_ = false;
    movingToNewTrack_ = false;
    keyResize_ = false; // a click ends a resize begun from the keyboard, as Esc does
    clipTimeBounds_.reset();
    selectedFade_.reset(); // a click chooses a fade handle again, or nothing
    clearReleasedFadeHandles();
    panning = e.mods.isCommandDown() && e.mods.isAltDown();
    automationStroke_.reset();
    automationDrag_.reset();
    automationCurveDrag_.reset();
    automationTransformDrag_.reset();
    pointDrag_.reset();
    automationPointClick_ = AutomationPointClick::None;
    ignoringAutomationClick_ = false;
    if (e.getNumberOfClicks() == 1)
        suppressAutomationDoubleClick_ = false;
    else if (suppressAutomationDoubleClick_ && e.getNumberOfClicks() > 1 && view.root.automationMode() &&
             !e.mods.isPopupMenu() && !view.root.drawMode()) {
        ignoringAutomationClick_ = true;
        return;
    }
    chosenSegment_.reset();
    chosenPoint_.reset(); // chosen again below when the press is on a breakpoint
    if (view.root.automationMode())
        view.ruler.repaint();
    automationAddDrag_.reset();
    keyboardAutomationLane_.reset();
    keyboardAutomationFocus_.reset();
    keyboardAutomationDraft_.reset();
    contextMenuPress_ = e.mods.isPopupMenu();
    if (!contextMenuPress_ && !panning)
        view.followPaused = false; // a primary press in the Arrangement starts Follow again (§6.2)
    if (!panning && view.geometry.takeLaneFooterAt(view.reader(), e.y)) {
        ignoringAutomationClick_ = true;
        return;
    }
    if (const auto take = view.geometry.takeLaneAt(view.reader(), e.y); take && !panning) {
        clearAutomationSelection();
        const auto anchor = std::max<std::int64_t>(0, view.geometry.tick(e.x));
        const auto &selection = view.takeSelection;
        const bool keepRange = contextMenuPress_ && selection && selection->track == take->track->id &&
                               selection->lane == take->lane->id &&
                               anchor >= std::min(selection->start, selection->end) &&
                               anchor < std::max(selection->start, selection->end);
        std::optional<std::int64_t> wholeAudioClip;
        const bool primary = e.mods == juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) &&
                             e.getNumberOfClicks() == 1;
        const bool drawing = view.root.drawMode();
        const engine::ClipNode *hitClip = nullptr;
        for (const auto &clip : take->track->takeClips)
            if (clip->laneId == take->lane->id && anchor >= clip->posTicks &&
                anchor - clip->posTicks < clip->lengthTicks)
                hitClip = clip.get();
        if (!keepRange) {
            view.takeSelection = ArrangementView::TakeSelection{take->track->id, take->lane->id, anchor, anchor};
            if (hitClip) {
                view.takeSelection->start = hitClip->posTicks;
                view.takeSelection->end = hitClip->posTicks + hitClip->lengthTicks;
                if (primary && !drawing && hitClip->audio)
                    wholeAudioClip = hitClip->id;
            }
        }
        if (!contextMenuPress_)
            takeGesture_ = TakeGesture{take->track->id, take->lane->id, anchor,
                view.root.committedGeneration(), wholeAudioClip, primary && drawing && take->track->kind == "audio"};
        if (contextMenuPress_) {
            const auto track = take->track->id;
            const auto lane = take->lane->id;
            juce::PopupMenu menu;
            menu.addItem("Audition Take Lane", !take->lane->muted, view.takeAuditioned(track, lane),
                [safe = SafePointer<ArrangementCanvas>(this), track, lane] {
                    if (safe)
                        safe->view.toggleTakeAudition(track, lane);
                });
            menu.addItem("Copy Selection to Main Lane",
                view.takeSelection && view.takeSelection->start != view.takeSelection->end, false,
                [safe = SafePointer<ArrangementCanvas>(this)] {
                    if (safe)
                        safe->view.copyTakeSelectionToMain();
                });
            if (hitClip && hitClip->audio && view.root.clipMediaOffline(*hitClip) &&
                hitClip->audio->mediaInfo && view.root.locateClipMedia) {
                const auto clipId = hitClip->id;
                menu.addItem("Locate Missing Sample...", [safe = SafePointer<ArrangementCanvas>(this), clipId] {
                    if (safe && safe->view.root.locateClipMedia)
                        safe->view.root.locateClipMedia(clipId);
                });
            }
            view.presentContextMenu(localPointToGlobal(e.getPosition()), false, nullptr, std::move(menu));
        }
        view.root.mark(DirtySet::Status);
        repaint();
        return;
    }
    view.releaseTakeSelection();
    // F exposes clip fade handles above the automation controls.
    const auto fade = !panning && !contextMenuPress_ ? fadeHandleAt(e.x, e.y) : std::nullopt;
    // The handles around points picked on a shown volume curve, or around a stretch of time across it (sheet
    // fades-3, 2); a fade's handle first. Any other press lets the points picked go.
    curveShapePress_ = !panning && !fade && !contextMenuPress_ && beginCurveShaping(e);
    if (curveShapePress_)
        return;
    if (!contextMenuPress_ && curvePick_) {
        curvePick_.reset();
        repaint();
    }
    // A shown volume curve takes a press on its line or its points (sheet fades-3, 1); a fade's handle first.
    curvePress_ = !skipCurvePress_ && !panning && !fade && !contextMenuPress_ && beginCurveGesture(e);
    if (curvePress_)
        return;
    // Elsewhere on its clip a drag selects time as on any clip, and a box over points picks them on release.
    if (!panning && !fade && !contextMenuPress_)
        beginCurveBox(e);
    if (!panning && !fade && beginAutomationTransform(e)) {
        clearAutomationValueReadout();
        return;
    }
    if (!panning && contextMenuPress_ && view.root.automationMode()) {
        if (const auto hit = automationPointAt(e.position)) {
            const auto &selection = view.geometry.selection;
            const auto [begin, end] = std::minmax(selection.start, selection.end);
            const auto at = view.geometry.tick(e.position.x);
            if (!hasAutomationSelection() || at < begin || at >= end ||
                std::find(automationSelectionTargets_.begin(), automationSelectionTargets_.end(),
                          AutomationLaneKey{hit->track, hit->target}) == automationSelectionTargets_.end())
                clearAutomationSelection();
            automationContextMenu(e);
            return;
        }
    }
    if (!panning && !fade && automationDown(e)) {
        if (!automationDrag_)
            clearAutomationSelection(pointDrag_.has_value());
        if(const auto point=automationValueAt(e.position,false,false))
            showAutomationValue(point->target,point->value,e.position);
        else if (automationAddDragIsCurrent())
            showAutomationValue(automationAddDrag_->target, writtenAutomationValue(automationAddDrag_->target,
                                automationAddDrag_->value), e.position);
        else if(pointDrag_)
            showAutomationValue(pointDrag_->target,pointValue_,e.position);
        return;
    }
    clearAutomationValueReadout();
    if (!panning && !fade && automationSelectionDown(e)) {
        lanePress_ = true;
        return;
    }
    if (contextMenuPress_) {
        view.select(e.x, e.y, view.snaps(e.mods), ArrangementView::SelectionPurpose::ContextMenu);
        // In Automation Mode the menu is the envelope's too: its lane's Re-Enable Automation (AU-04).
        view.contextMenu(e.getScreenPosition(), false, view.automationLaneAt(e.y));
        return;
    }
    clearAutomationSelection();
    lanePress_ = panning;
    if (!panning) {
        // Held still at the lanes' edge, a drag repeats, so they keep scrolling.
        beginDragAutoRepeat(ArrangementView::kAutoRepeatMs);
        // A fade's handle (manual 6.8): its length or its curve, the clip chosen with it.
        if (const auto &h = fade) {
            for (const auto &b : clipBodies())
                if (b.clip->id == h->clip) {
                    auto &sel = view.geometry.selection;
                    if (!view.geometry.clipSelected(h->clip)) {
                        sel.track = h->track;
                        sel.toTrack = 0;
                        sel.picked.clear();
                        sel.clip = h->clip;
                        sel.pickedClips.clear();
                        sel.start = b.clip->posTicks;
                        sel.end = b.clip->posTicks + b.clip->lengthTicks;
                    }
                    fadeDrag_ = h;
                    selectedFade_ = h;
                    fadeDragCancelled_ = false;
                    fadeDragTargets_.clear();
                    fadeJoin_ = {};
                    fadeBendFromAlt_ = e.mods.isAltDown() && !h->curve;
                    if (fadeBendFromAlt_) fadeDrag_->curve = true;
                    const auto handles = fadeHandles(*b.clip, h->in);
                    fadeTicks_ = h->start ? handles.zeroTicks : handles.peakTicks;
                    fadeTensionFrom_ = fadeTension_ = (h->in ? b.clip->fadeInTension : b.clip->fadeOutTension).value_or(0.0);
                    fadeFromY_ = e.y;
                    fadeFromX_ = e.x;
                    fadeDragPicked_.reset();
                    fadeDragMoved_ = false;
                    fadeDragShift_ = e.mods.isShiftDown();
                    fadeDragPointer_ = e.position;
                    fadeDragAtTick_ = std::max<std::int64_t>(0, view.geometry.tick(e.x));
                    fadeDragAudioClips_ = 0;
                    if (const auto snapshot = view.root.current()) {
                        const auto chosen = view.geometry.selectedClips();
                        for (const auto &laneTrack : snapshot->tracks)
                            if (laneTrack)
                                for (const auto &laneClip : laneTrack->clips)
                                    if (laneClip && laneClip->audio && std::ranges::find(chosen, laneClip->id) != chosen.end())
                                        ++fadeDragAudioClips_;
                    }
                }
            view.changed();
            return;
        }
        // The clip's title bar, or the top of a tall clip (clipGrabHeight), moves it; either edge
        // there changes its length (§6.7).
        std::int64_t track = 0;
        auto edge = ResizeEdge::None;
        const auto *barClip = barAt(e.x, e.y, track, edge);
        if (barClip && e.mods.isShiftDown() && e.mods.isAltDown() && !e.mods.isCommandDown()) {
            // The title drag makes a range inside this clip, even when the pointer leaves it (§42.16).
            const auto begin = barClip->posTicks, end = begin + barClip->lengthTicks;
            clipTimeBounds_ = std::pair{begin, end};
            lanePress_ = true;
            auto &geo = view.geometry;
            auto &sel = geo.selection;
            const auto raw = geo.tick(e.x);
            const auto snapped = geo.grid.snap ? geo.snap(raw, false) : raw;
            sel.track = track;
            sel.toTrack = sel.clip = 0;
            sel.picked.clear();
            sel.pickedClips.clear();
            sel.marked = true;
            sel.insert = sel.start = sel.end = std::clamp(snapped, begin, end);
            view.locate();
            view.changed();
            return;
        }
        if (const auto *c = barClip; c != nullptr && edge != ResizeEdge::None) {
            view.geometry.selection.track = track;
            view.geometry.selection.toTrack = 0;
            view.geometry.selection.picked.clear();
            view.geometry.selection.clip = c->id;
            view.geometry.selection.pickedClips.clear();
            view.geometry.selection.start = c->posTicks;
            view.geometry.selection.end = c->posTicks + c->lengthTicks;
            beginResize(*c, track, edge, e.mods.isShiftDown());
            view.changed();
            return;
        }
        lanePress_ = true;
        // Ctrl/Cmd+click on another clip picks it besides the selected one, or lets it go again
        // (Live's "Select Multiple Items", §42.5). A plain click lets them all go. On its bar the
        // press also begins a drag of every selected clip, which Ctrl copies (mouseUp); a picked
        // clip is let go only when released without one.
        selectOnUp_ = false;
        toggleOnUp_ = 0;
        if (e.mods.isCommandDown() && view.geometry.selection.clip != 0)
            if (const auto *t = view.geometry.trackAt(view.reader(), e.y))
                if (const auto *c = view.geometry.hit(*t, view.geometry.tick(e.x));
                    c != nullptr && c->id != view.geometry.selection.clip) {
                    const auto *bar = barAt(e.x, e.y, track, edge);
                    const bool onBar = bar != nullptr && bar->id == c->id;
                    auto &picked = view.geometry.selection.pickedClips;
                    if (const auto at = std::find(picked.begin(), picked.end(), c->id); at == picked.end())
                        picked.push_back(c->id);
                    else if (onBar)
                        toggleOnUp_ = c->id;
                    else
                        picked.erase(at);
                    if (onBar) {
                        moving_ = c->id;
                        movingFrom_ = movingTo_ = c->posTicks;
                        movingSource_ = movingTrack_ = track;
                        movingAcross_.clear();
                        grabTicks_ = view.geometry.tick(e.x) - c->posTicks;
                        pressedAt_ = e.getPosition();
                    }
                    view.locate(); // the readout follows the earliest clip picked, as a plain click's
                    view.changed();
                    return;
                }
        // A plain press on the bar of one of several selected clips keeps them all for the drag,
        // which moves them together; released without a drag, it selects that clip alone.
        if (!e.mods.isShiftDown() && !view.geometry.selection.pickedClips.empty())
            if (const auto *c = barAt(e.x, e.y, track, edge); c != nullptr && view.geometry.clipSelected(c->id)) {
                moving_ = c->id;
                movingFrom_ = movingTo_ = c->posTicks;
                movingSource_ = movingTrack_ = track;
                movingAcross_.clear();
                grabTicks_ = view.geometry.tick(e.x) - c->posTicks;
                selectOnUp_ = true;
                pressedAt_ = e.getPosition();
                return;
            }
        // Shift extends the selection, in the same track or across tracks (Live 12 manual 6.9).
        if (e.mods.isShiftDown() && view.geometry.selection.marked) {
            extendTo(e.x, e.y, view.snaps(e.mods));
            return;
        }
        const auto *bar = barAt(e.x, e.y, track, edge);
        const auto &sel = view.geometry.selection;
        const auto [start, end] = std::minmax(sel.start, sel.end);
        const auto at = view.geometry.tick(e.x);
        // A clip title inside a time selection moves the selected material on its existing tracks.
        // A click without a drag still selects the single clip, and modified presses work as before.
        if (bar != nullptr && !e.mods.isAnyModifierKeyDown() && !hasAutomationSelection() &&
            sel.clip == 0 && sel.pickedClips.empty() &&
            at >= start && at < end && view.geometry.inSelection(view.reader(), track)) {
            rangeDrag_ = RangeDrag{sel, start};
            grabTicks_ = at - start;
            pressedAt_ = e.getPosition();
            return;
        }
        using Purpose = ArrangementView::SelectionPurpose;
        const auto purpose = bar != nullptr ? Purpose::Edit : Purpose::InsertMarker;
        view.select(e.x, e.y, view.snaps(e.mods), purpose);
        if (bar != nullptr && bar->id == view.geometry.selection.clip) {
            moving_ = bar->id;
            movingFrom_ = movingTo_ = bar->posTicks;
            movingSource_ = movingTrack_ = track;
            grabTicks_ = view.geometry.tick(e.x) - bar->posTicks;
        }
    }
}
std::int64_t ArrangementCanvas::movingTargetOf(std::int64_t clip) const noexcept {
    // 0: drawn on its own track.
    if (moving_ == 0)
        return 0;
    if (view.geometry.selection.pickedClips.empty())
        return clip == moving_ ? (movingToNewTrack_ ? -1 : movingTrack_) : 0;
    for (const auto &[id, target] : movingAcross_)
        if (id == clip)
            return target;
    return 0;
}
int ArrangementCanvas::clipGrabHeightFor(int laneHeight) const noexcept {
    return view.root.automationMode() ? kClipBarHeight : clipGrabHeight(laneHeight);
}
const engine::ClipNode *ArrangementCanvas::barAt(int x, int y, std::int64_t &track, ResizeEdge &edge) const {
    const auto &geo = view.geometry;
    const auto rows = geo.rows(view.reader());
    const auto foot = geo.footStart(rows);
    const int footY = geo.footTop(view.reader());
    // A point in the foot is the foot's, never a track's scrolled under it.
    const bool inFoot = foot < rows.size() && y >= footY;
    int top = -geo.scrollY;
    for (const auto row : rows) {
        if (row.position == foot)
            top = footY;
        const auto *t = row.track;
        const bool covered = inFoot && row.position < foot;
        if (!covered && geo.shown(t->id) && y >= top + 1 && y < top + 1 + clipGrabHeightFor(geo.heightFor(t->id))) {
            const engine::ClipNode *outside = nullptr;
            for (const auto &c : t->clips) {
                const int left = static_cast<int>(geo.drawableX(c->posTicks));
                const int right = static_cast<int>(geo.drawableX(c->posTicks + c->lengthTicks));
                if (x >= left && x < right) {
                    // A clip showing its volume curve gives its body to the curve: only its bar.
                    if (y >= top + 1 + kClipBarHeight && clipVolumeCurveVisible(c->id))
                        return nullptr;
                    const auto fromLeft = x - left, fromRight = right - x;
                    edge = ResizeEdge::None;
                    if (fromLeft < kClipEdge && fromLeft < fromRight)
                        edge = ResizeEdge::Left;
                    else if (fromRight <= kClipEdge)
                        edge = ResizeEdge::Right;
                    track = t->id;
                    return c.get();
                }
                // Just past its right edge, its length; below the bar of a clip showing its curve, as
                // inside, nothing.
                if (x >= right && x < right + kClipEdge / 2 &&
                    !(y >= top + 1 + kClipBarHeight && clipVolumeCurveVisible(c->id)))
                    outside = c.get();
            }
            if (outside) {
                track = t->id;
                edge = ResizeEdge::Right;
                return outside;
            }
        }
        top += geo.rowHeight(*t);
    }
    return nullptr;
}
void ArrangementCanvas::hoverAutomationPoint(std::optional<AutomationPick> pick) {
    const auto same = [](const auto &a, const auto &b) {
        return a.has_value() == b.has_value() &&
               (!a || (a->track == b->track && a->point == b->point && a->target == b->target &&
                       a->lane == b->lane && a->data == b->data));
    };
    if (same(pick, hoveredPoint_))
        return;
    hoveredPoint_ = std::move(pick);
    repaint();
}
void ArrangementCanvas::mouseMove(const juce::MouseEvent &e) {
    if (showFades)
        if (const auto fade = fadeHandleAt(e.x, e.y)) {
            clearAutomationValueReadout();
            hoverAutomationPoint({});
            setMouseCursor(fade->curve ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::LeftRightResizeCursor);
            return;
        }
    // A handle around points picked on a volume curve, or a stretch of time across it (sheet fades-3, 2).
    std::optional<VolumeCurveHandle> overHandle;
    if (curvePick_ || view.geometry.selection.start != view.geometry.selection.end)
        if (const auto shaping = curveShapeFrame())
            overHandle = curveShapeHandleAt(*shaping, e.position);
    if (overHandle != curveShapeHover_) {
        curveShapeHover_ = overHandle;
        repaint();
    }
    if (overHandle) {
        clearAutomationValueReadout();
        setMouseCursor(*overHandle == VolumeCurveHandle::StretchTime ? juce::MouseCursor::LeftRightResizeCursor
                                                                     : juce::MouseCursor::UpDownResizeCursor);
        return;
    }
    const auto bounds = automationTransformBounds();
    const bool wasHovering = automationTransformHover_.has_value();
    if (bounds && e.position.y <= bounds->visibleBottom + kAutomationTransformHandleHit &&
        automationTransformBox(*bounds).expanded(kAutomationTransformHandleHit).contains(e.position))
        automationTransformHover_ = e.position;
    else
        automationTransformHover_.reset();
    if (wasHovering || automationTransformHover_)
        repaint();
    if (bounds)
        if (const auto handle = automationTransformHandleAt(*bounds, e.position)) {
            const bool horizontal = *handle == AutomationTransformHandle::Left || *handle == AutomationTransformHandle::Right;
            clearAutomationValueReadout();
            hoverAutomationPoint({});
            setMouseCursor(horizontal ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::UpDownResizeCursor);
            return;
        }
    if(const auto point=automationValueAt(e.position,false,false))
        showAutomationValue(point->target,point->value,e.position);
    else clearAutomationValueReadout();
    hoverAutomationPoint(view.root.automationMode() ? automationPointAt(e.position) : std::nullopt);
    clearReleasedFadeHandles();
    if (view.root.automationMode() && view.root.drawMode()) {
        setMouseCursor(juce::MouseCursor::CrosshairCursor);
        return;
    }
    // The audio clip under the mouse shows its fade handles (manual 6.8).
    std::int64_t over = 0;
    for (const auto &b : clipBodies())
        if (const auto mx = static_cast<float>(e.x), my = static_cast<float>(e.y);
            b.clip->audio && mx >= b.left && mx < b.right && my >= b.top - kClipBarHeight && my <= b.bottom)
            over = b.clip->id;
    if (over != hoverClip_) {
        hoverClip_ = over;
        repaint();
    }
    if (const auto h = fadeHandleAt(e.x, e.y)) {
        setMouseCursor(h->curve ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::LeftRightResizeCursor);
        return;
    }
    std::int64_t track = 0;
    auto edge = ResizeEdge::None;
    const auto *c = barAt(e.x, e.y, track, edge);
    setMouseCursor(c != nullptr && edge != ResizeEdge::None ? juce::MouseCursor::LeftRightResizeCursor
                                                             : juce::MouseCursor::NormalCursor);
}
void ArrangementCanvas::updateFadeDrag(const juce::MouseEvent &e) {
    const auto at = std::max<std::int64_t>(0, view.geometry.tick(e.x));
    // A peak's square follows the mouse along the clip; a curve's diamond, up and down.
    if (fadeDrag_->curve) {
        const double bend = (e.y - fadeFromY_) / 60.0;
        fadeTension_ = std::clamp(fadeTensionFrom_ + (e.mods.isAltDown() && !fadeBendFromAlt_ ? -bend : bend), -1.0, 1.0);
    } else {
        for (const auto &b : clipBodies())
            if (b.clip->id == fadeDrag_->clip) {
                const auto ticks = fadeDrag_->in ? at - b.clip->posTicks : b.clip->posTicks + b.clip->lengthTicks - at;
                const auto before = fadeHandles(*b.clip, fadeDrag_->in);
                const auto requested = !fadeDrag_->start && before.zeroTicks > 0 ? std::max(ticks, before.zeroTicks + 1) : ticks;
                const auto next = movedFadeHandle(*b.clip, fadeDrag_->in, fadeDrag_->start, requested);
                fadeTicks_ = fadeDrag_->start ? next.zeroTicks : next.peakTicks;
            }
    }
    fadeDragPointer_ = e.position;
    fadeDragAtTick_ = at;
    fadeDragShift_ = e.mods.isShiftDown();
    fadeDragMoved_ = true;
    planHeldFadeDrag();
}
void ArrangementCanvas::mouseDrag(const juce::MouseEvent &e) {
    if (clipVolumeCurveButtonPressed_)
        return;
    if (curvePress_) {
        if (curveDrag_)
            dragCurve(e);
        return;
    }
    if (curveShapePress_) {
        if (curveShapeDrag_)
            dragCurveShaping(e);
        return;
    }
    if (curveBoxDrag_) {
        (void)pressMoved(e); // latched: a box drawn out past the threshold and back is still a drag
        curveBoxDrag_->to = e.position;
        // Once the pointer leaves the clip's body (another track, past the clip's ends) the drag is the
        // ordinary time selection, and stays so when it comes back.
        if (!curveBoxDrag_->strayedOffClip) {
            bool onClip = false;
            for (const auto &boxBody : clipBodies())
                if (boxBody.clip->id == curveBoxDrag_->clip && e.position.x >= boxBody.left &&
                    e.position.x <= boxBody.right && e.position.y >= boxBody.top && e.position.y <= boxBody.bottom) {
                    onClip = true;
                    break;
                }
            curveBoxDrag_->strayedOffClip = !onClip;
        }
        repaint();
    }
    if (emptyTrackPress_ || emptyTrackDoubleClicked_ || contextMenuPress_ || ignoringAutomationClick_ || e.mods.isPopupMenu())
        return;
    if (takeGesture_) {
        if (view.takeSelection && takeGesture_->generation == view.root.committedGeneration() && pressMoved(e)) {
            takeGesture_->dragged = true;
            view.takeSelection->start = takeGesture_->anchor;
            view.takeSelection->end = std::max<std::int64_t>(0, view.geometry.tick(e.x));
            view.root.mark(DirtySet::Status);
            repaint();
        }
        return;
    }
    // The automation gestures below change nothing until the pointer has moved past the drag threshold.
    if (automationTransformDrag_) {
        if (pressMoved(e))
            updateAutomationTransform(e);
        return;
    }
    if (automationCurveDrag_) {
        auto &drag = *automationCurveDrag_;
        if (!drag.cancelled && pressMoved(e)) {
            drag.tension = drag.tensionAt(e.position.y);
            repaint();
        }
        return;
    }
    if (automationStroke_) {
        if (view.root.automationMode() && view.root.drawMode())
            updateAutomationStroke(e);
        return;
    }
    if (automationDrag_) {
        if (pressMoved(e))
            updateAutomationDrag(e);
        return;
    }
    if (automationAddDrag_) {
        if (pressMoved(e))
            updateAutomationAddDrag(e);
        repaint();
        return;
    }
    if (pointDrag_) {
        if (pressMoved(e) &&
            beginSingleAutomationDrag(*pointDrag_, e)) {
            pointDrag_.reset();
            updateAutomationDrag(e);
        }
        repaint();
        return;
    }
    if (fadeDrag_) {
        // A fade changes only once the pointer has really moved: a click on a handle, with a slip of a pixel or
        // held, writes nothing (and the first click of a double-click leaves the fade as it was).
        if (fadeDragCancelled_ || !pressMoved(e)) return;
        updateFadeDrag(e);
        return;
    }
    updateLaneDrag(e, true);
}
void ArrangementCanvas::updateLaneDrag(const juce::MouseEvent &e, bool scroll) {
    if (!panning)
        last = e.position;
    // JUCE also reports a drag for a held press. Require pointer movement before
    // changing a time selection, even when a tiny slip crosses a grid line.
    if (movedPastSlop(e))
        draggingTimeRange_ = true;
    if (clipTimeBounds_) {
        if (!draggingTimeRange_)
            return;
        if (scroll)
            view.edgeScroll(e.x, e.y, true, false);
        auto &geo = view.geometry;
        const auto raw = geo.tick(e.x);
        const auto snapped = geo.grid.snap ? geo.snap(raw, raw >= geo.selection.start) : raw;
        geo.selection.end = std::clamp(snapped, clipTimeBounds_->first, clipTimeBounds_->second);
        view.frame(true);
        return;
    }
    if (resizing_ != 0) {
        // Follow the mouse to the nearest grid line while snapping. The other edge stays anchored.
        // Nothing changes until the pointer has really moved: a click on an off-grid edge leaves it.
        if (!pressMoved(e))
            return;
        const bool scrolled = view.edgeScroll(e.x, e.y, true, false);
        resizeAtPointer(e);
        if (scrolled)
            view.frame(true);
        repaint();
        return;
    }
    if (rangeDrag_) {
        if (!rangeDrag_->cancelled && draggingTimeRange_) {
            const bool scrolled = scroll && view.edgeScroll(e.x, e.y, true, false);
            const auto raw = std::max<std::int64_t>(0, view.geometry.tick(e.x) - grabTicks_);
            const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
            rangeDrag_->to = !view.snaps(e.mods) ? raw : (raw - down <= up - raw ? down : up);
            if (scrolled)
                view.frame(true);
            repaint();
        }
        return;
    }
    if (moving_ != 0) {
        // The clip's start follows the mouse, to the nearest grid line while snapping, and its
        // track follows the lane under it when that track can take it (Live 12 manual 6.7);
        // over one that cannot, it stays on the last that could. At the lanes' edge they scroll.
        // Nothing moves until the pointer has really moved: a click with a slip of a pixel leaves an
        // off-grid clip where it is.
        clipMoveStarted_ = clipMoveStarted_ || movedPastSlop(e);
        if (!clipMoveStarted_)
            return;
        const bool scrolled = scroll && view.edgeScroll(e.x, e.y, true);
        selectOnUp_ = false;
        toggleOnUp_ = 0;
        // Ctrl held (Option on the Mac) makes the drag a copy, the originals staying, as Live's and
        // the Note Editor's; it can be pressed or let go during the drag.
        copying_ = e.mods.testFlags(clipCopyModifier);
        // Several selected clips move together: in time, and across tracks each by the same rows
        // when every one lands on a track that can take it; else they stay on the last rows that
        // could.
        const bool several = !view.geometry.selection.pickedClips.empty();
        const auto *over = view.geometry.trackAt(view.reader(), e.y);
        movingToNewTrack_ = !several && (inEmptyTrackArea(e.getPosition()) || moveOntoReturn(over));
        if (over != nullptr && !several) {
            if (const auto *source = view.reader().findTrack(movingSource_);
                source != nullptr && over->id != movingTrack_ && view.root.takesContent(over->id, isMidiTrack(*source)))
                movingTrack_ = over->id;
        } else if (over != nullptr) {
            std::vector<std::int64_t> lanes;
            std::ptrdiff_t from = -1, to = -1;
            for (const auto row : view.geometry.rows(view.reader()))
                if (!row.place.foot() && view.geometry.heightFor(row.track->id) > 0) {
                    if (row.track->id == movingSource_)
                        from = static_cast<std::ptrdiff_t>(lanes.size());
                    if (row.track->id == over->id)
                        to = static_cast<std::ptrdiff_t>(lanes.size());
                    lanes.push_back(row.track->id);
                }
            if (from >= 0 && to >= 0)
                if (const auto current = view.root.current())
                    if (auto landed = clipsAcross(current->tracks, lanes, view.geometry.selectedClips(), to - from,
                                                  [&](std::int64_t landing, bool asMidi) {
                                                      return view.root.takesContent(landing, asMidi);
                                                  })) {
                        movingAcross_ = std::move(*landed);
                        movingTrack_ = over->id;
                    }
        }
        const auto raw = std::max<std::int64_t>(0, view.geometry.tick(e.x) - grabTicks_);
        const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
        movingTo_ = !view.snaps(e.mods) ? raw : (raw - down <= up - raw ? down : up);
        if (several) {
            // None of them goes before the arrangement's start.
            std::int64_t earliest = movingFrom_;
            for (const auto &t : view.reader().tracks())
                for (const auto &c : t->clips)
                    if (view.geometry.clipSelected(c->id))
                        earliest = std::min(earliest, c->posTicks);
            movingTo_ = std::max(movingTo_, movingFrom_ - earliest);
        }
        if (scrolled)
            view.frame(true);
        repaint();
        return;
    }
    if (panning) {
        if (const auto sideways = last.x - e.position.x; sideways != 0.f) {
            view.geometry.pan(sideways);
            view.followPaused = true;
        }
        view.geometry.scrollY = std::clamp(view.geometry.scrollY + static_cast<int>(last.y - e.position.y), 0,
                                           view.geometry.maxScroll(view.reader()));
        last = e.position;
    } else {
        if (!draggingTimeRange_)
            return;
        auto &sel = view.geometry.selection;
        // Dragged across lanes, the selection reaches every track between (Live 12 manual 6.9); at
        // the lanes' edge they scroll, and it reaches on.
        const bool envelopeSelection = hasAutomationSelection();
        if (scroll)
            view.edgeScroll(e.x, e.y, true);
        // A time selection covers whole grid cells while snapping (§6.10).
        const auto at = view.geometry.tick(e.x);
        sel.end = view.snaps(e.mods) ? view.geometry.snap(at, at >= sel.start) : at;
        if (envelopeSelection) {
            const auto bodies = laneBodies();
            if (!bodies.empty()) {
                auto over = std::find_if(bodies.begin(), bodies.end(), [&](const auto &body) {
                    return e.position.y <= body.bottom;
                });
                if (over == bodies.end())
                    --over;
                sel.toTrack = over->track->id == sel.track ? 0 : over->track->id;
                rememberAutomationSelection({over->track->id, over->target}, false);
            }
        } else if (const auto *over = view.geometry.trackAt(view.reader(), e.y))
            sel.toTrack = over->id == sel.track ? 0 : over->id;
        if (curveBoxDrag_ && e.mods.isShiftDown())
            snapSelectionToHits(e);
    }
    view.frame(true);
}
void ArrangementCanvas::mouseUp(const juce::MouseEvent &e) {
    if (draggingAutomationValue_)
        clearAutomationValueReadout();
    if (std::exchange(clipVolumeCurveButtonPressed_, false))
        return;
    if (curvePress_) {
        if (curveDrag_ && curveDrag_->kind == CurveDrag::Kind::Draw && !curveDrag_->drawing && !curveDrag_->cancelled) {
            // A Ctrl/Cmd+click that never moved draws nothing: it toggles the clip in the selection, as a
            // Ctrl/Cmd+click does on any clip.
            const auto pressMods = curveDrag_->pressMods;
            curveDrag_.reset();
            curvePress_ = false;
            const juce::MouseEvent press(e.source, e.mouseDownPosition, pressMods, e.pressure, e.orientation, e.rotation,
                                         e.tiltX, e.tiltY, e.eventComponent, e.originalComponent, e.eventTime,
                                         e.mouseDownPosition, e.mouseDownTime, e.getNumberOfClicks(), false);
            skipCurvePress_ = true;
            mouseDown(press);
            skipCurvePress_ = false;
            mouseUp(press);
            repaint();
            return;
        }
        endCurveGesture();
        return;
    }
    if (curveShapePress_) {
        endCurveShaping();
        return;
    }
    // The release can arrive beyond the last preview. Use the current view without scrolling again.
    if (std::exchange(lanePress_, false) && !contextMenuPress_ && !e.mods.isPopupMenu() && e.position != last)
        updateLaneDrag(e, false);
    if (curveBoxDrag_)
        finishCurveBox(e);
    if (std::exchange(emptyTrackPress_, false)) {
        emptyTrackClick_ = emptyTrackClick_ && !pressMoved(e) && inEmptyTrackArea(e.getPosition());
        return;
    }
    if (emptyTrackDoubleClicked_)
        return;
    clipTimeBounds_.reset();
    if (const auto gesture = std::exchange(takeGesture_, std::nullopt)) {
        auto &selection = view.takeSelection;
        if (!selection || selection->track != gesture->track || selection->lane != gesture->lane ||
            gesture->generation != view.root.committedGeneration() || e.mods.isPopupMenu())
            return;
        if (gesture->dragged || pressMoved(e)) {
            selection->start = gesture->anchor;
            selection->end = std::max<std::int64_t>(0, view.geometry.tick(e.x));
            if (gesture->swipe && view.root.drawMode())
                view.copyTakeSelectionToMain();
            view.root.mark(DirtySet::Status);
            repaint();
        } else if (gesture->wholeAudioClip && !view.root.drawMode()) {
            view.copyTakeSelectionToMain(gesture->wholeAudioClip);
        }
        return;
    }
    if (std::exchange(contextMenuPress_, false))
        return;
    if (ignoringAutomationClick_)
        return;
    if (automationTransformDrag_) {
        finishAutomationTransform(e);
        return;
    }
    if (automationCurveDrag_) {
        auto drag = std::move(*automationCurveDrag_);
        automationCurveDrag_.reset();
        if (!drag.cancelled && pressMoved(e) && drag.generation == view.root.committedGeneration()) {
            const auto tension = drag.tensionAt(e.position.y);
            if (tension != drag.initialTension) {
                const auto shape = tension == 0 ? engine::CurveShape::Linear : engine::CurveShape::Bezier;
                commitAutomationCurve(drag.left, drag.right, static_cast<std::uint8_t>(shape), tension);
            }
        }
        repaint();
        return;
    }
    if (automationStroke_) {
        const bool drawing = view.root.automationMode() && view.root.drawMode();
        if (drawing && e.position != last)
            updateAutomationStroke(e);
        auto stroke = std::move(*automationStroke_);
        automationStroke_.reset();
        if (drawing && !stroke.cancelled && !stroke.values.empty() && view.geometry.shown(stroke.track) &&
            !view.geometry.foldedTracks.contains(stroke.track))
            view.root.drawAutomationStroke(stroke.track, stroke.target, stroke.values.begin()->first,
                                            stroke.end, stroke.values, stroke.held.size() == stroke.values.size(),
                                            stroke.generation, stroke.held);
        repaint();
        return;
    }
    // A fast move may cross the drag threshold only on mouse-up.
    if (pointDrag_ && pressMoved(e) && beginSingleAutomationDrag(*pointDrag_, e))
        pointDrag_.reset();
    if (automationDrag_) {
        const bool dragged = pressMoved(e);
        if (dragged) {
            updateAutomationDrag(e);
            clearAutomationValueReadout();
        }
        auto drag = std::move(*automationDrag_);
        automationDrag_.reset();
        if (drag.movesSelection) {
            if (dragged || drag.cancelled)
                chosenPoint_.reset();
            else {
                const auto clicked = chosenPoint_;
                clearAutomationSelection();
                if (clicked)
                    finishAutomationPointClick(*clicked);
            }
        }
        if (dragged)
            commitAutomationDrag(drag);
        else if (drag.segment && !drag.cancelled && drag.generation == view.root.committedGeneration()) {
            const auto &lane = drag.lanes.front();
            focusAutomationKeyboardLane({lane.track, lane.target}, drag.anchorTick);
            chosenSegment_ = drag.segment;
        }
        repaint();
        return;
    }
    if (automationAddDrag_) {
        const bool moved = pressMoved(e);
        if (moved) {
            updateAutomationAddDrag(e);
            clearAutomationValueReadout();
        }
        const bool current = automationAddDragIsCurrent();
        auto draft = std::move(*automationAddDrag_);
        automationAddDrag_.reset();
        if (current && draft.segment) {
            suppressAutomationDoubleClick_ = addAutomationKnotAt(draft.track, draft.target, draft.tick);
            repaint();
            return;
        }
        if (current && view.root.addAutomationPoint(draft.track, draft.target, draft.tick, draft.value)) {
            suppressAutomationDoubleClick_ = !moved;
            if (const auto snapshot = view.root.current())
                if (const auto env = envelopeOf(*snapshot, draft.target); env.lane && env.data)
                    for (const auto &point : env.data->points)
                        if (point.time == draft.tick && (!chosenPoint_ || point.id > chosenPoint_->point))
                            chosenPoint_ = AutomationPick{draft.track, point.id, draft.target, env.lane->id, env.data->id};
        }
        repaint();
        return;
    }
    if (pointDrag_) {
        // The same press can begin a drag or act on an existing breakpoint.
        const auto drag = *pointDrag_;
        pointDrag_.reset();
        // A click, however long held, unless the pointer moved past the drag threshold.
        if (!pressMoved(e)) {
            finishAutomationPointClick(drag);
        }
        repaint();
        return;
    }
    if (fadeDrag_) {
        if (!fadeDragCancelled_ && (!fadeDragMoved_ ? pressMoved(e) : e.position != fadeDragPointer_))
            updateFadeDrag(e);
        // One drag, one undo step: the dragged clip, and every other selected audio clip with it.
        const auto h = *fadeDrag_;
        fadeDrag_.reset();
        clearFadeDragCount();
        const bool cancelled = std::exchange(fadeDragCancelled_, false);
        if (!cancelled && fadeJoin_.ok) {
            view.root.commitEdit(std::move(fadeJoin_));
        } else if (!cancelled && !fadeDragTargets_.empty()) {
            auto edit = commitFadeDrag(fadeDragTargets_, h.in, h.start, h.curve ? std::optional{fadeTension_} : std::nullopt);
            if (!h.curve)
                view.startNewFadesFromChosen(edit.ops); // a fade made where there was none: the chosen curve
            if (view.root.submitEdits(std::move(edit.ops)) && !h.curve) view.lastFade_ = std::move(fadeDragRecipe_);
        }
        fadeDragTargets_.clear();
        fadeJoin_ = {};
        view.changed();
        return;
    }
    if (resizing_ != 0 && !keyResize_) {
        // The last movement can arrive on release. Use the current view without scrolling it again. A still
        // release keeps the preview, also when Alt was let go first or Follow has moved the view.
        if (pressMoved(e) && resizePointer_ != e.position)
            resizeAtPointer(e);
        auto &sel = view.geometry.selection;
        if (const auto tick = commitResize()) {
            if (resizeEdge_ == ResizeEdge::Left)
                sel.start = *tick;
            else
                sel.end = *tick;
        }
        repaint();
    }
    if (const auto drag = std::exchange(rangeDrag_, std::nullopt)) {
        if (drag->cancelled)
            return;
        if (view.geometry.selection == drag->from) {
            if (!draggingTimeRange_) {
                view.select(pressedAt_.x, pressedAt_.y, view.snaps(e.mods));
                return;
            }
            if (drag->to != std::min(drag->from.start, drag->from.end) &&
                moveTimeSelection(drag->to, view.root.commands().linkLoopToSelection()))
                view.locate();
        }
        view.changed(); // Clear the destination outline even if the range stayed where it was.
        return;
    }
    if (moving_ && clipMoveStarted_ &&
        view.root.browser.saveLibraryItemAt(view.root.browser.getLocalPoint(this, e.getPosition()), movingSource_, moving_)) {
        moving_ = 0;
        movingAcross_.clear();
        movingToNewTrack_ = copying_ = selectOnUp_ = clipMoveStarted_ = false;
        toggleOnUp_ = 0;
        repaint();
        return;
    }
    if (moving_ && clipMoveStarted_ && view.root.grooves.isVisible() &&
        view.root.grooves.getLocalBounds().contains(view.root.grooves.getLocalPoint(this,e.getPosition()))) {
        const auto source = std::exchange(moving_,0);
        copying_ = movingToNewTrack_ = selectOnUp_ = false;
        movingAcross_.clear();
        toggleOnUp_ = 0;
        view.root.grooves.extract(source);
        repaint();
        return;
    }
    const auto *dropTrack = moving_ != 0 && getLocalBounds().contains(e.getPosition())
        ? view.geometry.trackAt(view.reader(), e.y) : nullptr;
    if (dropTrack && dropTrack->kind == "return")
        copying_ = copying_ || e.mods.testFlags(clipCopyModifier);
    const bool returnMove = clipMoveStarted_ && moveOntoReturn(dropTrack);
    if (dropTrack && ((dropTrack->kind == "return" && !returnMove) ||
                      (dropTrack->kind == "group" && view.root.state().foldedGroups.contains(dropTrack->id)))) {
        // A refused drop restores the original position and track before the gesture ends.
        movingTo_ = movingFrom_;
        movingTrack_ = movingSource_;
        movingAcross_.clear();
        movingToNewTrack_ = copying_ = false;
    }
    if (moving_ != 0 && !view.geometry.selection.pickedClips.empty()) {
        // Several selected clips: one drag moves them all by the same offset, one undo step; a
        // press without a drag selects the clip pressed alone.
        const auto delta = movingDelta();
        const auto clip = moving_;
        const auto across = std::move(movingAcross_);
        movingAcross_.clear();
        moving_ = 0;
        auto &sel = view.geometry.selection;
        if (delta != 0 || !across.empty()) {
            if (const auto current = view.root.current()) {
                // Placed by the engine's planner: what the clips land on is cleared, as Live (DF-W28).
                auto edit = moveClips(current->tracks, view.geometry.selectedClips(), delta, across);
                std::vector<AdiRootComponent::ClipPlace> places;
                for (const auto &op : edit.ops)
                    places.push_back({op.payload.at("id").get<std::int64_t>(), op.payload.at("track").get<std::int64_t>(),
                                      op.payload.at("to").get<std::int64_t>()});
                if (!edit.refusal.empty()) {
                    view.root.say(edit.refusal);
                } else if (copying_ && !places.empty()) {
                    // Copied: the originals stay, and the copies are what is selected after.
                    if (const auto copies = view.root.copyClips(places, places.size() == 1 ? "Copy Clip" : "Copy Clips");
                        !copies.empty()) {
                        sel.clip = 0;
                        sel.pickedClips.clear();
                        for (std::size_t i = 0; i < places.size(); ++i) {
                            if (places[i].clip == clip)
                                sel.clip = copies[i];
                            else
                                sel.pickedClips.push_back(copies[i]);
                        }
                        selectPlacedClips(sel.clip);
                    }
                } else if (!places.empty() && view.root.placeClips(places, edit.ops.front().label.c_str())) {
                    // The selection follows the clip dragged, onto its new track.
                    selectPlacedClips(across.empty() ? sel.clip : clip);
                }
            }
        } else if (selectOnUp_) {
            view.select(pressedAt_.x, pressedAt_.y, view.snaps(juce::ModifierKeys::currentModifiers));
        } else if (toggleOnUp_ != 0) {
            // Ctrl/Cmd+click on a picked clip's bar, without a drag: it is let go.
            auto &picked = sel.pickedClips;
            picked.erase(std::remove(picked.begin(), picked.end(), toggleOnUp_), picked.end());
            view.locate();
        }
        selectOnUp_ = false;
        toggleOnUp_ = 0;
        copying_ = false;
        repaint();
    }
    if (moving_ != 0) {
        const auto clip = moving_, to = movingTo_, from = movingFrom_, track = movingTrack_;
        const bool across = movingTrack_ != movingSource_;
        const bool copy = std::exchange(copying_, false);
        const bool newTrack = std::exchange(movingToNewTrack_, false);
        moving_ = 0;
        // One drag, one undo step (§6.7), in time and to another track at once; the selection
        // follows the clip, or its copy when Ctrl copied it (the original staying).
        if (returnMove || newTrack) {
            if (!view.root.dropClipOnNewTrack(movingSource_, clip, to, copy)) {
                repaint();
                return;
            }
        } else if (to != from || across) {
            if (!copy) {
                if (view.root.placeClips({{clip, track, to}}, "Drop Clip(s)"))
                    selectPlacedClips(clip);
            } else if (const auto copies = view.root.copyClips({{clip, track, to}}, "Copy Clip"); !copies.empty()) {
                view.geometry.selection.clip = copies.front();
                selectPlacedClips(copies.front());
            }
        }
        repaint();
    }
    view.changed();
    view.root.linkLoopToSelection(); // with the setting on, the brace follows a time selection made
}
void ArrangementCanvas::selectPlacedClips(std::int64_t primary) {
    const auto current = view.root.current();
    if (!current || primary == 0)
        return;
    auto &geo = view.geometry;
    auto &sel = geo.selection;
    constexpr auto maxTick = std::numeric_limits<std::int64_t>::max();
    auto start = maxTick;
    std::int64_t end = 0, track = 0;
    // Use the committed spans. A clip stored in seconds can change length in ticks across a tempo
    // change, so its old length or an offset applied to the old selection can overhang the clip.
    for (const auto &row : current->tracks)
        for (const auto &clip : row->clips)
            if (geo.clipSelected(clip->id) && clip->posTicks >= 0 && clip->lengthTicks >= 0 &&
                clip->lengthTicks <= maxTick - clip->posTicks) {
                start = std::min(start, clip->posTicks);
                end = std::max(end, clip->posTicks + clip->lengthTicks);
                if (clip->id == primary)
                    track = row->id;
            }
    if (track == 0)
        return;
    if (const auto picked = std::find(sel.pickedClips.begin(), sel.pickedClips.end(), primary); picked != sel.pickedClips.end())
        *picked = std::exchange(sel.clip, primary);
    sel.track = track;
    sel.toTrack = 0;
    sel.picked.clear();
    sel.insert = sel.start = start;
    sel.end = end;
    sel.marked = true;
}
void ArrangementCanvas::beginResize(const engine::ClipNode &clip, std::int64_t track, ResizeEdge edge, bool stretch) {
    resizing_ = clip.id;
    stretching_ = stretch && clip.audio && clip.audio->warpEnabled;
    resizeTrack_ = track;
    resizeStart_ = clip.posTicks;
    resizeFrom_ = resizeLength_ = clip.lengthTicks;
    resizeEdge_ = edge;
    resizePointer_.reset();
    resizeLimit_.reset();
    if (edge == ResizeEdge::Right && !stretching_ && clip.audio && !clip.loopEnabled) {
        try {
            auto &store = view.root.editStore();
            const edit::TimeMap time(store.db());
            if (const auto limit = clip_edit::audioResizeLimit(store, clip.id, time))
                resizeLimit_ = (limit->base == 0 ? limit->value : time.ticks(limit->value)) - resizeStart_;
        } catch (const std::exception&) {
            // The durable edit will validate the source and clock if the user commits.
        }
    }
}

std::int64_t ArrangementCanvas::resizedLength() const noexcept {
    return resizeLimit_ ? std::min(resizeLength_, *resizeLimit_) : resizeLength_;
}

void ArrangementCanvas::resizeAtPointer(const juce::MouseEvent &e) {
    resizePointer_ = e.position;
    const auto step = static_cast<std::int64_t>(view.geometry.gridQuarters() * textproj::kPPQ);
    const auto raw = view.geometry.tick(e.x);
    const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
    const bool snaps = view.snaps(e.mods);
    const auto tick = !snaps ? raw : (raw - down <= up - raw ? down : up);
    resizeTo(tick, snaps || resizeEdge_ == ResizeEdge::Right ? std::max<std::int64_t>(1, step) : 1);
}

void ArrangementCanvas::resizeTo(std::int64_t tick, std::int64_t minLength) {
    if (resizeEdge_ == ResizeEdge::Left) {
        const auto end = resizeStart_ + resizeFrom_;
        resizeLength_ = std::max(std::min(minLength, end), end - std::max<std::int64_t>(0, tick));
    } else {
        resizeLength_ = std::max(minLength, tick - resizeStart_);
    }
}

std::optional<std::int64_t> ArrangementCanvas::commitResize() {
    const auto id = std::exchange(resizing_, 0);
    if (resizedLength() == resizeFrom_)
        return std::nullopt;
    if (stretching_) {
        const bool left = resizeEdge_ == ResizeEdge::Left;
        const auto begin = left ? resizeStart_ + resizeFrom_ - resizeLength_ : resizeStart_;
        if (view.root.commitEdit(clip_edit::prepareStretchWarpedClip(view.root.editStore(), id,
                begin, resizeLength_, view.root.editRate())))
            return left ? begin : begin + resizeLength_;
        return std::nullopt;
    }
    if (resizeEdge_ == ResizeEdge::Right) {
        if (view.root.submitEdit("clip.resize", {{"id", id}, {"pos", resizeStart_}, {"length", resizeLength_}}, "Resize Clip"))
            return resizeStart_ + resizedLength();
        return std::nullopt;
    }
    const auto end = resizeStart_ + resizeFrom_;
    const auto begin = end - resizeLength_;
    // The scope covers both clip extents, including a fractional tick on a time-locked clip.
    const auto scope = edit_plan::materialScope(std::array{resizeTrack_}, edit_plan::PlacementClock::Ticks,
                                               {std::max<std::int64_t>(0, std::min(begin, resizeStart_) - 1), end + 1});
    const edit_plan::Options options{view.root.editRate(), edit_plan::capturePolicy(view.root.commandSettings())};
    auto prepared = edit_plan::prepareTrim(view.root.editStore(), scope, {id, {0, begin}}, options);
    if (prepared.ok && !prepared.requests.empty())
        prepared.requests.front().label = "Resize Clip";
    if (!view.root.commitEdit(std::move(prepared)))
        return std::nullopt;
    // The engine can stop an extension at source frame zero. Use the resulting edge.
    const SnapshotReader after(view.root.current());
    if (const auto *track = after.findTrack(resizeTrack_))
        for (const auto &clip : track->clips)
            if (clip->id == id)
                return clip->posTicks;
    return std::nullopt;
}
void ArrangementCanvas::extendTo(int x, int y, bool snapToGrid) {
    // From the selection's anchor, or the insert marker, to the point clicked: its time, and its
    // track when it is another one.
    auto &geo = view.geometry;
    auto &sel = geo.selection;
    if (sel.start == sel.end)
        sel.start = sel.end = sel.insert;
    const auto at = std::max<std::int64_t>(0, geo.tick(x));
    sel.end = snapToGrid ? geo.snap(at, at >= sel.start) : at;
    if (const auto *t = geo.trackAt(view.reader(), y))
        sel.toTrack = t->id == sel.track ? 0 : t->id;
    sel.clip = 0;
    sel.pickedClips.clear();
    view.changed();
    announce(spokenSelection());
}
namespace {
// These existing planner exclusions keep the window's whole-clip Delete behavior.
bool canDeleteWholeClips(const edit_plan::EditPolicy &policy, std::string_view error) {
    return !policy.deleteOverlaps || policy.mutedClipsAsDeleted ||
           error == "frozen placement requires TM-FC-04 policy" ||
           error == "frozen-group placement requires TM-FC-04 policy";
}
} // namespace

bool ArrangementCanvas::rangeEdit(bool deactivate) {
    // From the CURRENT cell, as every action is (ADR-0201).
    const auto current = view.root.current();
    if (!current)
        return false;
    const auto &sel = view.geometry.selection;
    const auto selected = view.geometry.selectedTracks(view.reader());
    const auto content = rangeContent(current->tracks, selected, sel.start, sel.end);
    // A clip crossing the selection's edge (E1, N17): Delete trims it there, or cuts the middle out
    // of a clip the selection lies inside (`prepareDeleteRange`, with the settings' editing policy);
    // 0 over one clip splits it at the selection's edges inside it and deactivates the part inside,
    // one batch.
    if (!deactivate && !selected.empty()) {
        const edit_plan::Options options{view.root.editRate(), edit_plan::capturePolicy(view.root.commandSettings())};
        if (options.policy.automationFollowsClips || content.crossing > 0) {
            const clip_edit::RangeSelection range{selected, {0, std::min(sel.start, sel.end)}, {0, std::max(sel.start, sel.end)}};
            auto prepared = clip_edit::prepareDeleteRange(view.root.editStore(), range, options);
            if (prepared.ok) {
                if (prepared.requests.empty()) {
                    view.root.say("There is nothing in the selection to delete.");
                    return false;
                }
                if (content.crossing == 0 && !content.inside.empty())
                    prepared.requests.front().label = content.inside.size() == 1 ? "Delete Clip" : "Delete Clips";
                if (!view.root.commitEdit(std::move(prepared)))
                    return false;
                view.changed();
                return true;
            }
            if (!canDeleteWholeClips(options.policy, prepared.error))
                return view.root.commitEdit(std::move(prepared));
            if (content.crossing > 0) {
                const auto why = "The clips that cross the selection stay whole: the engine will not trim them here (" +
                                 prepared.error + ").";
                auto whole = deleteRange(current->tracks, selected, sel.start, sel.end);
                if (whole.ops.empty()) {
                    view.root.say(why);
                    return false;
                }
                if (!view.root.submitEdits(std::move(whole.ops)))
                    return false;
                view.changed();
                view.root.say(why);
                return true;
            }
        }
    }
    if (deactivate)
        if (const auto split = edgeSplit(content, sel.start, sel.end)) {
            const auto right = audio_drop_detail::newClipId(*current);
            const edit_plan::Options options{view.root.editRate(), edit_plan::capturePolicy(view.root.commandSettings())};
            // Two cuts: the middle piece is `right`, the last one the next identity.
            auto prepared = split->second != 0
                                ? clip_edit::prepareSplit(view.root.editStore(), split->clip, right, right + 1,
                                                          clip_edit::TimePoint{0, split->at},
                                                          clip_edit::TimePoint{0, split->second}, options)
                                : clip_edit::prepareSplit(view.root.editStore(), split->clip, right,
                                                          clip_edit::TimePoint{0, split->at}, options);
            const auto inside = split->second != 0 || split->insideIsRight ? right : split->clip;
            // 0 toggles, as on whole clips: a clip already deactivated has its inside part activated.
            bool wasOff = false;
            for (const auto *c : content.crossers)
                if (c->id == split->clip)
                    wasOff = c->muted;
            auto mute = track_edits_detail::op("clip.setMute", {{"id", inside}, {"muted", !wasOff}},
                                               wasOff ? "Activate Clip" : "Deactivate Clip");
            mute.targetKind = "clip";
            mute.targetId = inside;
            if (!view.root.commitEdit(std::move(prepared), std::move(mute)))
                return false;
            view.changed();
            return true;
        }
    const auto note = rangeNote(current->tracks, selected, sel.start, sel.end);
    auto edit = deactivate ? deactivateRange(current->tracks, selected, sel.start, sel.end)
                           : deleteRange(current->tracks, selected, sel.start, sel.end);
    if (!edit.refusal.empty()) {
        view.root.say(edit.refusal);
        return false;
    }
    if (!view.root.submitEdits(std::move(edit.ops)))
        return false;
    view.changed();
    if (!note.empty())
        view.root.say(note);
    return true;
}
bool ArrangementCanvas::editMaterialSelection(bool deactivate) {
    auto &sel = view.geometry.selection;
    if (sel.clip == 0)
        return sel.start != sel.end && rangeEdit(deactivate);
    const auto current = view.root.current();
    if (!current)
        return false;
    const auto ids = view.geometry.selectedClips();
    auto edit = deactivate ? deactivateClips(current->tracks, ids) : deleteClips(current->tracks, ids);
    if (!edit.refusal.empty()) {
        view.root.say(std::move(edit.refusal));
        return false;
    }
    if (!deactivate && !edit.ops.empty()) {
        const edit_plan::Options options{view.root.editRate(), edit_plan::capturePolicy(view.root.commandSettings())};
        if (options.policy.automationFollowsClips) {
            std::vector<std::int64_t> present;
            for (const auto &op : edit.ops)
                present.push_back(op.payload.at("id").get<std::int64_t>());
            auto prepared = edit_plan::prepareDelete(view.root.editStore(), present, options);
            if (prepared.ok || !canDeleteWholeClips(options.policy, prepared.error)) {
                if (!prepared.requests.empty())
                    prepared.requests.front().label = edit.ops.front().label;
                if (!view.root.commitEdit(std::move(prepared)))
                    return false;
                edit.ops.clear();
            }
        }
    }
    if (!edit.ops.empty() && !view.root.submitEdits(std::move(edit.ops)))
        return false;
    if (!deactivate) {
        sel.insert = sel.start;
        sel.clearMaterial();
        view.changed();
    }
    return true;
}
bool ArrangementCanvas::moveOntoReturn(const engine::TrackNode *target) const {
    if (!target || target->kind != "return" || copying_ || !view.geometry.selection.pickedClips.empty())
        return false;
    const auto *source = view.reader().findTrack(movingSource_);
    return source && source->kind == "audio";
}
bool ArrangementCanvas::inEmptyTrackArea(juce::Point<int> point) const {
    if (!getLocalBounds().contains(point))
        return false;
    const auto &geometry = view.geometry;
    const auto &reader = view.reader();
    const auto rows = geometry.rows(reader);
    const int bottom = geometry.footStart(rows) < rows.size() ? geometry.footTop(reader) - 2 : getHeight();
    return point.y >= geometry.tracksHeight(reader) - geometry.scrollY && point.y < bottom;
}
void ArrangementCanvas::addTrackInEmptyArea(juce::Point<int> where) {
    if (view.root.editStore().readOnly()) {
        view.root.say("The project is read-only.");
        return;
    }
    const auto add = [safe = SafePointer<ArrangementCanvas>(this)](const std::string &type, bool remember) {
        if (!safe)
            return;
        auto &root = safe->view.root;
        const bool inserted = type == "FX Channel" ? root.command(AppCommands::InsertReturnTrack)
                                                    : root.insertTrack(type == "MIDI Track", 0);
        if (inserted && remember && safe) {
            auto &preferences = root.commands().writableSettings();
            std::string why;
            if (!preferences.set(settings::kEmptyArrangementTrackKey, type, {}, why) || !preferences.save(why))
                root.say("The track type could not be remembered: " + why);
        }
    };
    const auto choice = view.root.commandSettings().get(settings::kEmptyArrangementTrackKey).get<std::string>();
    if (choice != "Ask") {
        add(choice, false);
        return;
    }
    juce::PopupMenu menu;
    for (const auto *type : {"MIDI Track", "Audio Track", "FX Channel"})
        menu.addItem(type, [add, type] { add(type, true); });
    view.presentContextMenu(where, false, nullptr, std::move(menu));
}
void ArrangementCanvas::mouseDoubleClick(const juce::MouseEvent &e) {
    if (e.mods == juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) && clipVolumeCurveButtonAt(e.getPosition()))
        return;
    if (curvePress_ || curveShapePress_)
        return; // the curve's own double-click removed a point, or a handle took the press
    if (emptyTrackDoubleClicked_)
        return;
    if (const auto bounds = automationTransformBounds(); bounds && automationTransformHandleAt(*bounds, e.position))
        return;
    const bool releasedInEmpty = inEmptyTrackArea(e.getPosition());
    const bool pressedInEmpty = inEmptyTrackArea(e.getMouseDownPosition());
    if (releasedInEmpty || pressedInEmpty) {
        if (std::exchange(emptyTrackClick_, false) && releasedInEmpty && pressedInEmpty &&
            e.mods == juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)) {
            emptyTrackDoubleClicked_ = true;
            addTrackInEmptyArea(e.getScreenPosition());
        }
        return;
    }
    // Live: a double-click on a clip opens it in the Clip View (manual 8).
    if (e.mods.isPopupMenu() || view.geometry.takeLaneAt(view.reader(), e.y) ||
        view.geometry.takeLaneFooterAt(view.reader(), e.y))
        return;
    // A double-click on a fade's line or its handles opens the fade editor (sheet fades-1, 3), for the
    // selected clips with it; elsewhere on the clip, the clip opens in the Clip View, as in Live.
    for (const auto &b : clipBodies()) {
        const auto &c = *b.clip;
        if (!c.audio || e.position.x < b.left - kFadeLineHitPixels || e.position.x >= b.right + kFadeLineHitPixels ||
            e.position.y < b.top - kFadeLineHitPixels || e.position.y >= b.bottom + kFadeLineHitPixels)
            continue;
        const auto fade = fadeLineAt(e.position);
        if (!fade)
            break;
        auto clips = view.geometry.selectedClips();
        if (std::ranges::find(clips, c.id) == clips.end())
            clips = {c.id};
        std::erase(clips, c.id);
        clips.insert(clips.begin(), c.id); // the clip clicked gives the curve the editor starts from
        view.showFadeEditor(std::move(clips), *fade, view.geometry.tick(e.position.x));
        return;
    }
    // A breakpoint's hit slop does not cover a clip title.
    std::int64_t titleTrack = 0;
    ResizeEdge titleEdge = ResizeEdge::None;
    if (view.root.automationMode() && barAt(e.x, e.y, titleTrack, titleEdge) == nullptr) {
        const auto transform = automationTransformBounds();
        if (view.root.drawMode() || ignoringAutomationClick_ || automationPointAt(e.position) ||
            (transform && automationTransformHandleAt(*transform, e.position)))
            return;
        if (e.mods.withoutMouseButtons() == juce::ModifierKeys(juce::ModifierKeys::altModifier)) {
            if (const auto segment = automationSegmentAt(e.position, kAutomationCurveHitPixels);
                segment && !segment->held && segment->diagonal) {
                const auto shape = static_cast<std::uint8_t>(engine::CurveShape::Linear);
                commitAutomationCurve(segment->left, segment->right.point, shape, 0.f);
                return;
            }
        }
        if (!e.mods.withoutMouseButtons().isAnyModifierKeyDown()) {
            if (const auto segment = automationSegmentAt(e.position, 4.f)) {
                const auto raw = std::max<std::int64_t>(0, view.geometry.tick(e.position.x));
                const auto tick = view.snaps(e.mods) ? view.geometry.snap(raw, false) : raw;
                addAutomationKnotAt(segment->body.track->id, segment->body.target, tick);
                return;
            }
        }
        // Elsewhere on a lane a double-click is the envelope's too: off the line it adds a breakpoint
        // there (manual 25.5.2). On an unauthored extension the first press placed the point.
        for (const auto &body : laneBodies())
            if (e.position.y >= body.top && e.position.y <= body.bottom && !e.mods.isShiftDown() && !e.mods.isCommandDown()) {
                if (!automationLineAt(e.position)) {
                    const auto raw = std::max<std::int64_t>(0, view.geometry.tick(e.position.x));
                    const auto &target = body.target;
                    const auto value = automationValue(e.position.y, automationRange(target), body.top, body.scaleBottom);
                    const auto tick = view.snaps(e.mods) ? view.geometry.snap(raw, false) : raw;
                    if (view.root.addAutomationPoint(body.track->id, target, tick, value)) {
                        chooseAddedAutomationPoint(body.track->id, target, tick);
                        showAutomationValue(target,writtenAutomationValue(target,value),e.position);
                    }
                }
                return;
            }
    }
    const auto *t = view.geometry.trackAt(view.reader(), e.y);
    const auto *c = t != nullptr ? view.geometry.hit(*t, view.geometry.tick(e.x)) : nullptr;
    if (c == nullptr) {
        // On an empty part of a MIDI track's lane it makes a clip of the bar under the pointer and
        // opens it (Live 12 makes a clip on a double-click there; its length is to be measured).
        if (t == nullptr || !isMidiTrack(*t) || view.geometry.meters == nullptr)
            return;
        const auto bar = view.geometry.barHolding(view.geometry.tick(e.x));
        if (view.root.insertMidiClips({t->id}, bar.start, bar.end))
            view.root.showClipView();
        return;
    }
    if (view.geometry.selection.clip != c->id)
        view.selectClip(t->id, c->id);
    view.root.showClipView();
}
std::optional<ArrangementCanvas::AutomationLaneKey> ArrangementCanvas::automationKeyboardLane() const {
    if (view.root.drawMode() || selectedFade_ || fadeDrag_ || resizing_ != 0 || moving_ != 0)
        return std::nullopt;
    return automationEditingLane();
}

std::optional<ArrangementCanvas::AutomationLaneKey> ArrangementCanvas::automationEditingLane() const {
    if (!view.root.automationMode() || view.loopSelected || view.selectedLocator != 0 || view.selectedMeter >= 0)
        return std::nullopt;
    if (automationStroke_ && !automationStroke_->cancelled)
        return AutomationLaneKey{automationStroke_->track, automationStroke_->target};
    if (automationAddDragIsCurrent())
        return AutomationLaneKey{automationAddDrag_->track, automationAddDrag_->target};
    if (chosenPoint_ && automationPickIsCurrent(*chosenPoint_))
        return AutomationLaneKey{chosenPoint_->track, chosenPoint_->target};
    if (view.geometry.selection.clip != 0 || !view.geometry.selection.pickedClips.empty())
        return std::nullopt;
    if (keyboardAutomationLane_ && view.root.automationTargetShown(keyboardAutomationLane_->first,
                                                                  keyboardAutomationLane_->second))
        return keyboardAutomationLane_;
    if (hasAutomationSelection() && automationSelectionAnchor_ &&
        view.root.automationTargetShown(automationSelectionAnchor_->first, automationSelectionAnchor_->second))
        return automationSelectionAnchor_;
    const auto track = view.geometry.selection.track;
    if (track != 0 && view.root.automationOverlayShown(track)) {
        auto target = view.root.automationTarget(track);
        if (view.root.automationTargetShown(track, target))
            return AutomationLaneKey{track, std::move(target)};
    }
    if (track != 0 && view.root.automationLanesExpanded(track))
        for (const auto &lane : view.root.additionalAutomationLanes(track))
            if (view.root.automationTargetShown(track, lane.target))
                return AutomationLaneKey{track, lane.target};
    return std::nullopt;
}

bool ArrangementCanvas::addAutomationKnotAt(std::int64_t track, const AutomationTarget &target, std::int64_t tick) {
    const auto snapshot = view.root.current();
    const auto data = snapshot ? envelopeOf(*snapshot, target).data : nullptr;
    if (!data || data->points.empty() ||
        std::ranges::binary_search(data->points, tick, {}, &engine::AutomationPointNode::time))
        return false;
    // Keep the curve on both sides of a split. A snap beyond the ends gets the held value.
    if (tick > data->points.front().time && tick < data->points.back().time) {
        if (!view.root.insertAutomationKnot(track, target, tick))
            return false;
    } else {
        const auto value = envelopeValue(*data, tick, target.stepped, automationFloor(target));
        if (!value || !view.root.addAutomationPoint(track, target, tick, *value))
            return false;
    }
    chooseAddedAutomationPoint(track, target, tick);
    return true;
}

void ArrangementCanvas::chooseAddedAutomationPoint(std::int64_t track, const AutomationTarget &target,
                                                   std::int64_t tick) {
    focusAutomationKeyboardLane({track, target}, tick);
    if (const auto snapshot = view.root.current())
        if (const auto envelope = envelopeOf(*snapshot, target); envelope.lane && envelope.data)
            for (const auto &point : envelope.data->points)
                if (point.time == tick && (!chosenPoint_ || point.id > chosenPoint_->point))
                    chosenPoint_ = AutomationPick{track, point.id, target, envelope.lane->id, envelope.data->id};
    repaint();
}

void ArrangementCanvas::focusAutomationKeyboardLane(const AutomationLaneKey &lane, std::int64_t tick,
                                                      std::optional<AutomationPick> focused) {
    clearAutomationSelection();
    chosenSegment_.reset();
    chosenPoint_.reset();
    auto &geo = view.geometry;
    auto &selection = geo.selection;
    selection = {};
    selection.track = lane.first;
    selection.insert = selection.start = selection.end = tick;
    selection.marked = true;
    automationSelectionAnchor_ = lane;
    automationSelectionTargets_.push_back(lane);
    automationSelection_ = selection;
    keyboardAutomationLane_ = lane;
    keyboardAutomationFocus_ = std::move(focused);
    geo.reveal(view.reader(), lane.first, false);
    const auto x = geo.x(tick);
    if (x < 0 || x >= getWidth())
        geo.pan(x - getWidth() / 2.);
    view.changed();
    const auto current = view.root.current();
    if (!current)
        return;
    const auto envelope = envelopeOf(*current, lane.second);
    double value = view.root.automationCurrent(lane.second);
    if (envelope.data)
        value = envelopeValue(*envelope.data, tick, lane.second.stepped, automationFloor(lane.second)).value_or(value);
    for (const auto &line : laneBodies())
        if (line.track->id == lane.first && line.target == lane.second) {
            showAutomationValue(lane.second, value,
                {static_cast<float>(geo.x(tick)), automationY(value, automationRange(lane.second), line.top, line.scaleBottom)});
            break;
        }
}

bool ArrangementCanvas::navigateAutomationWithAlt(const juce::KeyPress &key, const AutomationLaneKey &lane) {
    const auto mods = key.getModifiers();
    if (!mods.isAltDown() || mods.isCommandDown() || mods.isCtrlDown())
        return false;
    const auto code = key.getKeyCode();
    const bool horizontal = code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey;
    const bool vertical = code == juce::KeyPress::upKey || code == juce::KeyPress::downKey;
    if ((!horizontal && !vertical) || (horizontal && mods.isShiftDown()))
        return false;

    const auto current = view.root.current();
    const auto &[track, target] = lane;
    if (!current || !view.root.automationTargetShown(track, target))
        return false;

    const auto marker = view.geometry.selection.insert;
    if (horizontal) {
        const auto envelope = envelopeOf(*current, target);
        if (!editableEnvelope(envelope) || !envelope.lane || !envelope.data)
            return true;
        const auto &points = envelope.data->points;
        const auto firstAfter = [&](auto first, std::int64_t tick) {
            return std::upper_bound(first, points.end(), tick, [](auto time, const auto &point) {
                return time < point.time;
            });
        };
        // Step by distinct times. At coincident points, focus the last stored
        // point at that time, which is the value the envelope plays there.
        auto point = points.begin();
        if (code == juce::KeyPress::rightKey) {
            point = firstAfter(points.begin(), marker);
            if (point == points.end())
                return true;
            point = firstAfter(point, point->time);
        } else {
            point = std::lower_bound(points.begin(), points.end(), marker, [](const auto &entry, auto time) {
                return entry.time < time;
            });
            if (point == points.begin())
                return true;
        }
        --point;
        focusAutomationKeyboardLane({track, target}, point->time,
            AutomationPick{track, point->id, target, envelope.lane->id, envelope.data->id});
        return true;
    }

    const auto choices = view.root.automationChoices(track);
    if (choices.empty())
        return true;
    auto candidate = std::find(choices.begin(), choices.end(), target);
    // Retain the chooser order, including the position of a current target
    // that Alt alone would skip because it has no arrangement points.
    for (std::size_t step = 0; step < choices.size(); ++step) {
        if (code == juce::KeyPress::downKey) {
            if (candidate == choices.end() || ++candidate == choices.end())
                candidate = choices.begin();
        } else {
            if (candidate == choices.begin())
                candidate = choices.end();
            --candidate;
        }
        if (*candidate == target)
            return true;
        const auto envelope = envelopeOf(*current, *candidate);
        if (!editableEnvelope(envelope) || (!mods.isShiftDown() && (!envelope.data || envelope.data->points.empty())))
            continue;

        if (!view.root.automationTargetShown(track, *candidate))
            view.root.showAutomation(track, *candidate);
        if (view.root.automationTargetShown(track, *candidate)) {
            focusAutomationKeyboardLane({track, *candidate}, marker);
            break;
        }
    }
    return true;
}

bool ArrangementCanvas::automationKeyPressed(const juce::KeyPress &key) {
    const auto lane = automationKeyboardLane();
    if (!lane)
        return false;
    if (navigateAutomationWithAlt(key, *lane))
        return true;
    if (view.geometry.selection.start != view.geometry.selection.end && !chosenPoint_)
        return false;
    const auto mods = key.getModifiers();
    if (mods.isAltDown() || mods.isCommandDown() || mods.isCtrlDown())
        return false;

    const auto current = view.root.current();
    const auto track = lane->first;
    const auto &target = lane->second;
    if (!current)
        return false;
    const auto envelope = envelopeOf(*current, target);
    if (!editableEnvelope(envelope))
        return false;

    const auto code = key.getKeyCode();
    const auto marker = view.geometry.selection.insert;
    const auto makeAddress = [&](std::int64_t tick, const engine::AutomationPointNode *point) {
        AutomationValueAddress address;
        address.target = target;
        address.track = track;
        address.lane = envelope.lane ? envelope.lane->id : 0;
        address.data = envelope.data ? envelope.data->id : 0;
        address.tick = tick;
        if (point) {
            address.point = point->id;
            address.value = point->value;
        } else {
            address.value = view.root.automationCurrent(target);
            if (envelope.data)
                address.value = envelopeValue(*envelope.data, tick, target.stepped, automationFloor(target)).value_or(address.value);
        }
        const auto x = static_cast<float>(view.geometry.x(tick));
        auto y = static_cast<float>(getHeight()) / 2;
        for (const auto &row : laneBodies())
            if (row.track->id == track && row.target == target) {
                y = automationY(address.value, automationRange(target), row.top, row.scaleBottom);
                break;
            }
        address.anchor = juce::Point<float>{x, y}.roundToInt();
        return address;
    };
    const auto selectPoint = [&](const engine::AutomationPointNode &point) {
        focusAutomationKeyboardLane(*lane, point.time);
        chosenPoint_ = AutomationPick{track, point.id, target, envelope.lane->id, envelope.data->id};
        repaint();
    };
    const auto *points = envelope.data ? &envelope.data->points : nullptr;
    const engine::AutomationPointNode *selected = nullptr;
    if (points && envelope.lane && chosenPoint_ && chosenPoint_->track == track && chosenPoint_->target == target &&
        chosenPoint_->lane == envelope.lane->id && chosenPoint_->data == envelope.data->id) {
        const auto point = std::find_if(points->begin(), points->end(), [&](const auto &entry) {
            return entry.id == chosenPoint_->point;
        });
        if (point != points->end())
            selected = &*point;
    }

    if (code == juce::KeyPress::escapeKey && (keyboardAutomationDraft_ || selected)) {
        keyboardAutomationDraft_.reset();
        keyboardAutomationFocus_.reset();
        chosenPoint_.reset();
        clearAutomationValueReadout();
        repaint();
        return true;
    }
    if (code == juce::KeyPress::tabKey && selected) {
        const auto offset = selected - points->data();
        if (mods.isShiftDown() && offset > 0)
            selectPoint((*points)[static_cast<std::size_t>(offset - 1)]);
        else if (!mods.isShiftDown() && static_cast<std::size_t>(offset + 1) < points->size())
            selectPoint((*points)[static_cast<std::size_t>(offset + 1)]);
        return true;
    }
    if (code == juce::KeyPress::returnKey && !mods.isShiftDown()) {
        if (keyboardAutomationDraft_) {
            const auto draft = *keyboardAutomationDraft_;
            if (!resolveAutomationValue(draft.address, envelope)) {
                keyboardAutomationDraft_.reset();
                chosenPoint_.reset();
                view.root.say("That automation point or lane changed. Select it again.");
                repaint();
                return true;
            }
            const bool written = draft.address.point
                ? view.root.moveAutomationPoint(track, target, *draft.address.point, draft.tick, draft.value, true)
                : view.root.addAutomationPoint(track, target, draft.tick, draft.value, true);
            if (written)
                focusAutomationKeyboardLane(*lane, draft.tick);
            return true;
        }
        if (selected) {
            chosenPoint_.reset();
            repaint();
            return true;
        }
        if (points) {
            const auto after = std::upper_bound(points->begin(), points->end(), marker, [](auto tick, const auto &point) {
                return tick < point.time;
            });
            if (after != points->begin() && (after - 1)->time == marker) {
                selectPoint(*(after - 1));
                return true;
            }
        }
        const auto address = makeAddress(marker, nullptr);
        focusAutomationKeyboardLane(*lane, marker);
        keyboardAutomationDraft_ = KeyboardAutomationDraft{address, marker, address.value};
        repaint();
        return true;
    }

    if (const auto character = valueEntryStart(key); character != 0 && (keyboardAutomationDraft_ || selected)) {
        auto address = keyboardAutomationDraft_ ? keyboardAutomationDraft_->address : makeAddress(selected->time, selected);
        if (keyboardAutomationDraft_ && !address.point)
            address.tick = keyboardAutomationDraft_->tick;
        beginAutomationValueEdit(address);
        if (automationValueEditor_.isVisible()) {
            keyboardValueEditing_ = true;
            automationValueEditor_.setText(juce::String::charToString(character), false);
            automationValueEditor_.setCaretPosition(1);
        }
        return true;
    }

    if (keyboardAutomationDraft_ && !keyboardAutomationDraft_->address.point &&
        view.root.commands().manager.getKeyMappings()->findCommandForKeyPress(key) == AppCommands::DeleteTrack) {
        keyboardAutomationDraft_.reset();
        repaint();
        return true;
    }
    const bool vertical = code == juce::KeyPress::upKey || code == juce::KeyPress::downKey;
    const bool horizontal = code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey;
    if (!mods.isShiftDown() && vertical && (keyboardAutomationDraft_ || selected)) {
        if (!keyboardAutomationDraft_)
            keyboardAutomationDraft_ = KeyboardAutomationDraft{makeAddress(selected->time, selected), selected->time, selected->value};
        auto &draft = *keyboardAutomationDraft_;
        constexpr double kAutomationKeyboardValueStep = .01;
        const auto range = automationRange(target);
        const auto step = range.stepped && range.stepCount > 1 ? 1.0 / (range.stepCount - 1)
                                                               : kAutomationKeyboardValueStep;
        const auto delta = (code == juce::KeyPress::upKey ? 1. : -1.) * step;
        if (envelope.lane)
            draft.value = automationDragValue(*envelope.lane, target, draft.value, delta);
        else
            draft.value = writtenAutomationValue(target, automationLevelValue(range, automationLevel(range, draft.value) + delta));
        showAutomationValue(target, draft.value, makeAddress(draft.tick, nullptr).anchor.toFloat());
        return true;
    }
    if (!mods.isShiftDown() && horizontal && keyboardAutomationDraft_ && !keyboardAutomationDraft_->address.point) {
        auto &draft = *keyboardAutomationDraft_;
        draft.tick = view.geometry.nextGridLine(draft.tick, code == juce::KeyPress::rightKey);
        selectAutomationSpan(draft.tick, draft.tick);
        showAutomationValue(target, draft.value, makeAddress(draft.tick, nullptr).anchor.toFloat());
        return true;
    }
    if (!mods.isShiftDown() && horizontal && !selected) {
        const auto tick = view.geometry.nextGridLine(marker, code == juce::KeyPress::rightKey);
        focusAutomationKeyboardLane(*lane, tick);
        return true;
    }
    return false;
}

bool ArrangementCanvas::deleteSelectedHandle() {
    // Delete takes the chosen breakpoint away (Automation Mode).
    if (chosenPoint_ && !view.geometry.foldedTracks.contains(chosenPoint_->track) && view.root.automationMode() &&
        !view.loopSelected && view.selectedLocator == 0 && view.selectedMeter < 0) {
        const auto chosen = *chosenPoint_;
        chosenPoint_.reset();
        keyboardAutomationDraft_.reset();
        clearAutomationValueReadout();
        if (automationPickIsCurrent(chosen))
            view.root.deleteAutomationPoint(chosen.track, chosen.target, chosen.point);
        repaint();
        return true;
    }
    // Delete with a fade's handle chosen deletes that fade (manual 6.8): to nothing, or back to the
    // 4 ms default fade while Create Fades on Clip Edges is on (ADR-0283 d9; off by default, ADR-0132 d6).
    if (selectedFade_) {
        // Only while that fade's clip is still what is chosen, nothing else is (a locator, a marker,
        // the brace), and the fade has a length; else Delete is the selection's, as without one.
        const auto h = *selectedFade_;
        selectedFade_.reset();
        const engine::ClipNode *clip = nullptr;
        for (const auto &t : view.reader().tracks()) {
            if (!t || !view.geometry.shown(t->id))
                continue;
            const auto found = std::ranges::find_if(t->clips, [&](const auto &c) { return c && c->id == h.clip; });
            if (found != t->clips.end()) {
                clip = found->get();
                break;
            }
        }
        const bool stillChosen = clip != nullptr && view.geometry.clipSelected(h.clip) && !view.loopSelected &&
                                 view.selectedLocator == 0 && view.selectedMeter < 0;
        // With the switch on, a fade of no length is the default fade's too: Delete restores it.
        const bool edgeFades = stillChosen && edit_plan::capturePolicy(view.root.commandSettings()).edgeFades;
        if (stillChosen && (edgeFades || (h.in ? clip->fadeInTicks : clip->fadeOutTicks) > 0)) {
            if (edgeFades) {
                auto prepared = clip_edit::prepareDefaultFade(view.root.editStore(), h.clip, h.in);
                // Already the default: nothing changes, and the key is still the fade's, not the clip's.
                if (prepared.ok && (prepared.requests.empty() || view.root.commitEdit(std::move(prepared)))) {
                    view.changed();
                    return true;
                }
            } else if (const auto current = view.root.current()) {
                auto edit = dragFades(current->tracks, {h.clip}, h.in, std::int64_t{0}, std::nullopt);
                for (auto &op : edit.ops)
                    op.label = "Delete Fade";
                if (!edit.ops.empty() && view.root.submitEdits(std::move(edit.ops))) {
                    view.changed();
                    return true;
                }
            }
        }
    }
    return false;
}
bool ArrangementCanvas::automationShortcut(const juce::KeyPress &key) {
    // Manual 41.5: Alt restricts the edit to the selected envelope. In a clip
    // the same Delete chord still belongs to fades and crossfades.
    if (!hasAutomationSelection() || automationValueAddress_ ||
        key.getModifiers().getRawFlags() != (juce::ModifierKeys::commandModifier | juce::ModifierKeys::altModifier))
        return false;
    using Edit = AdiRootComponent::ClipCommand;
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
        view.root.deleteAutomationRange();
    else if (code == 'C' || code == 'c')
        view.root.clipClipboard(Edit::Copy);
    else if (code == 'X' || code == 'x')
        view.root.clipClipboard(Edit::Cut);
    else if (code == 'V' || code == 'v')
        view.root.clipClipboard(Edit::Paste);
    else if (code == 'D' || code == 'd')
        view.root.clipClipboard(Edit::Duplicate);
    else
        return false;
    return true;
}
bool ArrangementCanvas::keyPressed(const juce::KeyPress &pressed) {
    const auto normalizedTake = nonLatinShortcutFallback(pressed);
    if (automationShortcut(normalizedTake))
        return true;
    const auto *mappings = view.root.commands().manager.getKeyMappings();
    auto command = mappings->findCommandForKeyPress(pressed);
    if (command == 0 && normalizedTake != pressed)
        command = mappings->findCommandForKeyPress(normalizedTake);
    if (command == AppCommands::ShowTakeLanes || command == AppCommands::InsertTakeLane)
        return view.root.keyPressed(pressed);
    const auto takeKey = normalizedTake.getKeyCode();
    const auto takeMods = normalizedTake.getModifiers();
    if (curveDrag_ && takeKey == juce::KeyPress::escapeKey) {
        curveDrag_->cancelled = true; // the release then changes nothing
        repaint();
        return true;
    }
    if (curveShapeDrag_ && takeKey == juce::KeyPress::escapeKey) {
        curveShapeDrag_->cancelled = true; // the release then changes nothing
        repaint();
        return true;
    }
    // ADR-0273 d20, reading, his to strike. Consume the held gesture through mouse-up.
    if (fadeDrag_ && takeKey == juce::KeyPress::escapeKey) {
        fadeDragCancelled_ = true;
        fadeDragTargets_.clear();
        clearFadeDragCount();
        repaint();
        return true;
    }
    if (takeKey == juce::KeyPress::escapeKey && view.scrub.cancelDrag())
        return true;
    // The chooser beside the pointer (sheet fades-1, 2): with the button held, its number key picks a relation.
    const auto fadeKey = isShiftedDigitKey(normalizedTake) ? stripShiftForDigit(normalizedTake) : normalizedTake;
    const auto fadeCode = fadeKey.getKeyCode();
    const auto fadeMods = fadeKey.getModifiers();
    if (fadeDrag_ && !fadeDragCancelled_ && !fadeDrag_->curve && fadeDragAudioClips_ >= 2 &&
        !fadeMods.withoutMouseButtons().isAnyModifierKeyDown() && fadeCode >= '1' &&
        fadeCode < '1' + static_cast<int>(kFadeSharing.size())) {
        fadeDragPicked_ = kFadeSharing[static_cast<std::size_t>(fadeCode - '1')].first;
        planHeldFadeDrag();
        return true;
    }
    if (view.takeSelection && !takeMods.isAnyModifierKeyDown()) {
        if (takeKey == 't' || takeKey == 'T')
            return view.toggleTakeAudition(view.takeSelection->track, view.takeSelection->lane);
        if (takeKey == juce::KeyPress::returnKey)
            return view.copyTakeSelectionToMain();
        if (takeKey == juce::KeyPress::escapeKey) {
            view.releaseTakeSelection();
            return true;
        }
        if (takeKey == juce::KeyPress::deleteKey || takeKey == juce::KeyPress::backspaceKey || takeKey == '0')
            return true;
    }
    if (view.root.playComputerMidiKey(pressed))
        return true;
    const auto k = nonLatinShortcutFallback(view.root.computerMidiShortcut(pressed));
    const auto code = k.getKeyCode();
    const auto mods = k.getModifiers();
    if (rangeDrag_ && code == juce::KeyPress::escapeKey) {
        // Keep consuming this gesture until the held button is released.
        rangeDrag_->cancelled = true;
        repaint();
        return true;
    }
    if (automationAddDrag_ && code == juce::KeyPress::escapeKey) {
        cancelAutomationAddDrag();
        return true;
    }
    if (automationTransformDrag_ && code == juce::KeyPress::escapeKey) {
        automationTransformDrag_->cancelled = true;
        repaint();
        return true;
    }
    if (automationCurveDrag_ && code == juce::KeyPress::escapeKey) {
        automationCurveDrag_->cancelled = true;
        repaint();
        return true;
    }
    if (pointDrag_ && code == juce::KeyPress::escapeKey) {
        pointDrag_.reset();
        chosenPoint_.reset();
        contextMenuPress_ = true; // consume the cancelled press through mouse-up
        clearAutomationValueReadout();
        repaint();
        return true;
    }
    if (automationDrag_ && code == juce::KeyPress::escapeKey) {
        automationDrag_->cancelled = true;
        repaint();
        return true;
    }
    if (automationStroke_ && code == juce::KeyPress::escapeKey) {
        automationStroke_->cancelled = true;
        repaint();
        return true;
    }
    if (automationKeyPressed(k))
        return true;
    auto mapped = mappings->findCommandForKeyPress(k);
    if (mapped == 0 && isShiftedDigitKey(k))
        mapped = mappings->findCommandForKeyPress(stripShiftForDigit(k));
    const bool isDelete = mapped == AppCommands::DeleteTrack;
    const bool isDeactivate = mapped == AppCommands::DeactivateSelected;
    if (isDelete && deleteSelectedHandle())
        return true;
    auto &sel = view.geometry.selection;
    // F held shows every audio clip's fade handles (manual 6.8).
    if ((code == 'f' || code == 'F') && !mods.isAnyModifierKeyDown()) {
        showFadesKey_ = pressed.getKeyCode();
        if (!showFades) {
            showFades = true;
            repaint();
        }
        return true;
    }
    // The arrows move the active edge by the grid. Enter keeps it as one undo step; Escape cancels.
    if (keyResizing()) {
        if ((code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) && !mods.isAnyModifierKeyDown()) {
            const auto step = std::max<std::int64_t>(
                1, static_cast<std::int64_t>(view.geometry.gridQuarters() * textproj::kPPQ));
            const auto edge = resizeEdge_ == ResizeEdge::Left ? resizeStart_ + resizeFrom_ - resizeLength_
                                                               : resizeStart_ + resizedLength();
            resizeTo(view.geometry.nextGridLine(edge, code == juce::KeyPress::rightKey), step);
            repaint();
            announce("Length " + juce::String(static_cast<double>(resizedLength()) / textproj::kPPQ, 2) + " beats");
            return true;
        }
        keyResize_ = false;
        repaint();
        if (code == juce::KeyPress::returnKey) {
            if (const auto tick = commitResize())
                sel.insert = sel.start = sel.end = *tick;
            view.changed();
            announce(spokenSelection());
            return true;
        }
        resizing_ = 0;
        if (code == juce::KeyPress::escapeKey) {
            announce("Resize cancelled");
            return true;
        }
    }
    if (k == juce::KeyPress(juce::KeyPress::F10Key, juce::ModifierKeys::shiftModifier, 0))
        return view.selectionMenu(false);
    if (k == juce::KeyPress::escapeKey && (moving_ != 0 || resizing_ != 0 || panning)) {
        moving_ = resizing_ = 0;
        panning = false;
        movingToNewTrack_ = false;
        contextMenuPress_ = true; // consume the cancelled drag through mouse-up
        repaint();
        return true;
    }
    if (k == juce::KeyPress::escapeKey && view.headers.focusSelected()) {
        chosenPoint_.reset();
        selectedFade_.reset();
        return true;
    }
    // U folds or unfolds the selected track; Alt+U unfolds every track.
    if (k == juce::KeyPress('u')) {
        view.toggleFold(sel.track);
        return true;
    }
    if (k == juce::KeyPress('u', juce::ModifierKeys::altModifier, 0)) {
        view.unfoldAll();
        return true;
    }
    // The selected loop brace's keys (manual 6.6, §42.8): left and right nudge it by the grid, up and
    // down move it by its length; with Ctrl/Cmd, left and right shorten or lengthen it by the grid,
    // up and down double or halve it.
    if (view.loopSelected && !mods.isShiftDown() && !mods.isAltDown() &&
        (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey || code == juce::KeyPress::upKey ||
         code == juce::KeyPress::downKey)) {
        const auto key = code == juce::KeyPress::leftKey    ? BraceKey::Left
                         : code == juce::KeyPress::rightKey ? BraceKey::Right
                         : code == juce::KeyPress::upKey    ? BraceKey::Up
                                                            : BraceKey::Down;
        if (view.root.braceKey(key, mods.isCommandDown()))
            view.selectLoop();
        return true;
    }
    // A selected locator (manual 6.4): left and right move it a grid line, Delete removes it.
    if (view.selectedLocator != 0 && !mods.isAnyModifierKeyDown() &&
        (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey)) {
        if (const auto *snapshot = view.reader().get())
            if (const auto locators = locatorsOf(*snapshot); const auto *l = locatorById(locators, view.selectedLocator))
                view.root.moveLocator(l->id, view.geometry.nextGridLine(l->pos, code == juce::KeyPress::rightKey));
        return true;
    }
    if (view.selectedLocator != 0 && isDelete) {
        view.root.deleteLocator(view.selectedLocator);
        view.repaint();
        return true;
    }
    // Left and right move a selected time signature marker by the grid (Live 12 manual 6.5).
    if (view.selectedMeter >= 0 && (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) &&
        !mods.isAnyModifierKeyDown()) {
        const auto from = view.selectedMeter;
        view.root.moveMeter(from, view.geometry.nextGridLine(from, code == juce::KeyPress::rightKey));
        return true;
    }
    const auto tracks = view.geometry.rows(view.reader());
    if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) {
        clearAutomationSelection();
        view.releaseTakeSelection();
        if (view.loopSelected || view.selectedLocator != 0 || view.selectedMeter >= 0) {
            view.loopSelected = false;
            view.selectedLocator = 0;
            view.selectedMeter = -1;
            view.repaint();
        }
        // Between the tracks shown, in the lanes' order: those the project view leaves out or a
        // folded group holds are passed over. At either end the selection stays; with none, it
        // goes to the first track shown. With Shift, the selection's far track moves instead, so the
        // selection reaches across tracks (Live 12 manual 6.9).
        const bool extend = mods.isShiftDown() && sel.track != 0;
        const auto at = tracks.find(extend && sel.toTrack != 0 ? sel.toTrack : sel.track);
        std::size_t to = tracks.size();
        if (at == tracks.size()) {
            for (std::size_t i = 0; i < tracks.size() && to == tracks.size(); ++i)
                if (view.geometry.shown(tracks[i].track->id))
                    to = i;
        } else if (code == juce::KeyPress::downKey) {
            for (std::size_t i = at + 1; i < tracks.size() && to == tracks.size(); ++i)
                if (view.geometry.shown(tracks[i].track->id))
                    to = i;
        } else {
            for (std::size_t i = at; i-- > 0 && to == tracks.size();)
                if (view.geometry.shown(tracks[i].track->id))
                    to = i;
        }
        if (to == tracks.size())
            to = at;
        if (to == tracks.size())
            return true;
        if (extend) {
            if (sel.start == sel.end)
                sel.start = sel.end = sel.insert;
            const auto far = tracks[to].track->id;
            sel.toTrack = far == sel.track ? 0 : far;
            sel.clip = 0;
            sel.pickedClips.clear();
            view.reveal(far);
            view.changed();
            announce(spokenSelection());
            return true;
        }
        sel.track = tracks[to].track->id;
        sel.toTrack = 0;
        sel.picked.clear();
        sel.clip = 0;
        sel.pickedClips.clear();
        view.reveal(sel.track);
        view.changed();
        return true;
    }
    if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
        if (arrow(code == juce::KeyPress::rightKey, mods))
            return true;
        return view.root.keyPressed(pressed);
    }
    // Enter at either edge starts a keyboard resize. At a shared boundary use the earlier clip.
    if (code == juce::KeyPress::returnKey && !mods.isAnyModifierKeyDown() && sel.start == sel.end && sel.marked)
        if (const auto *t = view.reader().findTrack(sel.track)) {
            const engine::ClipNode *clip = nullptr;
            auto edge = ResizeEdge::Left;
            for (const auto &c : t->clips) {
                if (sel.insert == c->posTicks + c->lengthTicks) {
                    clip = c.get();
                    edge = ResizeEdge::Right;
                    break;
                }
                if (sel.insert == c->posTicks)
                    clip = c.get();
            }
            if (clip) {
                beginResize(*clip, t->id, edge);
                keyResize_ = true;
                announce("Resizing " + describe(sel.track, clip->id) +
                         ". Left and right change its length; Enter keeps it, Esc cancels.");
                repaint();
                return true;
            }
        }
    // Delete on a selected time signature marker (Live 12 manual 6.5).
    if (view.selectedMeter >= 0 && isDelete) {
        view.root.deleteMeter(view.selectedMeter);
        return true;
    }
    if (hasAutomationSelection()) {
        if (isDelete) {
            view.root.deleteAutomationRange();
            return true;
        }
        if (isDeactivate)
            return true;
    }
    // Live's Delete, and 0 to deactivate (§6.9), on a time selection: every selected track's
    // material, as one undo step.
    if (isDelete || (isDeactivate && (sel.clip != 0 || sel.start != sel.end))) {
        editMaterialSelection(!isDelete);
        return true;
    }
    return view.root.keyPressed(pressed);
}
bool ArrangementCanvas::arrow(bool forward, const juce::ModifierKeys &mods) {
#if JUCE_MAC
    const bool edgeKey = mods.isAltDown(), other = mods.isCommandDown() || mods.isCtrlDown();
#else
    const bool edgeKey = mods.isCtrlDown(), other = mods.isAltDown();
#endif
    if (other)
        return false;
    view.releaseTakeSelection();
    if (view.loopSelected || view.selectedLocator != 0 || view.selectedMeter >= 0) {
        view.loopSelected = false;
        view.selectedLocator = 0;
        view.selectedMeter = -1;
        view.repaint();
    }
    auto &geo = view.geometry;
    auto &sel = geo.selection;
    const auto current = view.root.current();
    const auto *track = current ? current->findTrack(sel.track) : nullptr;
    if (hasAutomationSelection()) {
        if (mods.isShiftDown()) {
            const auto begin = sel.start == sel.end ? sel.insert : sel.start;
            const auto from = sel.start == sel.end ? sel.insert : sel.end;
            const auto end = edgeKey ? clipEdge(from, forward) : geo.nextGridLine(from, forward);
            view.follow(end, true);
            selectAutomationSpan(begin, end);
        } else {
            const auto from = sel.start == sel.end
                ? sel.insert
                : (forward ? std::max(sel.start, sel.end) : std::min(sel.start, sel.end));
            const auto at = edgeKey ? clipEdge(from, forward)
                                    : (sel.start == sel.end ? geo.nextGridLine(from, forward) : from);
            view.follow(at, true);
            selectAutomationSpan(at, at);
            view.locate();
        }
        view.root.linkLoopToSelection();
        announce(spokenSelection());
        return true;
    }
    if (mods.isShiftDown()) {
        // Shift selects from the insert marker, or moves the selection's far edge; a selection
        // that is exactly a clip selects that clip (§6.9).
        if (sel.start == sel.end)
            sel.start = sel.end = sel.insert;
        sel.end = edgeKey ? clipEdge(sel.end, forward) : geo.nextGridLine(sel.end, forward);
        view.follow(sel.end, true);
        sel.clip = 0;
        sel.pickedClips.clear();
        sel.marked = true;
        const auto lo = std::min(sel.start, sel.end), hi = std::max(sel.start, sel.end);
        if (track != nullptr)
            for (const auto &c : track->clips)
                if (c->posTicks == lo && c->posTicks + c->lengthTicks == hi)
                    sel.clip = c->id;
        view.changed();
        view.root.linkLoopToSelection();
        announce(sel.clip != 0 ? describe(sel.track, sel.clip) : spokenSelection());
        return true;
    }
    if (edgeKey) {
        // The previous or next clip edge on the track, or locator.
        const auto from = sel.start == sel.end ? sel.insert
                          : forward            ? std::max(sel.start, sel.end)
                                               : std::min(sel.start, sel.end);
        sel.insert = sel.start = sel.end = clipEdge(from, forward);
        view.follow(sel.insert, true);
        sel.clip = 0;
        sel.pickedClips.clear();
        sel.marked = true;
        view.locate();
        view.changed();
        announce(spokenSelection());
        return true;
    }
    if (sel.start != sel.end && !view.root.commands().arrowKeysMoveClips()) {
        // Move Clips with Arrow Keys off (§41.1.1): left collapses the selection to its start,
        // right to its end.
        sel.insert = sel.start = sel.end = forward ? std::max(sel.start, sel.end) : std::min(sel.start, sel.end);
        view.follow(sel.insert, true);
        sel.clip = 0;
        sel.pickedClips.clear();
        view.locate();
        view.changed();
        announce(spokenSelection());
        return true;
    }
    if (!sel.pickedClips.empty()) {
        std::vector<AdiRootComponent::ClipPlace> clips;
        constexpr auto maxTick = std::numeric_limits<std::int64_t>::max();
        auto first = maxTick;
        std::int64_t latestEnd = 0;
        if (current)
            for (const auto &row : current->tracks)
                if (row)
                    for (const auto &clip : row->clips)
                        if (clip && geo.clipSelected(clip->id)) {
                            if (clip->posTicks < 0 || clip->lengthTicks < 0 ||
                                clip->lengthTicks > maxTick - clip->posTicks) {
                                view.root.say("A selected clip has an invalid timeline span.");
                                return true;
                            }
                            first = std::min(first, clip->posTicks);
                            latestEnd = std::max(latestEnd, clip->posTicks + clip->lengthTicks);
                            clips.push_back({clip->id, row->id, clip->posTicks});
                        }
        if (clips.size() != geo.selectedClips().size() || clips.empty()) {
            view.root.say("A selected clip is no longer in the Arrangement.");
            return true;
        }
        if (forward && first == maxTick) {
            view.root.say("The clips would move past the end of the timeline.");
            return true;
        }
        const auto delta = geo.nextGridLine(first, forward) - first;
        if (delta == 0)
            return true;
        if (delta > 0 && latestEnd > maxTick - delta) {
            view.root.say("The clips would move past the end of the timeline.");
            return true;
        }
        for (auto &clip : clips)
            clip.position += delta;
        if (view.root.placeClips(clips, "Nudge Clip(s)")) {
            selectPlacedClips(sel.clip);
            view.changed();
            announce(spokenSelection());
        }
        return true;
    }
    if (sel.clip != 0) {
        // Move Clips with Arrow Keys, on by default in Live (§41.1.1): the selected clip moves
        // to the next or previous grid line, one undo step a press.
        if (track != nullptr)
            for (const auto &c : track->clips)
                if (c->id == sel.clip) {
                    const auto id = c->id, from = c->posTicks;
                    const auto target = geo.nextGridLine(from, forward);
                    if (target != from && view.root.placeClips({{id, sel.track, target}}, "Nudge Clip(s)")) {
                        selectPlacedClips(id);
                        view.changed();
                        announce(spokenSelection());
                    }
                    break;
                }
        return true;
    }
    if (sel.start != sel.end) {
        if (moveTimeSelection(geo.nextGridLine(std::min(sel.start, sel.end), forward))) {
            view.locate();
            view.changed();
            announce(spokenSelection());
        }
        return true;
    }
    // The insert marker moves by the grid.
    sel.insert = sel.start = sel.end = geo.nextGridLine(sel.marked ? sel.insert : 0, forward);
    view.follow(sel.insert, true);
    sel.marked = true;
    view.locate();
    view.changed();
    announce(spokenSelection());
    return true;
}
bool ArrangementCanvas::moveTimeSelection(std::int64_t target, bool linkBrace) {
    auto &geo = view.geometry;
    auto &sel = geo.selection;
    const auto lo = std::min(sel.start, sel.end), hi = std::max(sel.start, sel.end);
    const auto delta = target - lo;
    if (delta > 0 && hi > std::numeric_limits<std::int64_t>::max() - delta) {
        view.root.say("The selection would move past the end of the timeline.");
        return false;
    }
    bool committedMaterial = false;
    if (delta != 0)
        if (const auto current = view.root.current()) {
            auto selected = geo.selectedTracks(view.reader());
            std::erase_if(selected, [&](const auto id) {
                const auto *row = view.reader().findTrack(id);
                return row == nullptr || !geo.shown(id) || (row->kind != "audio" && !isMidiTrack(*row));
            });
            const auto content = rangeContent(current->tracks, selected, lo, hi);
            if (!content.inside.empty() || content.crossing != 0) {
                const clip_edit::RangeSelection range{std::move(selected), {0, lo}, {0, hi}};
                const edit_plan::Options options{view.root.editRate(), edit_plan::capturePolicy(view.root.commandSettings())};
                auto prepared = clip_edit::prepareMoveRange(view.root.editStore(), range, {0, target}, options);
                committedMaterial = !prepared.requests.empty();
                std::optional<OpRequest> brace;
                if (linkBrace && committedMaterial) {
                    // The linked brace and moved material undo as one drag.
                    const auto &transport = current->transport;
                    auto edit = setLoop(transport, transport.loopEnabled, {target, hi + delta});
                    if (!edit.refusal.empty()) {
                        view.root.say(std::move(edit.refusal));
                        return false;
                    }
                    if (!edit.ops.empty())
                        brace = std::move(edit.ops.front());
                }
                if (!view.root.commitEdit(std::move(prepared), std::move(brace)))
                    return false;
            }
        }
    sel.start += delta;
    sel.end += delta;
    sel.insert = target;
    if (linkBrace && !committedMaterial)
        view.root.linkLoopToSelection();
    return true;
}
std::int64_t ArrangementCanvas::clipEdge(std::int64_t tick, bool forward) const {
    // The nearest clip edge on the selected track, or locator (manual 6.9: Ctrl/Option with the arrows
    // "snaps the insert marker to locators and the edges of clips in the selected track or tracks").
    auto best = tick;
    const auto consider = [&](std::int64_t edge) {
        if (forward ? edge > tick && (best == tick || edge < best) : edge < tick && (best == tick || edge > best))
            best = edge;
    };
    if (const auto *t = view.reader().findTrack(view.geometry.selection.track))
        for (const auto &c : t->clips) {
            consider(c->posTicks);
            consider(c->posTicks + c->lengthTicks);
        }
    if (const auto *snapshot = view.reader().get())
        for (const auto &l : locatorsOf(*snapshot))
            consider(l.pos);
    return best;
}
bool ArrangementCanvas::isInterestedInFileDrag(const juce::StringArray &files) {
    // One file or several, as Live takes them; what each holds is read on the drop.
    return isMediaFileDrag(files) || isLibraryClipDrag(files);
}
bool ArrangementCanvas::isInterestedInDragSource(const SourceDetails &details) {
    if (BrowserPanel::projectDrag(details.description))
        return true;
    if (BrowserPanel::droppedGroove(details.description)) return true;
    if (BrowserPanel::droppedGrooveFile(details.description).isNotEmpty()) return view.root.grooves.available;
    return view.root.devices.isMovingDevice(details) ||
           !BrowserPanel::droppedFiles(details.description).isEmpty() ||
           view.root.browser.acceptsDeviceDrop(details);
}
void ArrangementCanvas::setDropPreview(DropPreview next) {
    if (next == dropPreview_)
        return;
    repaint(dropPreview_.bounds);
    dropPreview_ = next;
    repaint(dropPreview_.bounds);
    view.root.status.repaint();
}
juce::String ArrangementCanvas::dropStatusText() const {
    if (!dropPreviewShown() || dropPreview_.files == 0) return {};
    if (multiFilePreview()) {
#if JUCE_MAC
        return "Hold [Cmd] to drop clips into separate tracks.";
#else
        return "Hold [Ctrl] to drop clips into separate tracks.";
#endif
    }
    const auto at = barPosition(dropPreview_.tick, view.reader().meters());
    return "Insert Position: " + juce::String(at.bar) + "." + juce::String(at.beat) + "." + juce::String(at.sixteenth);
}
std::pair<const engine::TrackNode *, juce::Rectangle<int>> ArrangementCanvas::dropLane(int y) const {
    const auto &geo = view.geometry;
    const auto &reader = view.reader();
    const auto rows = geo.rows(reader);
    const auto foot = geo.footStart(rows);
    const int footTop = foot < rows.size() ? geo.footTop(reader) : getHeight();
    int top = 0;
    const auto row = geo.rowAt(reader, y, &top);
    const auto *track = row < rows.size() ? rows[row].track : nullptr;
    if (!track)
        top = std::max(0, geo.tracksHeight(reader) - geo.scrollY);
    const int height = track ? geo.heightFor(track->id) : geo.height;
    if (track && y >= top + height)
        return {}; // the track's additional automation rows accept envelope edits
    const int bottom = std::min(top + height, row >= foot && track ? getHeight() : footTop);
    top = std::max(0, top);
    return {track, {0, top, getWidth(), std::max(0, bottom - top)}};
}
std::int64_t ArrangementCanvas::audioDropTick(int x) const {
    const auto raw = std::max<std::int64_t>(0, view.geometry.tick(x));
    // While files are dropped, Ctrl/Cmd means "each on a track of its own". On macOS the same key
    // also leaves the grid, so here it is taken out: a drop on separate tracks still lands on the grid.
    if (!view.snaps(juce::ModifierKeys::currentModifiers.withoutFlags(juce::ModifierKeys::commandModifier)))
        return raw;
    const auto down = view.geometry.snap(raw, false), up = view.geometry.snap(raw, true);
    return raw - down <= up - raw ? down : up;
}
void ArrangementCanvas::fileDragEnter(const juce::StringArray &files, int x, int y) { fileDragMove(files, x, y); }
void ArrangementCanvas::fileDragMove(const juce::StringArray &files, int x, int y) {
    const auto midiFiles = static_cast<int>(std::count_if(files.begin(), files.end(), isMidiFileDrop));
    previewSampleDrop(y, audioDropTick(x), files.size(), false, midiFiles);
}
void ArrangementCanvas::previewSampleDrop(int y, std::int64_t tick, int files, bool existingTrackOnly, int midiFiles) {
    const auto [track, lane] = dropLane(y);
    if (!view.reader().get() || (existingTrackOnly && !track)) {
        clearDropPreview();
        return;
    }
    if (midiFiles > 0 && (!track || view.root.takesContent(track->id, true))) {
        const int left = static_cast<int>(view.geometry.drawableX(tick));
        setDropPreview({lane.withX(left).withWidth(2).getIntersection(getLocalBounds()), false, files, tick});
        return;
    }
    if (files <= midiFiles) {
        clearDropPreview();
        return;
    }
    // SC-567: on a lane, an empty MIDI track takes the files by becoming an audio track.
    if (track && track->kind != "audio" && (existingTrackOnly || !view.root.takesContent(track->id, false))) {
        if (files - midiFiles == 1 && view.root.loadSampleInstrument && view.root.sampleInstrumentTarget(track->id))
            setDropPreview({lane, true});
        else
            clearDropPreview();
        return;
    }
    const int left = static_cast<int>(view.geometry.drawableX(tick));
    setDropPreview({lane.withX(left).withWidth(2).getIntersection(getLocalBounds()), false, files, tick});
}
void ArrangementCanvas::previewDeviceDrop(int y, bool existingTrackOnly) {
    const auto [track, lane] = dropLane(y);
    setDropPreview({!existingTrackOnly || track ? lane : juce::Rectangle<int>{}, true});
}
void ArrangementCanvas::clearDropPreview() { setDropPreview({}); }
void ArrangementCanvas::fileDragExit(const juce::StringArray &) { clearDropPreview(); }
void ArrangementCanvas::itemDragEnter(const SourceDetails &details) { itemDragMove(details); }
void ArrangementCanvas::itemDragMove(const SourceDetails &details) {
    if (BrowserPanel::projectDrag(details.description))
        return;
    const bool moving = view.root.devices.isMovingDevice(details);
    if (moving || view.root.browser.acceptsDeviceDrop(details)) {
        previewDeviceDrop(details.localPosition.y, moving);
        return;
    }
    fileDragMove(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
void ArrangementCanvas::itemDragExit(const SourceDetails &) { clearDropPreview(); }
void ArrangementView::dropMovedDevice(const juce::DragAndDropTarget::SourceDetails &details) {
    if (const auto *track = geometry.trackAt(reader(), details.localPosition.y))
        root.devices.moveDroppedDevice(details, track->id);
    else
        root.say("Drop the device on a track to move it there.");
}
void ArrangementCanvas::itemDropped(const SourceDetails &details) {
    clearDropPreview();
    if (view.root.browser.dropProject(details.description))
        return;
    const auto grooveFile = BrowserPanel::droppedGrooveFile(details.description);
    if (const auto key = BrowserPanel::droppedGroove(details.description); key || grooveFile.isNotEmpty()) {
        const auto* target = view.geometry.trackAt(view.reader(), details.localPosition.y);
        if (!target) return;
        const auto tick = view.geometry.tick(details.localPosition.x);
        const auto *clip = view.geometry.hit(*target, tick);
        const bool placed = clip ? view.root.clipView.pickGroove(clip->id, key, grooveFile)
                                 : view.root.grooves.makeClip(key, target->id, std::max<std::int64_t>(0, tick), grooveFile);
        if (placed)
            focusIfShowing(*this);
        return;
    }
    if (details.description.toString() == DevicePanelView::kDeviceMoveDrag) {
        view.dropMovedDevice(details);
        return;
    }
    // A lane targets its track's chain. The empty area below the lanes creates a track.
    if (view.root.browser.acceptsDeviceDrop(details)) {
        const auto [track, bounds] = dropLane(details.localPosition.y);
        if (!bounds.isEmpty())
            view.root.browser.loadDroppedDevice(details, track != nullptr ? track->id : 0);
        return;
    }
    filesDropped(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
void ArrangementCanvas::filesDropped(const juce::StringArray &files, int x, int y) {
    // Live's drop (manual 6.1): the clip starts where the file was dropped, on the nearest grid
    // line while snapping; on a track's lane, that track; below the tracks, a new one. The clip is
    // named after the file, as Live names it.
    clearDropPreview();
    if (files.isEmpty())
        return;
    const auto [track, bounds] = dropLane(y);
    if (bounds.isEmpty())
        return;
    // SC-681: the drag left the keyboard with the Browser. The new clip is selected here, so its keys come here.
    focusIfShowing(*this);
    view.root.dropMediaPaths(files, track ? track->id : 0, audioDropTick(x),
                             juce::ModifierKeys::currentModifiers.isCommandDown(), true);
}
} // namespace adi::ui

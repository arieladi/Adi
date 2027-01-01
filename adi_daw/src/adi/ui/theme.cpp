// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/ui/theme.hpp"
#include <algorithm>
namespace adi::ui {
namespace {
// The roles in Theme's order. Dark from the sheets (lib.js's C: win, panel, head, ctl, lane, lane2,
// edge, line, well, text, dim, faint, ink, acc, val, rec, grn, yel; arrangement.html: the ruler
// #262626, the selected lane #3a3a3a, the grid as black at 20 % over a lane, the Browser's area
// #202020 and its selected row #3f5866, the menu and status bars #0f0f10). Where the sheets draw
// no colour for a role, Dark takes the nearest of theirs: the markers and the loop brace in the
// ruler's greys, the handles in yel and val, the rotary in the sheet's ring and needle.
//
// Mid grey is the window as built before the sheets, literal for literal.
//
// Light and Mix View: the sheet's six swatches; every other grey of Dark is moved onto the ramp
// window, panel, control, text of the theme, piecewise linear in its grey level between Dark's
// own (0x1b, 0x2b, 0x3d, 0xdc); colours that are not grey stay Dark's, but for the accent and the
// value; text and marks on a colour (ink) stay dark; Bitwig's menu stays its own.
constexpr Theme kDark{
    .frame = 0xff1b1b1b,
    .panel = 0xff2b2b2b,
    .field = 0xff383838,
    .chooser = 0xff3d3d3d,
    .columnHead = 0xff383838,
    .band = 0xff262626,
    .lane = 0xff323232,
    .laneAlt = 0xff2e2e2e,
    .laneSelected = 0xff3a3a3a,
    .laneSelectedAlt = 0xff363636,
    .gridLine = 0xff282828,
    .separator = 0xff111111,
    .button = 0xff3d3d3d,
    .display = 0xff161616,
    .outline = 0xff4a4a4a,
    .browserEdge = 0xff202020,
    .windowBack = 0xff0f0f10,
    .editorBack = 0xff0f0f10,
    .text = 0xffdcdcdc,
    .textDim = 0xff8f8f8f,
    .textFaint = 0xff5c5c5c,
    .textOnBand = 0xff8f8f8f,
    .textBright = 0xfff0f0f0,
    .rulerLabel = 0xff8f8f8f,
    .ink = 0xff1a1a1a,
    .accent = 0xffffad3b,
    .value = 0xff4fc3ea,
    .selection = 0xff3f5866,
    .record = 0xffff4a4a,
    .automationControlFill = 0xffededed,
    .automationTimeSelection = 0xff9bcced,
    .automationInactive = 0xfff2a5ad,
    .recordLed = 0xffff4a4a,
    .error = 0xffff6f61,
    .favourite = 0xffff4a4a,
    .focus = 0xff4fc3ea,
    .lock = 0xfff0773a,
    .playQuantize = 0xffffad3b,
    .dropTarget = 0xffffad3b,
    .mutedClip = 0xff5c5c5c,
    .handle = 0xfff2c53d,
    .handleChosen = 0xff4fc3ea,
    .neutral = 0xff8f8f8f,
    .overviewFrame = 0xffdcdcdc,
    .inputBack = 0xff161616,
    .marker = 0xff5a5a5a,
    .markerText = 0xffdcdcdc,
    .loopOn = 0xff8f8f8f,
    .loopOff = 0xff4a4a4a,
    .loopBand = 0xff3a3a3a,
    .meterLevel = 0xff62d36b,
    .meterPeak = 0xfff3f3f3,
    .selectorOff = 0xff161616,
    .selectorEdge = 0xff4a4a4a,
    .knobRing = 0xff101012,
    .knobNeedle = 0xfff0f0f0,
    .knobTrack = 0xff5a5a5a,
    .knobRim = 0xff4a4a4a,
    .tooltip = 0xff383838,
    .buttonRest = 0xff3d3d3d,
    .buttonEdge = 0xff4a4a4a,
    .buttonHover = 0xff4a4a4a,
    .buttonHoverEdge = 0xff5c5c5c,
    .buttonPressed = 0xff262626,
    .buttonPressedEdge = 0xff3a3a3a,
    .buttonDisabled = 0xff2c2c2c,
    .buttonDisabledEdge = 0xff363636,
    .group = 0xff2f2f2f,
    .groupEdge = 0xff454545,
    .groupSeparator = 0xff484848,
    .play = 0xff62d36b,
    .knobFaceHigh = 0xff565660,
    .knobFaceLow = 0xff28282c,
    .knobFaceHoverHigh = 0xff6c6c76,
    .knobFaceHoverLow = 0xff35353a,
    .knobNeedleOff = 0xff777777,
    .modulation = 0xffc479ff,
    .boxFill = 0xff1a1a1a,
    .boxEdge = 0xff3a3a3a,
    .switchOff = 0xff1a1a1a,
    .tabsBack = 0xff202020,
    .tabOn = 0xff3d3d3d,
    .tabOnEdge = 0xff525252,
    .menuBack = 0xff2b2b2b,
    .menuEdge = 0xff5a5a5a,
    .menuRowCurrent = 0xffc8c8c8,
    .menuTextCurrent = 0xff2b2b2b,
    .menuRowHover = 0xff484848,
    .menuText = 0xffe2e2e2,
    .pianoWhite = 0xffd0d0d0,
    .pianoBlack = 0xff1c1c1c,
    .pianoLine = 0xff5a5a5a,
    .noteWhiteRow = 0xff323232,
    .noteBlackRow = 0xff2e2e2e,
    .noteOctaveLine = 0xff282828,
    .noteOff = 0xff5c5c5c,
    .noteInactive = 0xff6a6a6a,
    .noteOutOfScale = 0xff5a5a5a,
};
constexpr Theme kMidGrey{
    .frame = 0xff707070,
    .panel = 0xff8f8f8f,
    .field = 0xffaaaaaa,
    .chooser = 0xffdcdcdc,
    .columnHead = 0xff808080,
    .band = 0xff505050,
    .lane = 0xff858585,
    .laneAlt = 0xff8f8f8f,
    .laneSelected = 0xff9f9f9f,
    .laneSelectedAlt = 0xffaaaaaa,
    .gridLine = 0xff6e6e6e,
    .separator = 0xff505050,
    .button = 0xffb7b7b7,
    .display = 0xff191919,
    .outline = 0xff444444,
    .browserEdge = 0xff444444,
    .windowBack = 0xff171a20,
    .editorBack = 0xff101820,
    .text = 0xff000000,
    .textDim = 0xff4d4d4d,
    .textFaint = 0xff5a5a5a,
    .textOnBand = 0xffc8c8c8,
    .textBright = 0xffffffff,
    .rulerLabel = 0xff7d7d7d,
    .ink = 0xff000000,
    .accent = 0xfff4b43e,
    .value = 0xff7ddbf3,
    .selection = 0xffc7e8fd,
    .record = 0xffff3a34,
    .automationControlFill = 0xfff5f5f5,
    .automationTimeSelection = 0xffa4d3f0,
    .automationInactive = 0xffefa3a1,
    .recordLed = 0xffe8453c,
    .error = 0xffb02020,
    .favourite = 0xffe5352b,
    .focus = 0xff2e6fd8,
    .lock = 0xfff0773a,
    .playQuantize = 0xffffd66b,
    .dropTarget = 0xffffd66b,
    .mutedClip = 0xff9a9a9a,
    .handle = 0xfff4eba0,
    .handleChosen = 0xff5dc9e8,
    .neutral = 0xff8a8a8a,
    .overviewFrame = 0xff000000,
    .inputBack = 0xffffffff,
    .marker = 0xffb4b4b4,
    .markerText = 0xffe8e8e8,
    .loopOn = 0xff3c3c3c,
    .loopOff = 0xff9a9a9a,
    .loopBand = 0xffb4b4b4,
    .meterLevel = 0xff4fd84f,
    .meterPeak = 0xffdcdcdc,
    .selectorOff = 0xff0a0a0a,
    .selectorEdge = 0xff3c3c3c,
    .knobRing = 0xff1a1a1a,
    .knobNeedle = 0xff1a1a1a,
    .knobTrack = 0xff6a6a6a,
    .knobRim = 0xff3a3a3a,
    .tooltip = 0xfff5f5d0,
    .buttonRest = 0xffa5a5a5,
    .buttonEdge = 0xff999999,
    .buttonHover = 0xff999999,
    .buttonHoverEdge = 0xff888888,
    .buttonPressed = 0xff898989,
    .buttonPressedEdge = 0xffa1a1a1,
    .buttonDisabled = 0xff8f8f8f,
    .buttonDisabledEdge = 0xff9c9c9c,
    .group = 0xff939393,
    .groupEdge = 0xff9e9e9e,
    .groupSeparator = 0xff9b9b9b,
    .play = 0xff62d36b,
    .knobFaceHigh = 0xffb4b4b4,
    .knobFaceLow = 0xff8c8c8c,
    .knobFaceHoverHigh = 0xffbfbfbf,
    .knobFaceHoverLow = 0xff9d9d9d,
    .knobNeedleOff = 0xff6f6f6f,
    .modulation = 0xffc479ff,
    .boxFill = 0xff7e7e7e,
    .boxEdge = 0xffa1a1a1,
    .switchOff = 0xff7e7e7e,
    .tabsBack = 0xff828282,
    .tabOn = 0xffa5a5a5,
    .tabOnEdge = 0xff919191,
    .menuBack = 0xff2b2b2b,
    .menuEdge = 0xff5a5a5a,
    .menuRowCurrent = 0xffc8c8c8,
    .menuTextCurrent = 0xff2b2b2b,
    .menuRowHover = 0xff484848,
    .menuText = 0xffe2e2e2,
    .pianoWhite = 0xffe6e6e6,
    .pianoBlack = 0xff2a2a2a,
    .pianoLine = 0xff9a9a9a,
    .noteWhiteRow = 0xff8f8f8f,
    .noteBlackRow = 0xff858585,
    .noteOctaveLine = 0xff6a6a6a,
    .noteOff = 0xff6a6a6a,
    .noteInactive = 0xffa4a4a4,
    .noteOutOfScale = 0xff6e6e6e,
};
constexpr Theme kLight{
    .frame = 0xffe9e9e9,
    .panel = 0xfff6f6f6,
    .field = 0xfffcfcfc,
    .chooser = 0xffffffff,
    .columnHead = 0xfffcfcfc,
    .band = 0xfff2f2f2,
    .lane = 0xfffafafa,
    .laneAlt = 0xfff8f8f8,
    .laneSelected = 0xfffefefe,
    .laneSelectedAlt = 0xfffcfcfc,
    .gridLine = 0xfff4f4f4,
    .separator = 0xffeeeeee,
    .button = 0xffffffff,
    .display = 0xffececec,
    .outline = 0xffececec,
    .browserEdge = 0xffededed,
    .windowBack = 0xffefefef,
    .editorBack = 0xffefefef,
    .text = 0xff1c1c1c,
    .textDim = 0xff8a8a8a,
    .textFaint = 0xffd3d3d3,
    .textOnBand = 0xff8a8a8a,
    .textBright = 0xff1c1c1c,
    .rulerLabel = 0xff8a8a8a,
    .ink = 0xff1a1a1a,
    .accent = 0xffff9d1c,
    .value = 0xff1fa3d1,
    .selection = 0xff3f5866,
    .record = 0xffff4a4a,
    .automationControlFill = 0xfffafafa,
    .automationTimeSelection = 0xffb5dbf6,
    .automationInactive = 0xfff2a5ad,
    .recordLed = 0xffff4a4a,
    .error = 0xffff6f61,
    .favourite = 0xffff4a4a,
    .focus = 0xff1fa3d1,
    .lock = 0xfff0773a,
    .playQuantize = 0xffff9d1c,
    .dropTarget = 0xffff9d1c,
    .mutedClip = 0xffd3d3d3,
    .handle = 0xfff2c53d,
    .handleChosen = 0xff1fa3d1,
    .neutral = 0xff8a8a8a,
    .overviewFrame = 0xff1c1c1c,
    .inputBack = 0xffececec,
    .marker = 0xffd6d6d6,
    .markerText = 0xff1c1c1c,
    .loopOn = 0xff8a8a8a,
    .loopOff = 0xffececec,
    .loopBand = 0xfffefefe,
    .meterLevel = 0xff62d36b,
    .meterPeak = 0xff1c1c1c,
    .selectorOff = 0xffececec,
    .selectorEdge = 0xffececec,
    .knobRing = 0xffeeeeee,
    .knobNeedle = 0xff1c1c1c,
    .knobTrack = 0xffd6d6d6,
    .knobRim = 0xffececec,
    .tooltip = 0xfffcfcfc,
    .buttonRest = 0xffffffff,
    .buttonEdge = 0xffececec,
    .buttonHover = 0xffececec,
    .buttonHoverEdge = 0xffd3d3d3,
    .buttonPressed = 0xfff2f2f2,
    .buttonPressedEdge = 0xfffefefe,
    .buttonDisabled = 0xfff6f6f6,
    .buttonDisabledEdge = 0xfffcfcfc,
    .group = 0xfff8f8f8,
    .groupEdge = 0xfff4f4f4,
    .groupSeparator = 0xffefefef,
    .play = 0xff62d36b,
    .knobFaceHigh = 0xfff8f8f8,
    .knobFaceLow = 0xfff4f4f4,
    .knobFaceHoverHigh = 0xfffdfdfd,
    .knobFaceHoverLow = 0xfffcfcfc,
    .knobNeedleOff = 0xffacacac,
    .modulation = 0xffc479ff,
    .boxFill = 0xffeaeaea,
    .boxEdge = 0xfffefefe,
    .switchOff = 0xffeaeaea,
    .tabsBack = 0xffededed,
    .tabOn = 0xffffffff,
    .tabOnEdge = 0xffe1e1e1,
    .menuBack = 0xff2b2b2b,
    .menuEdge = 0xff5a5a5a,
    .menuRowCurrent = 0xffc8c8c8,
    .menuTextCurrent = 0xff2b2b2b,
    .menuRowHover = 0xff484848,
    .menuText = 0xffe2e2e2,
    .pianoWhite = 0xff2d2d2d,
    .pianoBlack = 0xffeaeaea,
    .pianoLine = 0xffd6d6d6,
    .noteWhiteRow = 0xfffafafa,
    .noteBlackRow = 0xfff8f8f8,
    .noteOctaveLine = 0xffc8c8c8,
    .noteOff = 0xffd3d3d3,
    .noteInactive = 0xffbfbfbf,
    .noteOutOfScale = 0xffd6d6d6,
};
constexpr Theme kMixView{
    .frame = 0xff131316,
    .panel = 0xff202027,
    .field = 0xff2c2c35,
    .chooser = 0xff30303a,
    .columnHead = 0xff2c2c35,
    .band = 0xff1c1c22,
    .lane = 0xff26262e,
    .laneAlt = 0xff23232a,
    .laneSelected = 0xff2d2d37,
    .laneSelectedAlt = 0xff2a2a33,
    .gridLine = 0xff1e1e24,
    .separator = 0xff0c0c0e,
    .button = 0xff30303a,
    .display = 0xff0f0f12,
    .outline = 0xff3e3e47,
    .browserEdge = 0xff17171b,
    .windowBack = 0xff0b0b0c,
    .editorBack = 0xff0b0b0c,
    .text = 0xffd9d9de,
    .textDim = 0xff87878f,
    .textFaint = 0xff51515a,
    .textOnBand = 0xff87878f,
    .textBright = 0xffd9d9de,
    .rulerLabel = 0xff87878f,
    .ink = 0xff1a1a1a,
    .accent = 0xffffb13b,
    .value = 0xff5ec8ff,
    .selection = 0xff3f5866,
    .record = 0xffff4a4a,
    .automationControlFill = 0xffececf4,
    .automationTimeSelection = 0xff94c7ed,
    .automationInactive = 0xffe3a0b2,
    .recordLed = 0xffff4a4a,
    .error = 0xffff6f61,
    .favourite = 0xffff4a4a,
    .focus = 0xff5ec8ff,
    .lock = 0xfff0773a,
    .playQuantize = 0xffffb13b,
    .dropTarget = 0xffffb13b,
    .mutedClip = 0xff51515a,
    .handle = 0xfff2c53d,
    .handleChosen = 0xff5ec8ff,
    .neutral = 0xff87878f,
    .overviewFrame = 0xffd9d9de,
    .inputBack = 0xff0f0f12,
    .marker = 0xff4f4f58,
    .markerText = 0xffd9d9de,
    .loopOn = 0xff87878f,
    .loopOff = 0xff3e3e47,
    .loopBand = 0xff2d2d37,
    .meterLevel = 0xff62d36b,
    .meterPeak = 0xffd9d9de,
    .selectorOff = 0xff0f0f12,
    .selectorEdge = 0xff3e3e47,
    .knobRing = 0xff0c0c0e,
    .knobNeedle = 0xffd9d9de,
    .knobTrack = 0xff4f4f58,
    .knobRim = 0xff3e3e47,
    .tooltip = 0xff2c2c35,
    .buttonRest = 0xff30303a,
    .buttonEdge = 0xff3e3e47,
    .buttonHover = 0xff3e3e47,
    .buttonHoverEdge = 0xff51515a,
    .buttonPressed = 0xff1c1c22,
    .buttonPressedEdge = 0xff2d2d37,
    .buttonDisabled = 0xff212128,
    .buttonDisabledEdge = 0xff2a2a33,
    .group = 0xff24242b,
    .groupEdge = 0xff393942,
    .groupSeparator = 0xff3c3c45,
    .play = 0xff62d36b,
    .knobFaceHigh = 0xff4e4e57,
    .knobFaceLow = 0xff1e1e25,
    .knobFaceHoverHigh = 0xff65656e,
    .knobFaceHoverLow = 0xff2b2b34,
    .knobNeedleOff = 0xff6e6e76,
    .modulation = 0xffc479ff,
    .boxFill = 0xff121215,
    .boxEdge = 0xff2d2d37,
    .switchOff = 0xff121215,
    .tabsBack = 0xff17171b,
    .tabOn = 0xff30303a,
    .tabOnEdge = 0xff464650,
    .menuBack = 0xff2b2b2b,
    .menuEdge = 0xff5a5a5a,
    .menuRowCurrent = 0xffc8c8c8,
    .menuTextCurrent = 0xff2b2b2b,
    .menuRowHover = 0xff484848,
    .menuText = 0xffe2e2e2,
    .pianoWhite = 0xffccccd2,
    .pianoBlack = 0xff141417,
    .pianoLine = 0xff4f4f58,
    .noteWhiteRow = 0xff26262e,
    .noteBlackRow = 0xff23232a,
    .noteOctaveLine = 0xff1e1e24,
    .noteOff = 0xff51515a,
    .noteInactive = 0xff606068,
    .noteOutOfScale = 0xff4f4f58,
};
} // namespace
Theme contrastedTheme(ThemeId id, int percent) {
    auto t = themeFor(id);
    if (percent <= 0) return t;
    const auto amount = static_cast<std::uint32_t>(std::min(percent, 100));
    // Interpolate each role from its original swatch. Preserve the alpha channel
    // and the theme's polarity, including Mid Grey's dark ruler and light panels.
    const auto toward = [amount](std::uint32_t &colour, std::uint32_t end) {
        auto result = colour & 0xff000000u;
        for (unsigned shift = 0; shift < 24; shift += 8) {
            const auto from = (colour >> shift) & 255u, to = (end >> shift) & 255u;
            result |= ((from * (100u - amount) + to * amount + 50u) / 100u) << shift;
        }
        colour = result;
    };
    const bool light = id == ThemeId::Light || id == ThemeId::MidGrey;
    const bool lightRuler = id == ThemeId::Light;
    const auto paper = light ? 0xffffffu : 0x000000u;
    const auto letters = light ? 0x000000u : 0xffffffu;
    const auto control = light ? 0xf0f0f0u : 0x181818u;
    const auto edge = light ? 0x454545u : 0xb8b8b8u;
    for (auto *role : {&t.frame, &t.panel, &t.windowBack, &t.inputBack, &t.tabsBack, &t.boxFill, &t.tooltip})
        toward(*role, paper);
    for (auto *role : {&t.field, &t.chooser, &t.columnHead, &t.button, &t.buttonRest, &t.group,
                       &t.buttonDisabled, &t.switchOff, &t.selectorOff, &t.tabOn})
        toward(*role, control);
    for (auto *role : {&t.outline, &t.separator, &t.browserEdge, &t.selectorEdge, &t.buttonEdge,
                       &t.buttonPressedEdge, &t.groupEdge, &t.groupSeparator, &t.boxEdge, &t.tabOnEdge,
                       &t.knobTrack, &t.knobRim, &t.overviewFrame})
        toward(*role, edge);
    toward(t.buttonHover, light ? 0xccccccu : 0x383838u);
    toward(t.buttonHoverEdge, letters);
    toward(t.buttonPressed, paper);
    toward(t.buttonDisabledEdge, light ? 0x909090u : 0x686868u);
    toward(t.text, letters);
    toward(t.textDim, light ? 0x202020u : 0xe0e0e0u);
    toward(t.textFaint, light ? 0x404040u : 0xc0c0c0u);
    toward(t.ink, 0x000000u);
    toward(t.focus, light ? 0x004ca2u : 0x5ffaffu);
    toward(t.selection, light ? 0x8fdbffu : 0x004675u);
    toward(t.error, light ? 0x9d0010u : 0xff928bu);

    toward(t.lane, paper);
    toward(t.laneAlt, control);
    toward(t.laneSelected, light ? 0xabe3ffu : 0x003f62u);
    toward(t.laneSelectedAlt, light ? 0x93d6ffu : 0x002f4du);
    toward(t.gridLine, light ? 0x777777u : 0x888888u);
    toward(t.noteWhiteRow, paper);
    toward(t.noteBlackRow, control);
    toward(t.noteOctaveLine, edge);
    toward(t.textBright, letters);
    toward(t.band, lightRuler ? 0xffffffu : 0x000000u);
    for (auto *role : {&t.textOnBand, &t.rulerLabel})
        toward(*role, lightRuler ? 0x000000u : 0xffffffu);
    toward(t.marker, lightRuler ? 0xddddddu : 0x303030u);
    toward(t.markerText, lightRuler ? 0x000000u : 0xffffffu);

    // The menu has its own dark palette in all four themes.
    toward(t.menuBack, 0x000000u);
    toward(t.menuEdge, 0xffffffu);
    toward(t.menuRowHover, 0x004675u);
    toward(t.menuText, 0xffffffu);
    toward(t.menuRowCurrent, 0xffffffu);
    toward(t.menuTextCurrent, 0x000000u);
    return t;
}

const Theme &themeFor(ThemeId id) {
    switch (id) {
    case ThemeId::MidGrey:
        return kMidGrey;
    case ThemeId::Light:
        return kLight;
    case ThemeId::MixView:
        return kMixView;
    case ThemeId::Dark:
        break;
    }
    return kDark;
}
std::string_view themeName(ThemeId id) {
    switch (id) {
    case ThemeId::MidGrey:
        return "midgrey";
    case ThemeId::Light:
        return "light";
    case ThemeId::MixView:
        return "mixview";
    case ThemeId::Dark:
        break;
    }
    return "dark";
}
ThemeId themeFromSetting(std::string_view word) {
    for (const auto id : kThemes)
        if (themeName(id) == word)
            return id;
    return ThemeId::Dark; // "os", and anything unknown
}
} // namespace adi::ui

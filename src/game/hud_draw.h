#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "core/game_files.h"
#include "game/hud.h"
#include "game/text_layout.h"
#include "render/ui_command_list.h"

namespace omikron::game::hud_draw {

// HUD drawing on the 2D command list: what `Hud::Host::drawGauge / drawSwimTimer / drawPanels / drawParticle` describe, queued like
// the original (`Queue2DQuadCommand`, `QueueSurfaceBlitCommand`, priorities 2 to 5).

// Blit image ids (`Ui2dBlit::image`), loaded from `Images\` by `GameSession::screenImage`. UI screens use screen id + 1 (below 0x100).
constexpr int kImageGauge1 = 0x100;  // g_pHudGaugeSurface[0] (`Images\jauge1.bmp`): left gauge, also the reference size
constexpr int kImageGauge2 = 0x101;  // g_pHudGaugeSurface[1] (`Images\jauge2.bmp`): right gauge
constexpr int kImageGaugeG = 0x102;  // g_pHudGaugeImage (`Images\jaugeg.bmp`): swim bar and panel bars

// What `LoadHudResources` provides: `jauge1.bmp` sizes (`g_nHudGaugeWidth`, `g_nHudGaugeFillWidth`), which images exist, the strings.
struct Resources {
  int gaugeWidth = 0, gaugeFillWidth = 0;
  std::array<bool, 2> gauge{};  // `g_pHudGaugeSurface[side] != 0`
  bool gaugeImage = false;      // `g_pHudGaugeImage != 0`
  // `g_pHudPanelStrings`: the six panel labels (`IAM\SNEAK` strings 26 to 31, reduced to their capitals).
  std::array<std::string, 6> panelLabels;
  // `g_pHudPanelStringArray`: second panel text by index (`IAM\SNEAK` strings 36 to 40).
  std::array<std::string, 5> panelTexts;
};

// `LoadHudResources` (0x4490d0): images from `Images\` and strings from `IAM\SNEAK`. An unreadable image stays absent.
Resources loadResources(const GameFiles& files);
// The part of `LoadHudResources` that splits `IAM\SNEAK` (file bytes) into labels and texts.
void loadPanelStrings(const std::vector<uint8_t>& sneak, Resources& out);

// `DrawHudGauge` (0x4480d0): two diamonds, the stem, `jauge1/2.bmp` copies, subtractive glow. The level comes from `Hud::drawGauge`.
void drawGauge(const Hud::Screen& screen, const Hud::GaugeView& view, const Resources& resources, render::Ui2dList& list);
// `DrawHudBar` (0x447b10) mode 1: the horizontal swim-time bar.
void drawSwimTimer(const Hud::Screen& screen, const Hud::SwimTimerView& view, const Resources& resources, render::Ui2dList& list);
// `DrawHudPanels` (0x447000): bars on the list, text through `ConfigureTextRenderer` (`text.calls` gets the runs).
void drawPanels(const Hud::Screen& screen, const Hud::PanelsView& view, const Resources& resources, render::Ui2dList& list, const TextLayoutHost& text);
// A particle's diamond (`UpdateHudParticles`, 0x446e20).
void drawParticle(const Hud::ParticleView& view, render::Ui2dList& list);
// Display part of `RenderShootHealthGauge` (0x42e870, hook of element 0x4C44F0 of shoot screen 0x22): the crosshair, four unscaled
// white 2 x 8 bars 4 pixels from the screen center (4-entry table at 0x4C4680), flags 8, priority `layer` (the element's layer).
void drawShootCrosshair(int screenWidth, int screenHeight, int layer, render::Ui2dList& list);

}  // namespace omikron::game::hud_draw

#pragma once

#include <cstdint>
#include <vector>

#include "render/ui_command_list.h"

namespace omikron::game {

// The original's screen fades: two independent mechanisms, both drawn as priority-9 quads by `RenderScreenFadeOverlays`
// (0x451e60) at the start of `Flush2DRenderList`.
//
//  1. Color fade (`g_dwScreenFadeType`: 1 fade, 2 flash): a full-screen quad whose alpha follows time / duration. Armed by
//     opcodes 0x76 (type 1) and 0x77 (type 2), and by the scenario engine's `StartScreenFlash(0xFFFFFF, 15, 0)` (save load,
//     cutscene return).
//  2. Bars (`g_nScreenFadeState`: 3 closing, 4 opening): the cinema curtain, two black bars 64/480 of the height at top and
//     bottom whose edges darken over 60 time units. `SetScreenFadeMode(1)` (opcode 0x84: death, duel end, slider) closes
//     them, `SetScreenFadeMode(0)` (opcode 0x85...) opens them.
//
// Time advances by the frame `dt` (`g_flFrameDeltaTime`, 1/30 s units) on each `Flush2DRenderList(1)`.
class ScreenFade {
 public:
  static constexpr int kPriority = 9;
  static constexpr float kBarDuration = 60.0f;  // 0x42700000, `BeginScreenFadeOutEffect` / `BeginScreenFadeInEffect`

  // One `Queue2DQuadCommand(quad, mode, 9)`; `quad.flags` is the original mode (1 additive, 2 subtractive, 4 alpha,
  // 8 | 2 Gouraud subtractive...).
  struct Overlay {
    render::Ui2dQuad quad;
    int priority = kPriority;
  };

  // `StartScreenColorFadeOverlay`: false when a fade is already active, except a flash (2) over a fade (1).
  bool startColorFade(int type, uint32_t rgb, int duration, int delay);
  // `BeginScreenColorFadeOverlay` (0x41e000, type 1) and `StartScreenFlash` (0x41e020, type 2).
  bool beginColorFade(uint32_t rgb, int duration, int delay) { return startColorFade(1, rgb, duration, delay); }
  bool startFlash(uint32_t rgb, int duration, int delay) { return startColorFade(2, rgb, duration, delay); }
  // `SetScreenFadeMode`: non-zero closes the bars (`BeginScreenFadeOutEffect`), zero opens them (`BeginScreenFadeInEffect`),
  // only if they were closed.
  void setMode(int fadeOut);
  // `ResetScreenFadeStates`: type and state only; color, duration and times keep their values.
  void reset();

  // Advances both fades by `dt` and returns the frame's quads. `subtractive`: `GetD3DSubtractiveBlendSupported`; without
  // it the bars are solid black (mode 8, zero colors).
  std::vector<Overlay> render(float dt, int width, int height, bool subtractive = true);

  // Original globals, for tests and diagnostics.
  int type() const { return type_; }
  uint32_t color() const { return color_; }
  float duration() const { return duration_; }
  float elapsed() const { return elapsed_; }
  float delay() const { return delay_; }
  int mode() const { return mode_; }
  float modeElapsed() const { return modeElapsed_; }
  float modeDuration() const { return modeDuration_; }

 private:
  int type_ = 0;           // `g_dwScreenFadeType` (0x536c1c)
  uint32_t color_ = 0;     // `g_dwScreenFadeColor` (0x536bf0)
  float duration_ = 0;     // `g_flFadeDuration` (0x536bf4)
  float elapsed_ = 0;      // 0x536bf8
  float delay_ = 0;        // 0x536bfc
  int mode_ = 0;           // `g_nScreenFadeState` (0x536c18)
  float modeElapsed_ = 0;  // 0x536c10
  float modeDuration_ = 0; // 0x536c0c
};

}  // namespace omikron::game

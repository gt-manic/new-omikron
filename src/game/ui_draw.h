#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "game/ui_particles.h"
#include "game/ui_text.h"
#include "render/ui_command_list.h"

namespace omikron::game::ui {

// Draws a UI element (`DrawUiElement`, 0x4764a0) onto the 2D command list (`render/ui_command_list`): text (`drawUiElementText`,
// each run becomes a copy of the text surface), colored quad, four-band frame, clipped image copy. Arrows are triangles, cursor
// sparks (`UpdateParticleElement`, `game/ui_particles`) quads. Element pre-draw hooks (`element + 0x14`) live in `game/ui_hooks`; the
// page hook (+0x0C) draws the clouds (`game/cloud_overlay`). `UiDrawEnv::unported` counts hooks without a port.
// The machine code runs in `tools/gen_ui_draw_golden.py` (queued commands).

struct UiDrawEnv {
  UiTextEnv text;                      // fonts, screen (`g_dwScreenResolution`), text surface (created by the caller), timer 1
  render::Ui2dList* list = nullptr;
  uint8_t timer2 = 0;                  // `GetTimerSlot(2) + 0x18` (low byte): alpha of the blinking frame
  bool additiveSupported = true;       // `GetD3DAdditiveBlendSupported` (0x464730) and the two others: device capabilities
  bool alphaSupported = true;
  bool subtractiveSupported = true;
  int32_t image = 0;                   // `instance + 0x38`: the screen image (0: none, `DrawClippedQuad` does nothing)
  // Pre-draw hook (+0x14): the original function address, the element (which it may rewrite: `UpdateHudRingsCounterText` fills the
  // static text) and the page.
  std::function<void(uint32_t address, UiElementView& element, PagePosition page)> preDraw;
  // Deviation: called at the start of each element's draw (the shoot screen picks its widescreen anchor there).
  std::function<void(const UiElementView& element)> beginElement;
  std::map<std::string, uint32_t> unported;       // what the element asked for and the port does not draw
  bool gameActive = false;                        // `SetUiViewport` sets `g_bGameActive = 1` (pages with flag 0x40000800), caller decides
  std::function<void()> cloudOverlay;             // page draw hook (+0x0C, `DrawCloudOverlayHook`); unset: unported
  bool instanceActive = true;                     // `GetInstanceRenderFlags(instance, 0x20000001)`: takes keys (sparks need it)
  ParticleEmitter* emitter = nullptr;             // global spark emitter `DAT_006a4d20` (null: sparks not drawn)
  uint8_t timer3 = 0;                             // `GetTimerSlot(3) + 0x18` (low byte): spark alpha
  int32_t timer4 = 0;                             // `GetTimerSlot(4) + 0x18`: angle (degrees, 0-359) of rotating objects
  int displayMode = 0;                            // `GetDisplayMode`
  float frameDelta = 1.0f;                        // `g_flFrameDeltaTime` before suspension (0x4c30e0): page slides, sparks (run in pause)
  std::function<int()> particleRand;              // sparks' `rand()` (display stream, see `ParticleEmitter`)
  int selectedElement = -1;                       // `*(instance + 0x28)`: selected element with focus, set by `DrawUiChildElements`
};

// Copies the traced text runs (`calls`) to the command list: `QueueTextBlitCommand` (0x428850), flag 1, text priority; calls are
// also stored in `env.text.calls`.
void queueTextBlits(const std::vector<TextCall>& calls, UiDrawEnv& env);
// Text drawn by a hook: `traceText` then the text surface copies.
void drawTextBox(UiDrawEnv& env, int x, int y, int right, int bottom, const std::string& text, const TextRenderParams& params);

// `GetUiElementScreenX/Y` (0x4297c0 / 0x4297e0): page position plus element position (640 x 480 frame, before scaling).
inline int elementScreenX(PagePosition page, const UiElementView& e) { return page.x + e.display.x; }
inline int elementScreenY(PagePosition page, const UiElementView& e) { return page.y + e.display.y; }

// `ClampRectToScreen` (0x476d60) on a copy record: false if the destination is off screen, otherwise clamped to the screen with the
// source following (to within the integer ratios width / 640 and height / 480, `GetScreenRatioX/Y`).
bool clampRectToScreen(render::Ui2dRect& src, render::Ui2dRect& dst, const TextScreen& screen);

// `DrawColoredQuad` (0x476fe0).
void drawColoredQuad(const UiElementView& element, PagePosition page, UiDrawEnv& env);
// `DrawBilinearQuad` (0x4777a0): frame of `x, y, width, height` (screen pixels) as four bands `ScaleWidthToScreen(1)` thick, flags 4,
// priority `layer`.
void drawBilinearQuad(int x, int y, int width, int height, uint32_t color, int layer, UiDrawEnv& env);
// `DrawClippedQuad` (0x476e60).
void drawClippedQuad(const UiElementView& element, PagePosition page, UiDrawEnv& env);

// `DrawUiDirectionArrows` (0x477290): 14-pixel triangles left (flag 0x40040000), right (0x40080000), up (0x40100000) and down
// (0x40200000) around the element box, in its color with timer 2 alpha; priority = layer.
void drawUiDirectionArrows(const UiElementView& element, PagePosition page, UiDrawEnv& env);
// `DrawUiArrowIndicator` (0x4775c0): the triangle left of the box marking the focused element (flag 0x20000001).
void drawUiArrowIndicator(const UiElementView& element, PagePosition page, UiDrawEnv& env);
// `UpdateParticleElement` called by `DrawUiElement` for the chosen element (flags 0x40000200 and 0x20000001, active instance).
void drawUiParticles(const UiElementView& element, PagePosition page, UiDrawEnv& env);

// `DrawUiElement` (0x4764a0).
void drawUiElement(const UiElementView& element, PagePosition page, UiDrawEnv& env);

// Element `index` of the UI object system as the draw reads it (display tables + live flags + text).
UiElementView elementView(const System& ui, int index);

// `DrawUiNumber` (0x476040): page background, a full-screen black quad (priority 0), then the screen image copied in one block (class
// flag 0x40004000) or as 64 x 64 tiles (class map), priority 3. Nothing if the class has flag 0x40002000 or the screen has no image.
void drawPageBackground(const System& ui, int cls, UiDrawEnv& env);
// `SetUiViewport` (0x476290): full-screen veil of pages with flag 0x40001000 (alpha 0x28, or 0x64 with 0x40000800, which also sets
// `gameActive`); priority 0xC for screen 0x1F (pause), 2 otherwise.
void drawPageViewport(const System& ui, int cls, int screen, UiDrawEnv& env);
// `DrawUiChildElements` (0x476340): a widget's elements; the selected one gets flags 0x20000002 (and 0x20000001 if the widget has the
// focus of page `cls`), then `DrawUiElement`. Animated element motion (flags 0x40008000 and up, `MovePointTowardTarget`) is not
// ported: dead code, no table element has those flags.
void drawWidgetElements(System& ui, int cls, int widget, PagePosition page, UiDrawEnv& env);
// `RenderUiElementSubtree` (0x475a50, render function of most screens) for the instance's current class: background, veil, page
// hook, then the class lists. The shoot screens' `RenderUiElementWithStateCheck` (0x475ce0) is the same after its condition.
void drawInstance(System& ui, const Instance& instance, UiDrawEnv& env);

}  // namespace omikron::game::ui

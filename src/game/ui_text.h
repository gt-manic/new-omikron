#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "game/text_layout.h"
#include "game/ui_objects.h"

namespace omikron::game::ui {

// UI element text (`DrawUiElement`, 0x4764a0): from an element, its page and the screen state, what to ask `ConfigureTextRenderer`.
// The other `DrawUiElement` primitives (quads, arrows, particles) are in `game/ui_draw` and `game/ui_particles`.

// `GetObjectRenderFlags` (0x428f90): the flag word picked by the mask's group bit (0x20000000: +0x30, 0x40000000: +0x34,
// 0x80000000: +0x38), masked without that bit; 0 without a group bit.
inline uint32_t renderFlags(uint32_t f30, uint32_t f34, uint32_t f38, uint32_t mask) {
  if (mask & 0x20000000u) return f30 & mask & 0xDFFFFFFFu;
  if (mask & 0x40000000u) return f34 & mask & 0xBFFFFFFFu;
  if (mask & 0x80000000u) return f38 & mask & 0x7FFFFFFFu;
  return 0;
}

// An element as drawing reads it: static part (`kElementDisplay`), the three live flag words, text index and text provider.
struct UiElementView {
  ElementDisplay display = {};
  uint32_t f30 = 0, f34 = 0, f38 = 0;
  int16_t textIndex = -1;       // +0x1C: line in the screen's string table
  uint32_t address = 0;         // element address in `Runtime.exe` (what hooks compare)
  int32_t listIndex = -1;       // +0x3C: object index in the list (object list rows; -1: empty row)
  uint32_t textProvider = 0;    // +0x20: address of the function filling the text (0: none)
  uint32_t flags(uint32_t mask) const { return renderFlags(f30, f34, f38, mask); }
};

// Page (class) position added to its elements' (`GetUiElementScreenX/Y`, 0x4297c0 / 0x4297e0).
struct PagePosition {
  int16_t x = 0, y = 0;
};

// A screen's string table (`IAM\<category>`: null-separated labels; buffer at +0x30, length at +0x34 in the instance).
struct TextObject {
  std::vector<uint8_t> data;
};

// `GetTextLineByIndex` (0x4767e0): line `index` (skips `index` null bytes; negative gives nothing), then section `section` of it
// (`parseTextSection`) unless -1. Reads past the table return null bytes.
std::string textLineByIndex(const TextObject* object, int index, int section);

// `CopyUiElementDisplayText` (0x476860), the most common text provider: line `textIndex`; its section is cut only without flag
// 0x80000200 (otherwise `ConfigureTextRenderer` picks it later). A negative index gives nothing.
std::string copyUiElementDisplayText(const TextObject* object, const UiElementView& element);

// What drawing reads outside the element.
struct UiTextEnv {
  const FontSet* fonts = nullptr;
  TextScreen screen;
  bool timer1 = false;                 // `GetTimerSlot(1)` +0x18 non-zero: blinking elements are lit
  TextSurface* surface = nullptr;      // where `DrawTextString` writes (null: count only)
  std::vector<TextCall>* calls = nullptr;
  int maxWidth = 0;                    // `g_nUiElementMaxWidth` (0x6a5090), read and written
  const TextObject* textObject = nullptr;
  // Text providers other than `CopyUiElementDisplayText`, keyed by original function address.
  std::map<uint32_t, std::function<std::string(const UiElementView&)>> providers;
  uint8_t initialChar = 0;             // `g_bUiTextInitialChar` (0x657948): first buffer byte before the provider
};

// `ScaleWidthToScreen` (0x429700) / `ScaleHeightToScreen` (0x429730): 640 x 480 units to screen, truncating.
inline int scaleWidth(const TextScreen& s, int width) { return width * s.width / 640; }
inline int scaleHeight(const TextScreen& s, int height) { return height * s.height / 480; }

// `BuildUiElementRenderParams` (0x4769a0): text render parameters (color, font, priority, alignment, vertical anchor, scroll, section)
// from the element flags. Null `text`: no scroll measurement. Updates `env.maxWidth`.
TextRenderParams buildUiElementRenderParams(const UiElementView& element, const std::string* text, UiTextEnv& env);

// Element text: the static text, else the provider (buffer first set to `env.initialChar`).
std::string uiElementText(const UiElementView& element, UiTextEnv& env);

// `ConfigureTextRenderer` (0x43f180) on `env`'s surface, calls and screen, for hooks that lay out text themselves (lists, name entry).
// Returns the block height.
int traceText(UiTextEnv& env, int x, int y, int right, int bottom, const std::string& text, const TextRenderParams& params);

// `RenderUiTextElement` (0x476c70): lays out and draws the element text in its box, offset by the page position. Returns the drawn
// text; `paramsOut` receives the parameters (for tests).
std::string drawUiElementText(const UiElementView& element, PagePosition page, UiTextEnv& env, TextRenderParams* paramsOut = nullptr);

// `MeasureTextRenderHeight` (0x478ca0): text height in the box minus the box height, at least 0; 0 without text.
int measureTextRenderHeight(const UiTextEnv& env, const std::string* text, int x, int y, int width, int height);
// Not in the original: height `text` takes in the screen box (x, y)-(right, bottom) with `params` (measure only, bit 0x40).
int measureTextBoxHeight(const UiTextEnv& env, const std::string& text, int x, int y, int right, int bottom, const TextRenderParams& params);
// `MeasureTextRenderMaxWidth` (0x478cf0): same measure capped by `env.maxWidth`, which takes the measured value when smaller.
int measureTextRenderMaxWidth(UiTextEnv& env, const std::string* text, int x, int y, int width, int height);

}  // namespace omikron::game::ui

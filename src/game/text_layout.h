#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "game/text_font.h"
#include "render/ui_command_list.h"

namespace omikron::game {

// Text layout (`ConfigureTextRenderer` 0x43f180, then `FormatTextString` 0x43f3e0): a rectangle, a string with `{…}` and
// `[…]` commands, lines broken on spaces and drawn by `DrawTextString`. The original keeps the whole state in globals
// (0x9079f4 to 0x907a2c), gathered here in `TextRenderState`.

// `g_dwTextRenderFlags` (0x907a00) bits.
constexpr uint32_t kTextAlignLeft = 0x02;      // command `G`
constexpr uint32_t kTextAlignRight = 0x04;     // command `D`
constexpr uint32_t kTextAlignCenter = 0x08;    // command `C`
constexpr uint32_t kTextAlignFlush = 0x10;     // command `F` (drawn as left)
constexpr uint32_t kTextAlignMask = 0x1E;
constexpr uint32_t kTextAnchorTop = 0x400;     // command `H`: block starts at y = 0
constexpr uint32_t kTextAnchorBottom = 0x800;  // command `L`: block ends at the rectangle bottom
constexpr uint32_t kTextAnchorMiddle = 0x1000; // command `M`: block centered vertically
constexpr uint32_t kTextBlink = 0x4000;        // command `B`: bright red while timer 1 runs

// Render parameter block (`uint *out` of `ConfigureTextRenderer`, e.g. `g_pUiTextRenderParams`); fields are read per `flags` bit.
struct TextRenderParams {
  uint32_t flags = 0;           // +0x00 0x1 color, 0x2-0x10 alignment, 0x20 font, 0x40 measure only, 0x80 offset, 0x200 section set,
                                // 0x400 / 0x800 / 0x1000 / 0x4000 added to the flags, 0x2000 effect, 0x8000 priority, 0x10000 raw text
  uint8_t color[3] = {};        // +0x04 / +0x05 / +0x06 red, green, blue
  uint32_t font = 0;            // +0x08
  uint32_t offsetX = 0;         // +0x0C subtracted from each line's x (left and flush only)
  uint32_t offsetY = 0;         // +0x10 subtracted from each line's y
  uint32_t effectParam = 0;     // +0x14
  uint32_t priority = 0;        // +0x28
  uint32_t sectionIndex = 0;    // +0x2C `[…]` section with this index takes the set below
  uint8_t sectionColor[3] = {}; // +0x30 / +0x31 / +0x32
  uint32_t sectionFont = 0;     // +0x34
  uint32_t sectionMode = 0;     // +0x38 section flags (2 added when no 0x1E bit)
  uint32_t sectionEffect = 0;   // +0x3C
};

struct TextRenderState {
  uint8_t colorR = 0xFF, colorG = 0xFF, colorB = 0xFF;                  // 0x009079fe / 0x009079fd / 0x009079fc
  uint8_t sectionR = 0xFF, sectionG = 0xFF, sectionB = 0xFF;            // 0x00907941 / 0x00907942 / 0x00907940
  int left = 0;                  // g_nTextRenderX 0x00907a14
  int top = 0;                   // g_nTextCursorY 0x00907a18 (`H` sets it to 0, `X` may lower it)
  int right = 0;                 // g_pTextRenderFont 0x00907a08: the RIGHT edge despite the name
  int bottom = 0;                // g_nTextOriginY 0x00907a1c
  int fontCode = 'J';            // g_nCurrentFontCode 0x00907a10
  int sectionFont = 'J';         // g_nConfiguredFontCode 0x00907a0c
  uint32_t flags = 2;            // g_dwTextRenderFlags 0x00907a00
  uint32_t sectionMode = 2;      // g_dwTextRenderMode 0x00907a04
  uint32_t priority = 0xB;       // g_dwTextRenderPriority 0x00907948
  uint32_t offsetX = 0;          // g_dwTextRenderOffset 0x009079f4
  uint32_t offsetY = 0;          // g_dwTextRenderExtraParam2 0x009079f8
  uint32_t sectionIndex = 0xFFFFFFFF;  // g_dwTextRenderExtraParam 0x00907a24
  uint32_t effectParam = 0;      // g_dwTextEffectParam 0x00907a28
  uint32_t sectionEffect = 0;    // g_dwPendingTextEffectParam 0x00907a2c
};

// One `DrawTextString` call (a single-style run of a line).
struct TextCall {
  int x = 0, y = 0;
  std::string text;
  uint8_t r = 0, g = 0, b = 0;
  int font = 0;
  uint32_t priority = 0;
  std::optional<TextRect> blit;  // rectangle passed to `QueueTextBlitCommand` (none: nothing drawn)
  render::Ui2dAnchor anchor = render::Ui2dAnchor::Frame;  // Deviation (widescreen): blit anchor (HUD panel text: left)
};

// Blink timer = `GetTimerSlot(1)` +0x18 non-zero. Null `surface`: calls are only counted, with the same return values.
struct TextLayoutHost {
  const FontSet* fonts = nullptr;
  TextScreen screen;
  bool blinkOn = false;
  TextSurface* surface = nullptr;
  std::vector<TextCall>* calls = nullptr;
};

// `ConfigureTextRenderer` (0x43f180): resets the state, reads `params` (may be null), lays out in (x, y)-(right, bottom).
// Returns `FormatTextString`'s value: block height (last line bottom minus current top), or the top alone for an empty string.
int configureTextRenderer(TextRenderState& state, const TextLayoutHost& host, int x, int y, int right, int bottom, std::string_view text, const TextRenderParams* params);

// `FormatTextString` (0x43f3e0) on the current state. `measureOnly`: params bit 0x40 (height only); `raw`: bit 0x10000
// (`{}` and `[]` are plain characters).
int formatTextString(TextRenderState& state, const TextLayoutHost& host, std::string_view text, bool measureOnly, bool raw);

// `ParseTextSection` (0x43fea0): text of `[…]` section `level` (0: first); `{TEXT ERROR !}` for a null string, `{TEXT ERROR!}`
// followed by the section when brackets are unbalanced.
std::string parseTextSection(int level, const char* text);

}  // namespace omikron::game

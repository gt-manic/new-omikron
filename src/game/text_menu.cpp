#include "game/text_menu.h"

#include "core/orig_addr.h"

namespace omikron::game {

// Any other palette would leave the flags as uninitialized stack (never reached: `UpdateTextMenu` always sets one of the two);
// the port uses 0. The original does not write quad vertices 1 to 3's colors: the quad is flat, only vertex 0 counts.
void drawTextMenuPanel(const TextMenu& menu, int x, int baseY, int selected, int bottom, uint8_t displayState, uint32_t elapsedMs, const TextLayoutHost& host, render::Ui2dList& list,
                       const TextMenuBlend& blend) {
  ORIG_ADDR(0x004400d0);  // DrawTextMenuPanel
  const int width = host.screen.width, height = host.screen.height;
  uint32_t flags = 0;
  uint32_t color = menu.palette;
  int top = baseY;
  if (menu.palette == kTextMenuPaletteChoices) {
    flags = render::kUi2dAlpha;
    top -= 0x20;
  }
  if (menu.palette == kTextMenuPaletteLine) {
    flags = render::kUi2dSubtractive;
    top -= 4;
  }
  if (!blend.additive && (flags & render::kUi2dAdditive) != 0) flags &= ~render::kUi2dAdditive;
  if (!blend.subtractive && (flags & render::kUi2dSubtractive) != 0) {
    flags &= ~render::kUi2dSubtractive;
    color = 0;
  }
  if (!blend.alpha && (flags & render::kUi2dAlpha) != 0) flags &= ~render::kUi2dAlpha;

  render::Ui2dQuad quad;
  quad.v[0] = {0x12, top - 8, color};
  quad.v[1] = {0x12, height - 0x12, color};
  quad.v[2] = {width - 0x12, height - 0x12, color};
  quad.v[3] = {width - 0x12, top - 8, color};
  quad.flags = flags;
  list.queueQuad(quad, 10);

  int y = top;
  for (const TextMenuItem& item : menu.items) {
    TextRenderParams params;
    params.flags = 0xA1;  // color (0x1), font (0x20), offset (0x80)
    params.color[0] = static_cast<uint8_t>(item.color >> 16);
    params.color[1] = static_cast<uint8_t>(item.color >> 8);
    params.color[2] = static_cast<uint8_t>(item.color);
    params.font = 0x44;
    params.offsetX = 0;
    params.offsetY = static_cast<uint32_t>(selected);
    TextRenderState state;
    y += configureTextRenderer(state, host, x + item.x, item.y + y, item.w + x + item.x, item.h + y + item.y, item.text, &params);
  }

  const uint32_t alpha = ((elapsedMs % 1000) * 0xFF) / 999;
  const uint32_t arrowColor = alpha * 0x1000000 + 0xFF0000;
  const auto arrow = [&](int baseline, int apex) {
    render::Ui2dTriangle t;
    t.v[0] = {width - 0x20, baseline, arrowColor};
    t.v[1] = {width - 0x19, baseline, arrowColor};
    t.v[2] = {width - 0x1D, apex, arrowColor};
    t.flags = render::kUi2dAlpha;
    list.queueTriangle(t, 0xB);
  };
  if ((displayState & 1) != 0) arrow(top + 7, top);
  if ((displayState & 2) != 0) arrow(bottom - 7, bottom);
}

}  // namespace omikron::game

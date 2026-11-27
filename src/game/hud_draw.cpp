#include "game/hud_draw.h"

#include <cstddef>

#include "core/orig_addr.h"
#include "formats/bmp.h"

namespace omikron::game::hud_draw {

namespace {

using render::Ui2dBlit;
using render::Ui2dList;
using render::Ui2dQuad;
using render::Ui2dVertex;

// `Queue2DQuadCommand(record, flags, priority)`; the first vertex color is used for all four.
void queueQuad(Ui2dList& list, std::array<std::pair<int, int>, 4> p, uint32_t color, uint32_t flags, int priority) {
  Ui2dQuad q;
  for (size_t i = 0; i < 4; ++i) q.v[i] = Ui2dVertex{p[i].first, p[i].second, color};
  q.flags = flags;
  list.queueQuad(q, priority);
}

// `QueueSurfaceBlitCommand(record, image, 1, 3)`: source and destination as (left, top, right, bottom).
void queueBlit(Ui2dList& list, int image, int sl, int st, int sr, int sb, int dl, int dt, int dr, int db) {
  Ui2dBlit b;
  b.src = {sl, st, sr, sb};
  b.dst = {dl, dt, dr, db};
  b.image = image;
  b.flags = 1;
  list.queueBlit(b, 3);
}

int gaugeImage(int side) { return side == 0 ? kImageGauge1 : kImageGauge2; }

std::array<std::pair<int, int>, 4> diamond(int x, int y, int rx, int ry) { return {{{x - rx, y}, {x, y - ry}, {x + rx, y}, {x, y + ry}}}; }

}  // namespace

// In 640x480 reference units: black top and bottom diamonds (centers (24, 22) and (24, 458), radius 17) and stem, priority 2; if the
// side's image exists, two copies (priority 3, black color key): the empty part, then the full part whose source scrolls by
// `barOffset`; subtractive 0xE0E0E0 glow (priority 4). The right gauge mirrors x from the screen width and reads its source flipped.
void drawGauge(const Hud::Screen& s, const Hud::GaugeView& v, const Resources& r, Ui2dList& list) {
  ORIG_ADDR(0x004480d0);  // DrawHudGauge
  const int side = v.side;
  const int width = s.width;
  const auto sx = [&](int value) { return side != 0 ? width - value : value; };
  const int x24 = s.scaleX(0x18), x17 = s.scaleX(0x11), x7 = s.scaleX(7), x3 = s.scaleX(3);
  const int y22 = s.scaleY(0x16), y458 = s.scaleY(0x1CA), y17 = s.scaleY(0x11), y3 = s.scaleY(3);
  queueQuad(list, {{{sx(x24 - x17), y22}, {sx(x24), y22 - y17}, {sx(x17 + x24), y22}, {sx(x24), y17 + y22}}}, 0, render::kUi2dAlpha, 2);
  queueQuad(list, {{{sx(x24 - x17), y458}, {sx(x24), y458 - y17}, {sx(x17 + x24), y458}, {sx(x24), y17 + y458}}}, 0, render::kUi2dAlpha, 2);
  queueQuad(list, {{{sx(x24 - x7), y22}, {sx(x7 + x24), y22}, {sx(x7 + x24), y458}, {sx(x24 - x7), y458}}}, 0, render::kUi2dAlpha, 2);
  const int rest = 100 - v.percent;
  const int level = v.level;
  if (r.gauge[static_cast<size_t>(side)]) {
    const int dl = side == 0 ? x24 - x3 : width - (x3 + x24);
    const int dr = side == 0 ? x3 + x24 : width - (x24 - x3);
    const int fill = r.gaugeFillWidth;
    int sl = 0, srr = 3;
    if (side != 0) {
      srr = r.gaugeWidth - sl;
      sl = srr - 3;
    }
    queueBlit(list, gaugeImage(side), sl, 0, srr, (fill * rest) / 100, dl, y3 + y22, dr, level + y3);
    sl = v.barOffset;
    srr = v.barOffset + 3;
    if (side != 0) {
      srr = r.gaugeWidth - sl;
      sl = srr - 3;
    }
    queueBlit(list, gaugeImage(side), sl, (fill * rest) / 100, srr, fill, dl, level - y3, dr, y458 - y3);
  }
  queueQuad(list, {{{sx(x24 - x3), y3 + y22}, {sx(x3 + x24), y3 + y22}, {sx(x3 + x24), level}, {sx(x24 - x3), level}}}, 0xE0E0E0, render::kUi2dSubtractive, 4);
}

// Black end diamonds (centers (100, 24) and (540, 24)) and stem, priority 2; if `jaugeg.bmp` exists, empty part right of the level and
// scrolling full part left of it (sizes from `jauge1.bmp`), priority 3; subtractive glow right and additive 0x103080 tint left, priority 4.
// Trap: the stem's y is `ScaleXToScreen(0x18) ± ScaleYToScreen(7)` in the original, a horizontal scale for a height (off in 16:9 only).
void drawSwimTimer(const Hud::Screen& s, const Hud::SwimTimerView& v, const Resources& r, Ui2dList& list) {
  ORIG_ADDR(0x00447b10);  // DrawHudBar (mode 1)
  const int x100 = s.scaleX(100), x540 = s.scaleX(0x21C), x17 = s.scaleX(0x11), x24 = s.scaleX(0x18);
  const int y24 = s.scaleY(0x18), y17 = s.scaleY(0x11), y7 = s.scaleY(7), y3 = s.scaleY(3);
  queueQuad(list, diamond(x100, y24, x17, y17), 0, render::kUi2dAlpha, 2);
  queueQuad(list, diamond(x540, y24, x17, y17), 0, render::kUi2dAlpha, 2);
  queueQuad(list, {{{x100, x24 - y7}, {x100, y7 + x24}, {x540, y7 + x24}, {x540, x24 - y7}}}, 0, render::kUi2dAlpha, 2);
  const int level = ((x540 - x100) * v.percent) / 100 + x100;
  if (r.gaugeImage) {
    const int width = r.gaugeWidth;
    queueBlit(list, kImageGaugeG, (v.percent * width) / 100, 0, width, 3, level, y24 - y3, x540, y3 + y24);
    queueBlit(list, kImageGaugeG, 0, v.barOffset, (v.percent * width) / 100, v.barOffset + 3, x100, y24 - y3, level, y3 + y24);
  }
  queueQuad(list, {{{level, y24 - y3}, {level, y3 + y24}, {x540, y3 + y24}, {x540, y24 - y3}}}, 0xE0E0E0, render::kUi2dSubtractive, 4);
  queueQuad(list, {{{x100, y24 - y3}, {x100, y3 + y24}, {level, y3 + y24}, {level, y24 - y3}}}, 0x103080, render::kUi2dAdditive, 4);
}

// Six panels at reference y 0x15C + 0x14 * i. The second shows the level text (font 'C', left-aligned); the others a black bar from 70
// to 170 (priority 2), the `jaugeg.bmp` copy scaled to stat / 200 and the panel's additive tint (priority 3). Then the right-aligned label.
// The original does not check the image: without it, id 0 is queued.
void drawPanels(const Hud::Screen& s, const Hud::PanelsView& v, const Resources& r, Ui2dList& list, const TextLayoutHost& text) {
  ORIG_ADDR(0x00447000);  // DrawHudPanels
  static constexpr uint32_t kPanelColors[Hud::kPanelCount] = {0x00FF2ABA, 0x00838EFF, 0x00DFFF87, 0x0065CFFF, 0x00FF9547, 0x0083FFD7};  // 0x004C7A10
  const auto write = [&](int x, int y, int right, int bottom, const std::string& string, uint32_t flags) {
    TextRenderParams params;
    params.flags = flags;
    params.font = 0x43;  // 'C'
    TextRenderState state;
    configureTextRenderer(state, text, x, y, right, bottom, string, &params);
  };
  int y0 = 0x15C;
  for (int i = 0; i < Hud::kPanelCount; ++i, y0 += 0x14) {
    const int y = s.scaleY(y0), y4 = s.scaleY(4), y2 = s.scaleY(2);
    if (i == 1) {
      const std::string& line = r.panelTexts[static_cast<size_t>(v.stringIndex >= 0 && v.stringIndex < 5 ? v.stringIndex : 0)];
      write(s.scaleX(0x46), y - 2 * y4, s.scaleX(0x1FE), y + 6 * y4, line, 0x22);
    } else {
      const int stat = v.values[static_cast<size_t>(i)];
      const int x70 = s.scaleX(0x46), xaa = s.scaleX(0xAA);
      queueQuad(list, {{{x70, y + y4}, {x70, y - y4}, {xaa, y - y4}, {xaa, y + y4}}}, 0, render::kUi2dAlpha, 2);
      const int fill = r.gaugeFillWidth;
      const int right = ((xaa - x70) * stat) / 200 + x70;
      queueBlit(list, r.gaugeImage ? kImageGaugeG : 0, ((200 - stat) * fill) / 200, v.barOffset, fill, v.barOffset + 3, x70, y - y2, right, y + y2);
      queueQuad(list, {{{x70, y + y2}, {x70, y - y2}, {right, y - y2}, {right, y + y2}}}, kPanelColors[i], render::kUi2dAdditive, 3);
    }
    write(s.scaleX(0x46) - 2 * s.scaleX(0xC), y - 2 * y4, s.scaleX(0x46) - s.scaleX(4), y + 6 * y4, r.panelLabels[static_cast<size_t>(i)], 0x24);
  }
}

// `UpdateHudParticles` (0x446e20), the diamond: particle color (alpha = high byte of the age), flags 4, priority 5.
void drawParticle(const Hud::ParticleView& v, Ui2dList& list) {
  queueQuad(list, diamond(v.x, v.y, 2, 2), v.color, render::kUi2dAlpha, 5);
}

// String n of `IAM\SNEAK` follows the n-th zero byte. Labels (26 to 31) keep only `_isctype(c, _UPPER)` characters ("C" locale: A to Z);
// level texts are strings 36 to 40 (`CountHudPanelStrings`).
void loadPanelStrings(const std::vector<uint8_t>& sneak, Resources& out) {
  ORIG_ADDR(0x004490d0);  // LoadHudResources (strings)
  const auto at = [&](int index) {
    size_t p = 0;
    for (int zeros = index; zeros != 0 && p < sneak.size(); ++p) {
      if (sneak[p] == 0) --zeros;
    }
    std::string s;
    for (; p < sneak.size() && sneak[p] != 0; ++p) s.push_back(static_cast<char>(sneak[p]));
    return s;
  };
  for (int i = 0; i < 6; ++i) {
    std::string kept;
    for (char c : at(26 + i)) {
      if (c >= 'A' && c <= 'Z') kept.push_back(c);
    }
    out.panelLabels[static_cast<size_t>(i)] = std::move(kept);
  }
  for (int k = 0; k < 5; ++k) out.panelTexts[static_cast<size_t>(k)] = at(0x24 + k);
}

Resources loadResources(const GameFiles& files) {
  ORIG_ADDR(0x004490d0);  // LoadHudResources
  Resources out;
  const auto size = [&](const char* name, int* width, int* height) {
    const auto bytes = files.read(name);
    if (!bytes.ok()) return false;
    const auto bmp = formats::parseBmp(bytes.value());
    if (!bmp.ok()) return false;
    if (width) *width = bmp.value().width;
    if (height) *height = bmp.value().height;
    return true;
  };
  out.gauge[0] = size("Images/jauge1.bmp", &out.gaugeWidth, &out.gaugeFillWidth);
  out.gauge[1] = size("Images/jauge2.bmp", nullptr, nullptr);
  out.gaugeImage = size("Images/jaugeg.bmp", nullptr, nullptr);
  if (const auto sneak = files.read("IAM/SNEAK"); sneak.ok()) loadPanelStrings(sneak.value(), out);
  return out;
}

// Vertices offset by half `g_dwScreenResolution` (width `>> 1`, height `>> 0x11`). Health gauge and radar flag: `Hud::drawMinimapBar`.
void drawShootCrosshair(int screenWidth, int screenHeight, int layer, render::Ui2dList& list) {
  ORIG_ADDR(0x0042e870);  // RenderShootHealthGauge (crosshair)
  static constexpr int32_t kQuads[4][4][2] = {{{-1, 12}, {1, 12}, {1, 4}, {-1, 4}},
                                              {{12, -1}, {12, 1}, {4, 1}, {4, -1}},
                                              {{-12, -1}, {-12, 1}, {-4, 1}, {-4, -1}},
                                              {{-1, -12}, {1, -12}, {1, -4}, {-1, -4}}};
  const int32_t cx = (screenWidth & 0xFFFF) >> 1, cy = (screenHeight & 0xFFFF) >> 1;
  for (const auto& q : kQuads) {
    render::Ui2dQuad quad;
    for (size_t k = 0; k < 4; ++k) quad.v[k] = {q[k][0] + cx, q[k][1] + cy, 0x00FFFFFFu};
    quad.flags = render::kUi2dGouraud;
    list.queueQuad(quad, layer);
  }
}

}  // namespace omikron::game::hud_draw

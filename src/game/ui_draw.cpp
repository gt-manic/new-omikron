#include "game/ui_draw.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "core/orig_addr.h"

namespace omikron::game::ui {

namespace {

using render::Ui2dQuad;
using render::Ui2dRect;
using render::Ui2dVertex;

uint32_t rgb(uint8_t r, uint8_t g, uint8_t b) { return uint32_t{r} << 16 | uint32_t{g} << 8 | uint32_t{b}; }

// `ftol`: truncation towards zero of `__ftol` (0x4115a0).
int32_t truncate(int64_t v) { return static_cast<int32_t>(v); }

}  // namespace

void queueTextBlits(const std::vector<TextCall>& calls, UiDrawEnv& env) {
  for (const TextCall& c : calls) {
    if (c.blit && env.list) {
      render::Ui2dTextBlit blit;
      blit.src = blit.dst = {c.blit->left, c.blit->top, c.blit->right, c.blit->bottom};
      blit.flags = 1;
      env.list->queueTextBlit(blit, static_cast<int>(c.priority));
    }
    if (env.text.calls) env.text.calls->push_back(c);
  }
}

void drawTextBox(UiDrawEnv& env, int x, int y, int right, int bottom, const std::string& text, const TextRenderParams& params) {
  std::vector<TextCall> local;
  std::vector<TextCall>* outer = env.text.calls;
  env.text.calls = &local;
  traceText(env.text, x, y, right, bottom, text, params);
  env.text.calls = outer;
  queueTextBlits(local, env);
}

// `GetScreenRatioX/Y` (0x429760 / 0x429790) return the INTEGER division width / 640 and height / 480 (as float: `FILD`); clamping
// an edge multiplies that ratio by the overshoot and truncates.
bool clampRectToScreen(Ui2dRect& src, Ui2dRect& dst, const TextScreen& screen) {
  ORIG_ADDR(0x00476d60);  // ClampRectToScreen
  const int width = screen.width & 0xFFFF, height = screen.height & 0xFFFF;
  if (dst.left > width || dst.right < 0 || dst.top > height || dst.bottom < 0) return false;
  const int ratioX = width / 640, ratioY = height / 480;
  if (dst.left < 0) {
    src.left -= truncate(static_cast<int64_t>(ratioX) * dst.left);
    dst.left = 0;
  }
  if (dst.top < 0) {
    src.top -= truncate(static_cast<int64_t>(ratioY) * dst.top);
    dst.top = 0;
  }
  if (dst.right > width) {
    src.right -= truncate(static_cast<int64_t>(ratioX) * (dst.right - width));
    dst.right = width;
  }
  if (dst.bottom > height) {
    src.bottom -= truncate(static_cast<int64_t>(ratioY) * (dst.bottom - height));
    dst.bottom = height;
  }
  return true;
}

// The element rectangle (4 corners, element color or bright red with 0x42000000): additive (0x40000020, priority = layer - 2),
// subtractive (0x40000040) or alpha; without device support the flag is 0 (the primitive is drawn as an outline).
void drawColoredQuad(const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x00476fe0);  // DrawColoredQuad
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  uint8_t r = e.display.colorR, g = e.display.colorG, b = e.display.colorB;
  if (e.flags(0x42000000u) != 0) {
    r = 0xFF;
    g = 0x32;
    b = 0x32;
  }
  Ui2dQuad q;
  const int x0 = scaleWidth(s, x), x1 = scaleWidth(s, x + e.display.w);
  const int y0 = scaleHeight(s, y), y1 = scaleHeight(s, y + e.display.h);
  q.v[0] = {x0, y0, 0};
  q.v[1] = {x1, y0, 0};
  q.v[2] = {x1, y1, 0};
  q.v[3] = {x0, y1, 0};
  const int priority = static_cast<int>(e.display.layer) - 2;
  uint32_t color = rgb(r, g, b);
  if (e.flags(0x40000020u) != 0) {
    q.flags = env.additiveSupported ? 1 : 0;
  } else if (e.flags(0x40000040u) != 0) {
    q.flags = env.subtractiveSupported ? 2 : 0;
  } else {
    // The decompiler gives the element's green byte when neither 0x40000010 nor 0x44000000 is set: dead branch for `DrawUiElement`
    // (which always passes one of them), unverified.
    uint8_t alpha = g;
    if (e.flags(0x40000010u) != 0) alpha = 200;
    else if (e.flags(0x44000000u) != 0) alpha = 100;
    color |= uint32_t{alpha} << 24;
    q.flags = env.alphaSupported ? 4 : 0;
  }
  for (Ui2dVertex& v : q.v) v.color = color;
  if (env.list) env.list->queueQuad(q, priority);
}

// Four bands (top, bottom, left, right) around the rectangle, 1 / 640 of the screen thick.
void drawBilinearQuad(int x, int y, int width, int height, uint32_t color, int layer, UiDrawEnv& env) {
  ORIG_ADDR(0x004777a0);  // DrawBilinearQuad
  const int t = scaleWidth(env.text.screen, 1);
  const int left = x - t, top = y - t, right = t + width + x, bottom = height + y, bottomOuter = t + height + y;
  const auto bar = [&](int ax, int ay, int bx, int by, int cx, int cy, int dx, int dy) {
    Ui2dQuad q;
    q.v[0] = {ax, ay, color};
    q.v[1] = {bx, by, color};
    q.v[2] = {cx, cy, color};
    q.v[3] = {dx, dy, color};
    q.flags = render::kUi2dAlpha;
    if (env.list) env.list->queueQuad(q, layer);
  };
  bar(left, top, right, top, right, y, left, y);                      // top
  bar(left, bottom, right, bottom, right, bottomOuter, left, bottomOuter);  // bottom
  bar(left, y, x, y, x, bottom, left, bottom);                         // left
  bar(x + width, y, right, y, right, bottom, x + width, bottom);        // right
}

// Copies the part of the screen image under the element. The source origin depends on the "lit" state (flags 0x40000008: always,
// 0x40000004: timer 1, 0x40000002: selected, with timer 1 if the element also has focus); the destination is the scaled box clamped
// to the screen; priority = layer.
void drawClippedQuad(const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x00476e60);  // DrawClippedQuad
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  if (env.image == 0) return;
  bool lit = false;
  if (e.flags(0x40000008u) != 0) {
    lit = true;
  } else if (e.flags(0x40000004u) != 0) {
    lit = env.text.timer1;
  } else if (e.flags(0x40000002u) != 0) {
    if (e.flags(0x20000002u) == 0) lit = false;
    else if (e.flags(0x20000001u) != 0) lit = env.text.timer1;
    else lit = true;
  } else {
    lit = e.flags(0x20000002u) != 0;
  }
  const int sx = lit ? e.display.litX : e.display.dimX;
  const int sy = lit ? e.display.litY : e.display.dimY;
  Ui2dRect src{sx, sy, sx + e.display.w, sy + e.display.h};
  Ui2dRect dst{scaleWidth(s, x), scaleHeight(s, y), scaleWidth(s, x + e.display.w), scaleHeight(s, y + e.display.h)};
  if (!clampRectToScreen(src, dst, s)) return;
  render::Ui2dBlit blit;
  blit.src = src;
  blit.dst = dst;
  blit.image = env.image;
  blit.flags = 1;
  if (env.list) env.list->queueBlit(blit, e.display.layer);
}

// Each arrow is an alpha triangle (`Queue2DPolygonCommand`, 0x428560), tip 20 pixels from the box, base at 5 pixels, 14 wide; the
// divisions by 2 are C divisions. Color: alpha = timer 2 low byte, then the element's R, G, B.
void drawUiDirectionArrows(const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x00477290);  // DrawUiDirectionArrows
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  const uint32_t color = uint32_t{env.timer2} << 24 | rgb(e.display.colorR, e.display.colorG, e.display.colorB);
  const int w = e.display.w, h = e.display.h;
  const auto triangle = [&](int x0, int y0, int x1, int y1, int x2, int y2) {
    render::Ui2dTriangle t;
    t.v[0] = {scaleWidth(s, x0), scaleHeight(s, y0), color};
    t.v[1] = {scaleWidth(s, x1), scaleHeight(s, y1), color};
    t.v[2] = {scaleWidth(s, x2), scaleHeight(s, y2), color};
    t.flags = render::kUi2dAlpha;
    if (env.list) env.list->queueTriangle(t, e.display.layer);
  };
  if (e.flags(0x40040000u) != 0) triangle(x - 0x14, h / 2 + y, x - 5, h / 2 - 7 + y, x - 5, h / 2 + 7 + y);
  if (e.flags(0x40080000u) != 0) triangle(x + 0x14 + w, h / 2 + y, x + 5 + w, h / 2 - 7 + y, x + 5 + w, h / 2 + 7 + y);
  if (e.flags(0x40100000u) != 0) triangle(w / 2 - 7 + x, y - 5, w / 2 + x, y - 0x14, w / 2 + 7 + x, y - 5);
  if (e.flags(0x40200000u) != 0) triangle(w / 2 - 7 + x, y + 5 + h, w / 2 + x, y + 0x14 + h, w / 2 + 7 + x, y + 5 + h);
}

// Triangle pointing at the focused element: apex 10 pixels left of the box at half its height h; the other two vertices 10 + h / 2
// pixels left (top at y, bottom at y + h / 2).
void drawUiArrowIndicator(const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x004775c0);  // DrawUiArrowIndicator
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  if (e.flags(0x20000001u) == 0) return;
  const uint32_t color = uint32_t{env.timer2} << 24 | rgb(e.display.colorR, e.display.colorG, e.display.colorB);
  const int h = e.display.h;
  render::Ui2dTriangle t;
  t.v[0] = {scaleWidth(s, x - h / 2 - 10), scaleHeight(s, y), color};
  t.v[1] = {scaleWidth(s, x - 10), scaleHeight(s, ((h + ((h >> 31) & 3)) >> 2) + y), color};
  t.v[2] = {scaleWidth(s, x - h / 2 - 10), scaleHeight(s, h / 2 + y), color};
  t.flags = render::kUi2dAlpha;
  if (env.list) env.list->queueTriangle(t, e.display.layer);
}

// `UpdateParticleElement(&DAT_006a4d20, instance, scaleW(w / 2 + x), scaleH(h / 2 + y), scaleW(w), scaleH(h))`, then the
// `DrawParticles` quads (alpha, priority 8).
void drawUiParticles(const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  ParticleEmitter::Frame frame;
  frame.x = scaleWidth(s, e.display.w / 2 + x);
  frame.y = scaleHeight(s, e.display.h / 2 + y);
  frame.w = scaleWidth(s, e.display.w);
  frame.h = scaleHeight(s, e.display.h);
  frame.timer3 = env.timer3;
  frame.red = e.flags(0x42000000u) != 0;
  frame.r = e.display.colorR;
  frame.g = e.display.colorG;
  frame.b = e.display.colorB;
  frame.alphaSupported = env.alphaSupported;
  frame.displayMode = env.displayMode;
  frame.delta = env.frameDelta;
  frame.rand = env.particleRand;
  for (const render::Ui2dQuad& q : env.emitter->update(frame)) {
    if (env.list) env.list->queueQuad(q, 8);
  }
}

void drawUiElement(const UiElementView& view, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x004764a0);  // DrawUiElement
  UiElementView e = view;
  if (env.beginElement) env.beginElement(e);
  if (e.display.preDraw != 0 && env.preDraw) env.preDraw(e.display.preDraw, e, page);

  // Each text run traced into the text surface queues a copy of its rectangle (`QueueTextBlitCommand`, flag 1, text priority).
  std::vector<TextCall> local;
  std::vector<TextCall>* outer = env.text.calls;
  env.text.calls = &local;
  drawUiElementText(e, page, env.text);
  env.text.calls = outer;
  queueTextBlits(local, env);

  if (e.flags(0x40000010u) != 0 || e.flags(0x44000000u) != 0) drawColoredQuad(e, page, env);

  if (e.flags(0x40000080u) != 0) {
    const TextScreen& s = env.text.screen;
    const int x = elementScreenX(page, e), y = elementScreenY(page, e);
    const uint8_t alpha = e.flags(0x40400000u) != 0 ? env.timer2 : 0;
    const uint32_t color = uint32_t{alpha} << 24 | rgb(e.display.colorR, e.display.colorG, e.display.colorB);
    drawBilinearQuad(scaleWidth(s, x), scaleHeight(s, y), scaleWidth(s, e.display.w), scaleHeight(s, e.display.h), color, e.display.layer, env);
  }

  if (e.flags(0x40000200u) != 0 && e.flags(0x20000001u) != 0 && env.instanceActive) {
    if (env.emitter != nullptr && env.particleRand) drawUiParticles(e, page, env);
    else ++env.unported["UpdateParticleElement"];
  }
  if (e.flags(0x403c0000u) != 0) drawUiDirectionArrows(e, page, env);
  if (e.flags(0x40000400u) != 0) drawUiArrowIndicator(e, page, env);
  if (e.flags(0x40000100u) != 0) drawClippedQuad(e, page, env);
}

UiElementView elementView(const System& ui, int index) {
  const Element& e = ui.element(index);
  UiElementView v;
  v.display = kElementDisplay[index];
  v.display.x = e.x;  // live layout (pages rewrite the box, color and layer)
  v.display.y = e.y;
  v.display.w = e.w;
  v.display.h = e.h;
  v.display.colorR = e.colorR;
  v.display.colorG = e.colorG;
  v.display.colorB = e.colorB;
  v.display.layer = e.layer;
  v.display.litX = e.litX;
  v.display.litY = e.litY;
  v.display.dimX = e.dimX;
  v.display.dimY = e.dimY;
  v.display.section = e.section();
  v.display.font = static_cast<uint8_t>(e.type & 0xFF);  // `+0x24`: rewritten by `ConfigureObjectRenderByType` (options cell font)
  v.f30 = e.f30;
  v.f34 = e.f34;
  v.f38 = e.f38;
  v.textIndex = static_cast<int16_t>(e.id & 0xFFFF);
  v.listIndex = e.listIndex;
  v.address = e.address;
  v.textProvider = e.text;
  return v;
}

// Tiles: arithmetic copied verbatim from the decompilation.
void drawPageBackground(const System& ui, int cls, UiDrawEnv& env) {
  ORIG_ADDR(0x00476040);  // DrawUiNumber
  if (!env.list) return;
  const Class& c = ui.cls(cls);
  if (ui.getRenderFlagBits(c, 0x40002000u) != 0 || env.image == 0) return;
  const TextScreen& s = env.text.screen;
  const int width = s.width & 0xFFFF, height = s.height & 0xFFFF;
  if (ui.getRenderFlagBits(c, 0x40000800u) == 0) {
    Ui2dQuad q;  // black background
    q.v[0] = {0, 0, 0};
    q.v[1] = {width, 0, 0};
    q.v[2] = {width, height, 0};
    q.v[3] = {0, height, 0};
    q.flags = 0;
    env.list->queueQuad(q, 0);
  }
  if (ui.getRenderFlagBits(c, 0x40004000u) != 0) {
    render::Ui2dBlit b;
    b.src = {0, 0, 640, 480};
    b.dst = {0, 0, scaleWidth(s, 640), scaleHeight(s, 480)};
    b.image = env.image;
    b.flags = 1;
    env.list->queueBlit(b, 3);
    return;
  }
  const int tileSet = kClassDisplay[ui.cls(cls).display].tileSet;
  if (tileSet < 0) return;
  const int8_t* tiles = kClassTiles[tileSet];
  for (int i = 0; i < 0x50; ++i) {
    const int col = i % 10, row = i / 10;
    render::Ui2dBlit b;
    b.dst.left = scaleWidth(s, 0x40) * col;
    b.dst.top = scaleHeight(s, 0x40) * row;
    b.dst.right = scaleWidth(s, 0x40) * (col + 1);
    b.dst.bottom = row + 1 != 8 ? scaleHeight(s, 0x40) * (row + 1) : scaleHeight(s, 0x40) * row + scaleHeight(s, 0x40) / 2;
    const int t = tiles[i];  // a signed `char`
    const int tc = t % 10, tr = t / 10;
    b.src.left = tc << 6;
    b.src.right = (tc + 1) * 0x40;
    if (row + 1 != 8) {
      b.src.top = tr * 0x40;
      b.src.bottom = tr + 1 == 8 ? b.src.top + 0x20 : (tr + 1) * 0x40;
    } else if (tr == 7) {
      b.src.top = 0x1C0;
      b.src.bottom = 0x1E0;
    } else {
      b.src.top = tr * 0x40 - 0x20;
      b.src.bottom = tr * 0x40 + 0x20;
    }
    b.image = env.image;
    b.flags = 1;
    env.list->queueBlit(b, 3);
  }
}

void drawPageViewport(const System& ui, int cls, int screen, UiDrawEnv& env) {
  ORIG_ADDR(0x00476290);  // SetUiViewport
  const Class& c = ui.cls(cls);
  uint8_t alpha = 0x28;
  if (ui.getRenderFlagBits(c, 0x40000800u) != 0) {
    alpha = 0x64;
    env.gameActive = true;
  }
  if (ui.getRenderFlagBits(c, 0x40001000u) == 0 || !env.list) return;
  const TextScreen& s = env.text.screen;
  const int width = s.width & 0xFFFF, height = s.height & 0xFFFF;
  const uint32_t color = uint32_t{alpha} << 24;
  Ui2dQuad q;
  q.v[0] = {0, 0, color};
  q.v[1] = {width, 0, color};
  q.v[2] = {width, height, color};
  q.v[3] = {0, height, color};
  q.flags = render::kUi2dAlpha;
  env.list->queueQuad(q, screen == 0x1F ? 0xC : 2);
}

void drawWidgetElements(System& ui, int cls, int widget, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x00476340);  // DrawUiChildElements
  const Widget& w = ui.widget(widget);
  const bool focused = ui.cls(cls).current >= 0 && static_cast<size_t>(ui.cls(cls).current) < ui.cls(cls).widgets.size() && ui.cls(cls).widgets[static_cast<size_t>(ui.cls(cls).current)] == widget;
  // Only the first `count` rows (`*param_3`): a shortened list (Sneak Memory, 5 of the inventory's 9 rows) leaves the rest undrawn.
  const size_t rows = std::min(static_cast<size_t>(std::max(w.count, 0)), w.elements.size());
  for (size_t i = 0; i < rows; ++i) {
    const int index = w.elements[i];
    UiElementView v = elementView(ui, index);
    if (v.flags(0x40008000u) != 0) ++env.unported["MovePointTowardTarget"];
    if (v.flags(0x40000001u) != 0) continue;  // hidden
    if (static_cast<int>(i) == w.index) {
      ui.setObjectRenderFlags(index, 0x20000002u, true);
      if (!focused) {
        ui.setObjectRenderFlags(index, 0x20000001u, false);
      } else {
        ui.setObjectRenderFlags(index, 0x20000001u, true);
        env.selectedElement = index;
      }
    } else {
      ui.setObjectRenderFlags(index, 0x20000001u, false);
      ui.setObjectRenderFlags(index, 0x20000002u, false);
    }
    v = elementView(ui, index);
    drawUiElement(v, page, env);
  }
}

void drawInstance(System& ui, const Instance& instance, UiDrawEnv& env) {
  ORIG_ADDR(0x00475a50);  // RenderUiElementSubtree
  const ScreenAsset* asset = screenAsset(instance.screen);
  // `GetInstanceRenderFlags(instance, 0x48000000)`: the previous page is drawn too.
  const bool both = instance.bothPages || (asset != nullptr && (asset->flags74 & 0x08000000u) != 0);
  const auto widgets = [&](int cls) {
    const PagePosition page = {ui.cls(cls).x, ui.cls(cls).y};
    for (int widget : ui.cls(cls).widgets) {
      if (widget < 0 || ui.getObjectSecondaryFlags(widget, 0x40000001u) != 0) continue;
      drawWidgetElements(ui, instance.cls, widget, page, env);
    }
  };
  const int cls = instance.cls;
  if (cls >= 0) {
    ui.stepPage(cls, env.frameDelta);  // one more frame of the page slide
    if (!both || cls != instance.prevCls) {  // background, veil and hook drawn once when both pages are side by side
      drawPageBackground(ui, cls, env);
      drawPageViewport(ui, cls, instance.screen, env);
      if (kClassDisplay[ui.cls(cls).display].drawHook == 0x00476490) {  // page draw hook (+0x0C): cloud overlay
        if (env.cloudOverlay) env.cloudOverlay();
        else ++env.unported["DrawCloudOverlayHook"];
      }
    }
    widgets(cls);
  }
  if (both && instance.prevCls >= 0 && instance.prevCls != cls) {
    ui.stepPage(instance.prevCls, env.frameDelta);
    widgets(instance.prevCls);
  }
}

}  // namespace omikron::game::ui

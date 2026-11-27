#include "game/screen_fade.h"

#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// `__ftol` (0x4115a0, truncation toward zero), keeping only the low byte as the original does (`MOV [ESP+0x10],AL`).
uint8_t ftolByte(double v) {
  if (!(v > -2147483649.0 && v < 2147483648.0)) return 0;  // 0x80000000: the x87 integer indefinite
  return static_cast<uint8_t>(static_cast<uint32_t>(static_cast<int32_t>(v)));
}

uint32_t grey(uint8_t v) { return static_cast<uint32_t>(v) * 0x010101u; }

render::Ui2dQuad quad(int x0, int y0, int x1, int y1, uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3, uint32_t flags) {
  render::Ui2dQuad q;
  q.v[0] = {x0, y0, c0};
  q.v[1] = {x1, y0, c1};
  q.v[2] = {x1, y1, c2};
  q.v[3] = {x0, y1, c3};
  q.flags = flags;
  return q;
}

}  // namespace

bool ScreenFade::startColorFade(int type, uint32_t rgb, int duration, int delay) {
  ORIG_ADDR(0x00451dc0);  // StartScreenColorFadeOverlay
  if (type_ != 0 && (type != 2 || type_ != 1)) return false;
  duration_ = static_cast<float>(duration);
  type_ = type;
  delay_ = static_cast<float>(delay);
  elapsed_ = 0;
  color_ = rgb;
  return true;
}

// Includes `BeginScreenFadeOutEffect` (0x451e10) and `BeginScreenFadeInEffect` (0x451e30).
void ScreenFade::setMode(int fadeOut) {
  ORIG_ADDR(0x0041e1b0);  // SetScreenFadeMode
  if (fadeOut != 0) {
    mode_ = 3;
    modeElapsed_ = 0;
    modeDuration_ = kBarDuration;
  } else if (mode_ == 3) {
    mode_ = 4;
    modeElapsed_ = 0;
    modeDuration_ = kBarDuration;
  }
}

// Only caller: `ResetEngineAndReloadAdventureScene`.
void ScreenFade::reset() {
  ORIG_ADDR(0x00451da0);  // ResetScreenFadeStates
  type_ = 0;
  mode_ = 0;
}

// Color fade: after its delay, a full-screen quad with byte `a` = ftol(time x 255 / duration) (fade) or ftol(255 - ...)
// (flash), 0xFF without duration. Black blends subtractively (2), white additively (1) with grey `a`, any other color in
// alpha (4) with high byte 0x80 | ((255 - a) >> 1): the share of BACKGROUND kept, never under half. Time advances after
// the quad; a fade holds at its duration, a flash ends. Bars: see the header; state 4 ends without drawing.
std::vector<ScreenFade::Overlay> ScreenFade::render(float dt, int width, int height, bool subtractive) {
  ORIG_ADDR(0x00451e60);  // RenderScreenFadeOverlays
  std::vector<Overlay> out;
  const int w = width & 0xFFFF, h = height & 0xFFFF;  // `g_dwScreenResolution`: width in the low word, height in the high word

  if (type_ >= 1 && type_ <= 2) {
    if (0.0f < delay_) {
      delay_ = static_cast<float>(static_cast<double>(delay_) - static_cast<double>(dt));
    } else {
      const int blend = color_ == 0 ? 2 : (color_ != 0xFFFFFFu ? 4 : 1);
      uint8_t a = 0xFF;
      if (duration_ != 0.0f) {
        const double ratio = static_cast<double>(elapsed_) * 255.0 / static_cast<double>(duration_);
        a = ftolByte(type_ == 1 ? ratio : 255.0 - ratio);
      }
      uint32_t color;
      if (blend == 4)
        color = (color_ & 0xFFFFFFu) | ((~static_cast<uint32_t>(a) & 0xFFFFFFFEu) << 23);  // bit 8 of ~a -> bit 31: alpha >= 0x80
      else
        color = grey(a);
      out.push_back({quad(0, 0, w, h, color, color, color, color, static_cast<uint32_t>(blend)), kPriority});
      const double next = static_cast<double>(elapsed_) + static_cast<double>(dt);  // `FST` keeps the unrounded sum for the comparison
      elapsed_ = static_cast<float>(next);
      if (static_cast<double>(duration_) < next) {
        if (type_ == 1)
          elapsed_ = duration_;
        else
          type_ = 0;
      }
    }
  }

  if (mode_ != 0) {
    const int bar = h * 64 / 480;  // 64 lines out of 480
    uint8_t outer, inner;          // [ESP+0x10]: outer bar edge, [ESP+0x14]: inner edge
    if (modeElapsed_ <= modeDuration_) {
      const uint8_t a = ftolByte(static_cast<double>(modeElapsed_) * 255.0 / static_cast<double>(modeDuration_));
      inner = a;
      outer = 0;
      if (mode_ == 3) outer = a < 0x80 ? static_cast<uint8_t>(a << 1) : 0xFF;
      if (mode_ == 4) {
        outer = static_cast<uint8_t>(~a);
        inner = static_cast<uint8_t>(outer >> 1);
      }
      modeElapsed_ = static_cast<float>(static_cast<double>(modeElapsed_) + static_cast<double>(dt));
    } else {
      if (mode_ == 4) {
        mode_ = 0;
        return out;
      }
      outer = inner = 0xFF;
    }
    const uint32_t in = grey(inner), ex = grey(outer);
    const uint32_t mode = subtractive ? 0xA : 0x8;  // Gouraud + subtractive, or Gouraud alone with zero colors
    const uint32_t cin = subtractive ? in : 0, cex = subtractive ? ex : 0;
    out.push_back({quad(0, h - bar, w, h, cin, cin, cex, cex, mode), kPriority});  // bottom bar: inner edge on top
    out.push_back({quad(0, bar, w, 0, cin, cin, cex, cex, mode), kPriority});      // top bar: inner edge at the bottom
  }
  return out;
}

}  // namespace omikron::game

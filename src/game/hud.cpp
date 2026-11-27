#include "game/hud.h"

#include <cmath>
#include <cstdint>

#include "core/orig_addr.h"

namespace omikron::game {

// Width (low word of `g_dwScreenResolution`) or height (high word) over the 640 × 480 reference, then, while the player
// swims, brought to the viewport size.
int Hud::Screen::scaleX(int x) const {
  ORIG_ADDR(0x00447a50);  // ScaleXToScreen
  const uint32_t w = width;
  if (w != 640) x = static_cast<int>(w * static_cast<uint32_t>(x)) / 640;
  if (swimming && w != 0) x = ((viewportRight - viewportLeft) * x) / static_cast<int>(w);
  return x;
}

int Hud::Screen::scaleY(int y) const {
  ORIG_ADDR(0x00447ab0);  // ScaleYToScreen
  const uint32_t h = height;
  if (h != 480) y = static_cast<int>(h * static_cast<uint32_t>(y)) / 480;
  if (swimming && h != 0) y = ((viewportHeight - viewportYOffset) * y) / static_cast<int>(h);
  return y;
}

int Hud::particleBase(const Screen& s) const {
  const uint32_t w = s.width;
  int base = w == 640 ? 0x18 : static_cast<int>((w * 0x18) / 640);
  if (s.swimming && w != 0) base = ((s.viewportRight - s.viewportLeft) * base) / static_cast<int>(w);
  return base;
}

int Hud::particleJitter(const Screen& s, int r) {
  const uint32_t w = s.width;
  int jitter = r % 3 - 1;
  if (w != 640) jitter = static_cast<int>(static_cast<uint32_t>(jitter) * w) / 640;
  if (s.swimming && w != 0) jitter = ((s.viewportRight - s.viewportLeft) * jitter) / static_cast<int>(w);
  return jitter;
}

// `param_2` is the start Y (0x16, not scaled), not a "type". Each particle: x = base + jitter (left: base; right:
// width - base), y = the given Y, age 0x20000000.
void Hud::initializeParticles(int side, int y) {
  ORIG_ADDR(0x00446c40);  // InitializeHudParticles
  const Screen s = host_.screen();
  const uint32_t caller = side == kLeft ? Caller::kInitLeft : Caller::kInitRight;
  for (Particle& p : particles_[static_cast<size_t>(side)]) {
    const int base = particleBase(s);
    const int jitter = particleJitter(s, rand(caller));
    p.x = jitter + (side == kLeft ? base : static_cast<int>(s.width) - base);
    p.y = y;
    p.age = 0x20000000;
  }
}

// Per particle: x += (rand() % 3) × direction (left -1, right +1), y -= rand() & 3, age += 0x04000000. Outside
// [3, width - 3] in x, under 3 in y or older than 0xF0000000, it is recycled (y = gauge level, x = base + jitter, age
// 0x20000000, one more draw); otherwise its diamond is queued (priority 5, flags 4). `level` 0x1CA (empty gauge at
// 640 × 480): nothing moves, nothing draws.
void Hud::updateParticles(int level, int side) {
  ORIG_ADDR(0x00446e20);  // UpdateHudParticles
  if (level == 0x1CA) return;
  const Screen s = host_.screen();
  const int direction = side == kLeft ? -1 : 1;
  for (Particle& p : particles_[static_cast<size_t>(side)]) {
    p.x += (rand(Caller::kMoveX) % 3) * direction;
    p.y -= rand(Caller::kMoveY) & 3;
    p.age += 0x04000000;
    if (p.x <= 2 || p.x >= static_cast<int>(s.width) - 2 || p.y <= 2 || p.age > 0xF0000000u) {
      p.y = level;
      const int base = particleBase(s);
      const int origin = side == kLeft ? base : static_cast<int>(s.width) - base;
      p.x = particleJitter(s, rand(Caller::kRespawn)) + origin;
      p.age = 0x20000000;
    } else {
      host_.drawParticle({side, p.x, p.y, kSideColor[side == kLeft ? 0 : 1] | p.age});
    }
  }
}

// Only the return value matters to the simulation (the rest is quads and blits, described by `GaugeView`): the level Y,
// from 22 (full) to 458 (empty) in reference coordinates, scaled.
int Hud::drawGauge(int percent, int side) {
  ORIG_ADDR(0x004480d0);  // DrawHudGauge
  const Screen s = host_.screen();
  const int top = s.scaleY(0x16);
  const int bottom = s.scaleY(0x1CA);
  const int level = ((bottom - top) * (100 - percent)) / 100 + top;
  host_.drawGauge({side, percent, level, barOffset_});
  return level;
}

// The value is clamped to [0, max], percent = value × 100 / max, the animation counter advances (texture offset = counter
// modulo gauge image width - 3). Mode 1: the horizontal swim timer bar, no particles. Otherwise (mode 2 also shows the stat
// panels for 4 s after `InitializeHudGauges`, signed compare) the gauge then its particles at the level it returned.
void Hud::drawBar(int value, int max, int side, int mode) {
  ORIG_ADDR(0x00447b10);  // DrawHudBar
  if (value < 0) value = 0;
  if (max < value) value = max;
  if (max == 0) return;  // Deviation: the original divides by zero (exception); never called that way
  const int percent = (value * 100) / max;
  ++barCounter_;
  const int span = gaugeImageWidth_ - 3;
  barOffset_ = span == 0 ? 0 : static_cast<int>(barCounter_) % span;
  if (mode == kSwimTimer) {
    host_.drawSwimTimer({percent, barOffset_});
    return;
  }
  if (mode == kStats && static_cast<int32_t>(host_.elapsedTime()) < static_cast<int32_t>(displayStart_ + kPanelDurationMs)) {
    host_.drawPanels({panelValues_, panelValues_[1], barOffset_});
  }
  const int level = drawGauge(percent, side);
  updateParticles(level, side);
}

// Both particle arrays (start Y 0x16), the time, then a copy of the player stats for the panels: 0x10, 0x13 / 41 (text
// index), 0x11, 3, 0x12, 2.
void Hud::initializeGauges() {
  ORIG_ADDR(0x00448fa0);  // InitializeHudGauges
  initializeParticles(kLeft, 0x16);
  initializeParticles(kRight, 0x16);
  displayStart_ = host_.elapsedTime();
  if (!host_.hasPlayer()) return;
  panelValues_[0] = host_.stat(-1, 0x10);
  panelValues_[1] = host_.stat(-1, 0x13) / 0x29;
  panelValues_[2] = host_.stat(-1, 0x11);
  panelValues_[3] = host_.stat(-1, 3);
  panelValues_[4] = host_.stat(-1, 0x12);
  panelValues_[5] = host_.stat(-1, 2);
}

// The caller (`TagCharacters`) checks the conditions (the character is the player, not shooting, stat neither 4 nor 5).
// Stat 1: mode 0, target and displayed values; otherwise mode 2 (the panels).
void Hud::onStatChange(int stat, int target, int display) {
  ORIG_ADDR(0x0041ce50);  // UpdateHudGaugesOnStatChange
  if (stat == 1) {
    gaugeMode_ = 0;
    gaugeTarget_ = target;
    gaugeDisplay_ = display;
  } else {
    gaugeMode_ = 2;
  }
  animationStart_ = host_.elapsedTime();
  initializeGauges();
}

// Signed compares, `IMUL`/`IDIV`. For 3 s from `g_dwHudGaugeAnimStart`: before the start time, the displayed value;
// from 0 to 2500 ms, `displayed + (target - displayed) × t / (2500 - t)`, which
// becomes the new displayed value (the recurrence overshoots the target near the end, `DrawHudBar` clamps); from 2500 to
// 3000 ms, the target. After that, `FUN_004490c0` (empty) and the animation stops.
void Hud::updateActiveGauge() {
  ORIG_ADDR(0x00468a04);  // UpdateAllCharacters (Active state tail)
  if (animationStart_ == 0) return;
  const int32_t now = static_cast<int32_t>(host_.elapsedTime());
  const int32_t start = static_cast<int32_t>(animationStart_);
  if (now < start + 3000) {
    if (now < start) {
      drawBar(gaugeDisplay_, kGaugeMax, kLeft, gaugeMode_);
      return;
    }
    if (now < start + 0x9C4) {
      const uint32_t elapsed = static_cast<uint32_t>(now - start);
      const int32_t product = static_cast<int32_t>(static_cast<uint32_t>(gaugeTarget_ - gaugeDisplay_) * elapsed);
      const int value = product / static_cast<int32_t>(0x9C4 - elapsed) + gaugeDisplay_;
      drawBar(value, kGaugeMax, kLeft, gaugeMode_);
      gaugeDisplay_ = value;
      return;
    }
    drawBar(gaugeTarget_, kGaugeMax, kLeft, gaugeMode_);
    return;
  }
  animationStart_ = 0;
}

// Health (stat 1, read as a `short`) of fighter A on the left in mode 2, then fighter B on the right in mode 0, out of 200.
void Hud::drawCharacterGauges(int slotA, int slotB) {
  ORIG_ADDR(0x00445160);  // DrawCharacterGauges
  const int a = static_cast<int16_t>(host_.stat(slotA, 1));
  const int b = static_cast<int16_t>(host_.stat(slotB, 1));
  drawBar(a, kGaugeMax, kLeft, kStats);
  drawBar(b, kGaugeMax, kRight, kGauge);
}

// Called while drawing the shoot screen 0x22 elements in `Flush2DRenderList` (`RenderUiElementWithStateCheck`). Element
// callback (+0x14): the crosshair (display only, `hud_draw::drawShootCrosshair`), the shoot health gauge in mode 0
// (`g_nShootHealthDisplay` out of 200), then render flag `0x40000001` on the radar element: set (hidden) if the radar is off
// or has no map file.
int Hud::drawMinimapBar(bool radarAvailable) {
  ORIG_ADDR(0x0042e870);  // RenderShootHealthGauge
  drawBar(shootHealth_, kGaugeMax, kLeft, kGauge);
  return radarAvailable ? 0 : 1;
}

// Element callback (+0x0C) of the shoot screen: negative shoot health is clamped to 0 (written back to the global), then
// full width = health × 0x1B2 / 100 and the rest up to 0x1C6. The decompiler's "magic" expression is the division by 100.
Hud::BarBounds Hud::computeBarBounds() {
  ORIG_ADDR(0x0042e670);  // ComputeShootHealthBarBounds
  if (shootHealth_ < 0) shootHealth_ = 0;
  BarBounds b;
  b.fill = static_cast<int16_t>((shootHealth_ * 0x1B2) / 100);
  b.rest = static_cast<int16_t>(0x1C6 - b.fill);
  return b;
}

// `UpdateHudRingsCounterText` (0x42e9e0): stat 5 of the active character (rings) written from the 4th char of the static
// text at 0x004C47F4 ("{C}" + 19 blanks).
std::string Hud::ringsCounterText(int rings) { return "{C}" + std::to_string(rings); }

// `FormatHudAmmoCounterText` (0x42eb60).
std::string Hud::recordCounterText(int value) { return value != -1 ? std::to_string(value) : std::string(); }

// Both formats (0x004C4834, 0x004C484C) are identical. Product and difference are done on the x87 stack, `_ftol` truncates
// to 64 bits (low word kept), `IDIV` gives a remainder with the dividend's sign. The decompiler loses the computation.
std::string Hud::mecaCoordinateText(bool first, float x, float z) {
  ORIG_ADDR(0x0042e6c0);  // FormatColorCommandString
  const double v = first ? static_cast<double>(x) * z : static_cast<double>(x) - static_cast<double>(z) * -100.0;
  const int32_t n = std::isfinite(v) && std::fabs(v) < 9.2e18 ? static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(v)))) : 0;
  return "{C}{M}{I255255255}" + std::to_string(n % 100000);
}

}  // namespace omikron::game

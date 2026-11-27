#include "game/ui_particles.h"

#include <cmath>
#include <cstring>

#include "core/orig_addr.h"

namespace omikron::game::ui {

namespace {

// `__ftol` (0x4115a0): truncation toward zero.
int32_t truncate(double v) { return static_cast<int32_t>(v); }

// Step toward the target (gap * fraction * `dt`), at least one pixel in the right direction: 0 <= v < 1 gives 1,
// -1 < v < 0 gives -1.
int32_t step(double v) {
  if (v < 0.0 || !(v < 1.0)) {
    if (v > 0.0 || v <= -1.0) return truncate(v);
    return -1;
  }
  return 1;
}

}  // namespace

// Flags: 0x3D8400 if width and height are within a ratio of 2, else 0x398400. Radii: the smaller side for both (0x80000),
// halved (0x40000). Per particle: scale 1.0 (0x1000: random; 0x2000: 1 - i * 0.05625), distance fraction 0.5 - i * 0.0125
// (0x8000; 0x4000: random); angle (`rand() % 360`) and angular speed ((`rand() % 300` + 10) * 0.001) always draw; radii: 0 if
// < 1, else `rand() % radius` (0x10000), i * radius / 16 (0x20000) or the radius.
void ParticleEmitter::initialize(const Frame& f) {
  ORIG_ADDR(0x00478fe0);  // InitializeParticleSystem
  targetX_ = f.x;
  targetY_ = f.y;
  width_ = f.w;
  height_ = f.h;
  sprite_ = f.sprite;
  flags_ = 0x398400;
  if (f.w < f.h * 2 && f.h < f.w * 2) flags_ = 0x3D8400;
  int32_t rx, ry;
  if ((flags_ & 0x80000) != 0) {
    rx = ry = f.w < f.h ? f.w : f.h;
  } else {
    rx = f.w;
    ry = f.h;
  }
  if ((flags_ & 0x40000) != 0) {
    rx /= 2;
    ry /= 2;
  }
  int32_t accX = 0, accY = 0;
  for (int i = 0; i < kCount; ++i) {
    Particle& p = particles_[static_cast<size_t>(i)];
    if ((flags_ & 0x1000) != 0) p.scale = static_cast<float>(static_cast<double>(f.rand() % 0x5A + 10) * static_cast<double>(0.01f));
    else if ((flags_ & 0x2000) != 0) p.scale = static_cast<float>(1.0 - static_cast<double>(i) * static_cast<double>(0.9f) * 0.0625);
    else p.scale = 1.0f;
    if ((flags_ & 0x4000) != 0) p.speed = static_cast<float>(static_cast<double>(f.rand() % 400 + 300) * static_cast<double>(0.001f));
    else if ((flags_ & 0x8000) != 0) p.speed = static_cast<float>(static_cast<double>(0.5f) - static_cast<double>(i) * static_cast<double>(0.2f) * 0.0625);
    else p.speed = 1.0f;
    p.angle = static_cast<float>(f.rand() % 0x168);
    p.angleSpeed = static_cast<float>(static_cast<double>(f.rand() % 300 + 10) * static_cast<double>(0.001f));
    if (rx < 1) p.radiusX = 0;
    else if ((flags_ & 0x10000) != 0) p.radiusX = f.rand() % rx;
    else if ((flags_ & 0x20000) != 0) p.radiusX = truncate(static_cast<double>((accX + ((accX >> 31) & 0xF)) >> 4));
    else p.radiusX = rx;
    if (ry < 1) p.radiusY = 0;
    else if ((flags_ & 0x10000) != 0) p.radiusY = f.rand() % ry;
    else if ((flags_ & 0x20000) != 0) p.radiusY = truncate(static_cast<double>((accY + ((accY >> 31) & 0xF)) >> 4));
    else p.radiusY = ry;
    accX += rx;
    accY += ry;
  }
}

std::vector<render::Ui2dQuad> ParticleEmitter::update(const Frame& f) {
  ORIG_ADDR(0x00479920);  // UpdateParticleElement
  if (targetX_ != f.x || targetY_ != f.y || width_ != f.w || height_ != f.h) initialize(f);

  {  // each particle moves (target - position) * fraction; the drawn position restarts from the position
    ORIG_ADDR(0x00479220);  // UpdateParticlePositions
    targetX_ = f.x;
    targetY_ = f.y;
    for (Particle& p : particles_) {
      if (p.x != targetX_) p.x += step(static_cast<double>(targetX_ - p.x) * static_cast<double>(p.speed) * static_cast<double>(f.delta));
      if (p.y != targetY_) p.y += step(static_cast<double>(targetY_ - p.y) * static_cast<double>(p.speed) * static_cast<double>(f.delta));
      p.drawX = p.x;
      p.drawY = p.y;
    }
  }
  {  // the current size moves toward (target size * scale) the same way
    ORIG_ADDR(0x00479340);  // UpdateParticleSizes
    width_ = f.w;
    height_ = f.h;
    for (Particle& p : particles_) {
      const double wantX = static_cast<double>(width_) * static_cast<double>(p.scale);
      if (p.sizeX != truncate(wantX)) p.sizeX += step((wantX - static_cast<double>(p.sizeX)) * static_cast<double>(p.speed) * static_cast<double>(f.delta));
      const double wantY = static_cast<double>(height_) * static_cast<double>(p.scale);
      if (p.sizeY != truncate(wantY)) p.sizeY += step((wantY - static_cast<double>(p.sizeY)) * static_cast<double>(p.speed) * static_cast<double>(f.delta));
    }
  }
  if ((flags_ & 0x400) != 0) {  // angle advances (kept in [0, 360)) and offsets the drawn position on a circle
    for (Particle& p : particles_) {
      // x87 extended precision: 360 is subtracted from the sum before it is rounded to float.
      const double sum = static_cast<double>(p.angle) + static_cast<double>(p.angleSpeed) * static_cast<double>(f.delta);
      float angle = static_cast<float>(sum);
      if (sum >= 360.0) angle = static_cast<float>(sum - 360.0);
      else if (sum < 0.0) angle = static_cast<float>(sum - -360.0);
      p.angle = angle;
      p.drawX += truncate(std::cos(static_cast<double>(angle)) * static_cast<double>(p.radiusX));
      p.drawY += truncate(std::sin(static_cast<double>(angle)) * static_cast<double>(p.radiusY));
    }
  }
  if ((flags_ & 0x800) != 0) {  // jitter: two `rand() % 20 - 10` per particle
    for (Particle& p : particles_) {
      const int dx = f.rand() % 20 - 10;
      const int dy = f.rand() % 20 - 10;
      p.drawX += dx;
      p.drawY += dy;
    }
  }
  uint8_t r = f.r, g = f.g, b = f.b;
  if (f.red) {
    r = 0xFF;
    g = 0x32;
    b = 0x32;
  }
  color_ = uint32_t{f.timer3} << 24 | uint32_t{r} << 16 | uint32_t{g} << 8 | b;
  for (Particle& p : particles_) p.color = color_;

  std::vector<render::Ui2dQuad> out;
  if ((flags_ & 0x200000) != 0) {
    ORIG_ADDR(0x004795f0);  // DrawParticles
    const auto quad = [&](int cx, int cy, int sx, int sy, uint32_t color) {
      render::Ui2dQuad q;
      const int x0 = cx - sx / 2, y0 = cy - sy / 2, x1 = sx / 2 + cx, y1 = sy / 2 + cy;
      q.v[0] = {x0, y0, color};
      q.v[1] = {x1, y0, color};
      q.v[2] = {x1, y1, color};
      q.v[3] = {x0, y1, color};
      q.flags = render::kUi2dAlpha;
      out.push_back(q);
    };
    if (f.displayMode != 2 && f.alphaSupported) {
      for (const Particle& p : particles_) quad(p.drawX, p.drawY, p.sizeX, p.sizeY, p.color);
    } else {
      quad(targetX_, targetY_, width_, height_, color_);
    }
  }
  return out;
}

}  // namespace omikron::game::ui

namespace omikron::game::ui {

std::vector<uint8_t> ParticleEmitter::dump() const {
  std::vector<uint8_t> out;
  const auto put = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  const auto putFloat = [&](float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    put(bits);
  };
  for (uint32_t v : {static_cast<uint32_t>(targetX_), static_cast<uint32_t>(targetY_), static_cast<uint32_t>(width_), static_cast<uint32_t>(height_), color_, sprite_, 0u, 0u, 0u, 0u, 0u, flags_}) put(v);
  for (const Particle& p : particles_) {
    put(static_cast<uint32_t>(p.x));
    put(static_cast<uint32_t>(p.y));
    put(static_cast<uint32_t>(p.drawX));
    put(static_cast<uint32_t>(p.drawY));
    putFloat(p.scale);
    put(static_cast<uint32_t>(p.sizeX));
    put(static_cast<uint32_t>(p.sizeY));
    putFloat(p.speed);
    put(static_cast<uint32_t>(p.radiusX));
    put(static_cast<uint32_t>(p.radiusY));
    putFloat(p.angle);
    putFloat(p.angleSpeed);
    put(p.color);
  }
  return out;
}

}  // namespace omikron::game::ui

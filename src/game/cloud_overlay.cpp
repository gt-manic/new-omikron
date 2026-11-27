#include "game/cloud_overlay.h"

#include <algorithm>
#include <cmath>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// `__ftol` (0x4115a0): truncation toward zero.
int32_t truncate(double v) { return static_cast<int32_t>(v); }

uint16_t surfaceColor(int r, int g, int b) {  // `ConvertRgbToSurfaceColor` in 5-6-5, then 0 becomes 1
  const uint16_t v = static_cast<uint16_t>((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
  return v == 0 ? 1 : v;
}

int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

}  // namespace

// The 64-color palette (`g_wCloudBumpPalette`; the function writes 256 identical rows of 64): 32 from red to dark blue, then 32
// light blues, each channel a linear ramp divided by 32 toward zero.
Result<CloudOverlay> CloudOverlay::load(std::span<const uint8_t> bmp) {
  ORIG_ADDR(0x004b2220);  // LoadCloudBitmap
  if (bmp.size() < 0x36) return fail("CLOUD.BMP: file too short");
  const auto u32 = [&](size_t at) { return static_cast<uint32_t>(bmp[at]) | static_cast<uint32_t>(bmp[at + 1]) << 8 | static_cast<uint32_t>(bmp[at + 2]) << 16 | static_cast<uint32_t>(bmp[at + 3]) << 24; };
  const int width = static_cast<int>(u32(0x12)), height = static_cast<int>(u32(0x16));
  uint32_t colors = u32(0x2E);
  if (colors == 0) colors = 0x100;
  const size_t data = 0x36 + static_cast<size_t>(colors) * 4;
  if (width != 256 || height != 256 || bmp.size() < data + 256 * 256) return fail("CLOUD.BMP: expected 256 x 256 indices");
  CloudOverlay out;
  out.bitmap_.resize(256 * 256);
  for (int y = 0; y < 256; ++y) {  // file rows are bottom-up: flip them
    std::copy_n(bmp.begin() + static_cast<std::ptrdiff_t>(data) + (255 - y) * 256, 256, out.bitmap_.begin() + y * 256);
  }
  for (int i = 0; i < 32; ++i) {
    out.palette_[static_cast<size_t>(i)] = surfaceColor(clamp255((0xFD1 - 0x6F * i) / 32), clamp255((0x3B3 - 0xD * i) / 32), clamp255((0xD + 0xD * i) / 32));
    out.palette_[static_cast<size_t>(32 + i)] = surfaceColor(clamp255((0x260 + 0x13 * i) / 32), clamp255((0x220 + 0x5E * i) / 32), clamp255((0x1A0 + 0x5C * i) / 32));
  }
  return out;
}

// Rows: ftol(32 cos b + 64 cos a) & 0xFF; columns: ftol(48 (cos c + cos d)) & 0xFF, phases stepping per row / column.
// Trap: the x87 operands are not those the decompiler's stack suggests; the order here was checked by running the machine code.
void CloudOverlay::updateTables() {
  ORIG_ADDR(0x004b1f40);  // UpdateCloudWaveOffsets
  state_.a -= -0.009925;
  state_.b -= 0.013915;
  state_.c -= 0.007685;
  state_.d -= -0.015635;
  double a = state_.a, b = state_.b;
  for (uint8_t& row : rows_) {
    row = static_cast<uint8_t>(truncate(std::cos(b) * 32.0 - std::cos(a) * -64.0) & 0xFF);
    b -= -0.0067;
    a -= 0.0043;
  }
  double c = state_.c, d = state_.d;
  for (uint8_t& column : columns_) {
    column = static_cast<uint8_t>(truncate((std::cos(c) + std::cos(d)) * 48.0) & 0xFF);
    c -= -0.0057;
    d -= 0.0099;
  }
  if (margin_ == 0) return;
  // Deviation (widescreen, see `setMargin`): column k for k in -margin .. 639 + margin; past 639 the loop goes on, below 0 it steps back.
  std::copy(columns_.begin(), columns_.end(), wideColumns_.begin() + margin_);
  for (int k = 640; k < 640 + margin_; ++k) {
    wideColumns_[static_cast<size_t>(k + margin_)] = static_cast<uint8_t>(truncate((std::cos(c) + std::cos(d)) * 48.0) & 0xFF);
    c -= -0.0057;
    d -= 0.0099;
  }
  c = state_.c, d = state_.d;
  for (int k = -1; k >= -margin_; --k) {
    c -= 0.0057;
    d -= -0.0099;
    wideColumns_[static_cast<size_t>(k + margin_)] = static_cast<uint8_t>(truncate((std::cos(c) + std::cos(d)) * 48.0) & 0xFF);
  }
}

void CloudOverlay::setMargin(int margin) {
  margin = std::max(margin, 0);
  if (margin == margin_) return;
  margin_ = margin;
  wideColumns_.assign(margin_ > 0 ? static_cast<size_t>(kWidth + 2 * margin_) : 0, 0);
  surface_.assign(static_cast<size_t>(width()) * kHeight, 0);
}

// Pass 1 fills the texture backwards with palette[((dx (x - cx) + dy (y - cy)) >> 5) + 0x20], clamped to 0..63, dx / dy the signed
// 8-bit differences with the right and lower pixels (wrapping).
// Pass 2: screen (x, y) = texture[(col[639 - x] + y) & 0xFF][(row[479 - y] + x) & 0xFF].
// `angle2` is advanced but never used.
void CloudOverlay::render() {
  ORIG_ADDR(0x004b1b00);  // RenderCloudOverlay
  lightX_ = truncate(std::cos(state_.angle) * 64.0) + 0x80;
  lightY_ = truncate(std::sin(state_.angle) * 64.0) + 0x80;
  state_.angle -= -0.0785;
  state_.angle2 -= 0.0815;
  updateTables();
  for (int y = 255; y >= 0; --y) {
    for (int x = 255; x >= 0; --x) {
      const int at = y << 8 | x;
      const int p = bitmap_[static_cast<size_t>(at)];
      const int right = bitmap_[static_cast<size_t>(y << 8 | ((x + 1) & 0xFF))];
      const int below = bitmap_[static_cast<size_t>(((y + 1) & 0xFF) << 8 | x)];
      const int dx = static_cast<int8_t>(static_cast<uint8_t>(p - right));
      const int dy = static_cast<int8_t>(static_cast<uint8_t>(p - below));
      int shade = ((dx * (x - lightX_) + dy * (y - lightY_)) >> 5) + 0x20;
      shade = std::clamp(shade, 0, 0x3F);
      texture_[static_cast<size_t>((255 - y) * 256 + (255 - x))] = palette_[static_cast<size_t>(shade)];
    }
  }
  if (margin_ == 0) {
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        const int hi = (columns_[static_cast<size_t>(639 - x)] + y) & 0xFF;
        const int lo = (rows_[static_cast<size_t>(479 - y)] + x) & 0xFF;
        surface_[static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)] = texture_[static_cast<size_t>(hi << 8 | lo)];
      }
    }
    return;
  }
  // Widescreen: same read for x in -margin .. 639 + margin, from the extended column table; the texture wraps.
  const int w = width();
  for (int y = 0; y < kHeight; ++y) {
    for (int sx = 0; sx < w; ++sx) {
      const int x = sx - margin_;
      const int hi = (wideColumns_[static_cast<size_t>(639 - x + margin_)] + y) & 0xFF;
      const int lo = (rows_[static_cast<size_t>(479 - y)] + x) & 0xFF;
      surface_[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(sx)] = texture_[static_cast<size_t>(hi << 8 | lo)];
    }
  }
}

std::vector<uint32_t> CloudOverlay::rgba() const {
  std::vector<uint32_t> out(surface_.size());
  for (size_t i = 0; i < surface_.size(); ++i) {
    const uint32_t v = surface_[i];
    const uint32_t r5 = v >> 11, g6 = (v >> 5) & 0x3F, b5 = v & 0x1F;
    out[i] = 0xFF000000u | ((b5 << 3 | b5 >> 2) << 16) | ((g6 << 2 | g6 >> 4) << 8) | (r5 << 3 | r5 >> 2);
  }
  return out;
}

}  // namespace omikron::game

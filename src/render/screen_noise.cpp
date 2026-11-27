#include "render/screen_noise.h"

#include <algorithm>

#include "core/orig_addr.h"

namespace omikron::render {

namespace {

struct Token {
  int32_t source = -1;
  uint16_t value = 0;
  uint16_t mask = 0;
};

// `rand()` callers: the address after each call.
constexpr uint32_t kCallerInit = 0x00432A97, kCallerShift = 0x00432AD3, kCallerStampColor = 0x00432B62, kCallerStampX = 0x00432B7B, kCallerStampY = 0x00432B9A;
constexpr uint32_t kCallerDensity = 0x00432E9E, kCallerBands = 0x00432ED0;
// Eight bands: the call choosing the shift, then the call of each step of the dot loop.
constexpr uint32_t kCallerBandShift[8] = {0x00432BEB, 0x00432C48, 0x00432C9A, 0x00432CEB, 0x00432D3D, 0x00432D8E, 0x00432DE0, 0x00432E32};
constexpr uint32_t kCallerBandStep[8] = {0x00432C1B, 0x00432C78, 0x00432CC9, 0x00432D1B, 0x00432D6C, 0x00432DBE, 0x00432E10, 0x00432E5F};
// Band shift in pixels: `(rand & 7) + kBandShift[k]` (the `LEA`s are -8, -8, 0, -4, 0, -8, -4, -8 bytes).
constexpr int kBandShift[8] = {-4, -4, 0, -2, 0, -4, -2, -4};

}  // namespace

uint16_t noiseGrey565(uint8_t v) { return static_cast<uint16_t>((v >> 3) << 11 | (v >> 2) << 5 | (v >> 3)); }

uint32_t expand565(uint16_t v) {
  const uint32_t r5 = (v >> 11) & 31, g6 = (v >> 5) & 63, b5 = v & 31;
  return 0xFF000000u | ((b5 << 3 | b5 >> 2) << 16) | ((g6 << 2 | g6 >> 4) << 8) | (r5 << 3 | r5 >> 2);
}

uint16_t quantize565(uint32_t abgr) {
  const uint32_t r = abgr & 0xFF, g = (abgr >> 8) & 0xFF, b = (abgr >> 16) & 0xFF;
  return static_cast<uint16_t>((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

// The decompiler loses the parameters (`unaff_` variables): read the disassembly. Steps: (1) if `rand() % 25 == 0`, (height + 1) / 2
// times, two consecutive rows are copied shifted by -2..+1 pixels (one draw per pair); (2) while sparseness is positive, gray dots
// (`rand() & 3`) are sown row by row, x step `rand() % (sparseness + 0x50)`, row step `rand() % (sparseness + 0x28)`; (3) if bands
// are on, eight rows two apart from y + row are shifted (-4..+3 each) then ORed every 1 to 4 pixels with lighter and lighter grays;
// (4) row += 4, sparseness decreases and restarts at 8 one time in 30; past height - 16 the row resets and bands relight one time in 3.
std::shared_ptr<const NoiseEffect> ScreenNoise::render(int x, int y, int width, int height, int surfaceWidth, int surfaceHeight, const Rand& rand) {
  ORIG_ADDR(0x00432940);  // RenderScreenNoiseOverlay
  const int pitch = std::max(1, surfaceWidth);
  const int64_t total = static_cast<int64_t>(pitch) * std::max(0, surfaceHeight);
  const uint16_t grey[12] = {noiseGrey565(0x80), noiseGrey565(0x50), noiseGrey565(0x04), noiseGrey565(0x60), noiseGrey565(0x08), noiseGrey565(0x08),
                             noiseGrey565(0x10), noiseGrey565(0x10), noiseGrey565(0x20), noiseGrey565(0x20), noiseGrey565(0x40), noiseGrey565(0x80)};

  // Only the rows the effect can touch (y to y + height + 16) are held; elsewhere a pixel is itself.
  const int64_t firstRow = std::clamp<int64_t>(y, 0, surfaceHeight);
  const int64_t lastRow = std::clamp<int64_t>(static_cast<int64_t>(y) + std::max(height, 0) + 18, firstRow, surfaceHeight);
  const int64_t base = firstRow * pitch;
  std::vector<Token> window(static_cast<size_t>((lastRow - firstRow) * pitch));
  for (size_t i = 0; i < window.size(); ++i) window[i].source = static_cast<int32_t>(base + static_cast<int64_t>(i));
  const auto inWindow = [&](int64_t index) { return index >= base && index < base + static_cast<int64_t>(window.size()); };
  // Outside the surface reads as black (the original reads neighboring memory, at most one pixel past the screen edge).
  const auto at = [&](int64_t index) -> Token { return inWindow(index) ? window[static_cast<size_t>(index - base)] : (index >= 0 && index < total ? Token{static_cast<int32_t>(index), 0, 0} : Token{-1, 0, 0}); };
  const auto put = [&](int64_t index, const Token& t) {
    if (inWindow(index)) window[static_cast<size_t>(index - base)] = t;
  };
  // `memmove` of n pixels.
  const auto move = [&](int64_t dst, int64_t src, int count) {
    std::vector<Token> copy;
    copy.reserve(static_cast<size_t>(std::max(count, 0)));
    for (int i = 0; i < count; ++i) copy.push_back(at(src + i));
    for (int i = 0; i < count; ++i) put(dst + i, copy[static_cast<size_t>(i)]);
  };

  // (1) shifted row pairs.
  if (rand(kCallerInit) % 25 == 0 && height > 0) {
    int64_t ptr = static_cast<int64_t>(y) * pitch + x;
    for (int count = (height + 1) >> 1; count > 0; --count) {
      const int shift = (rand(kCallerShift) & 3) - 2;
      move(ptr, ptr + shift, width);
      ptr += pitch;
      move(ptr, ptr + shift, width);
      ptr += pitch;
    }
  }

  // (2) gray dots.
  if (density > 0) {
    const int yEnd = y + height, xEnd = x + width;
    int row = y;
    if (row < yEnd) {
      do {
        int col = x;
        if (col < xEnd) {
          const int64_t rowBase = static_cast<int64_t>(pitch) * row;
          do {
            put(rowBase + col, Token{-1, grey[rand(kCallerStampColor) & 3], 0});
            col += rand(kCallerStampX) % (density + 0x50);
          } while (col < xEnd);
        }
        row += rand(kCallerStampY) % (density + 0x28);
      } while (row < yEnd);
    }
  }

  // (3) eight bands.
  if (bands != 0) {
    int64_t ptr = (static_cast<int64_t>(y) + offset) * pitch + x;
    for (int k = 0; k < 8; ++k) {
      if (k > 0) ptr += 2 * static_cast<int64_t>(pitch);
      const int shift = (rand(kCallerBandShift[k]) & 7) + kBandShift[k];
      move(ptr, ptr + shift, width);
      for (int64_t p = ptr; p < ptr + width;) {
        Token t = at(p);
        t.mask = static_cast<uint16_t>(t.mask | grey[4 + k]);
        put(p, t);
        p += (rand(kCallerBandStep[k]) & 3) + 1;
      }
    }
  }

  // (4) state.
  offset += 4;
  if (density > 0) --density;
  if (density == 0 && rand(kCallerDensity) % 30 == 0) density = 8;
  if (offset + 0x10 > height) {
    offset = 0;
    bands = rand(kCallerBands) % 3 == 0 ? 1 : 0;
  }

  auto effect = std::make_shared<NoiseEffect>();
  effect->pitch = pitch;
  for (size_t i = 0; i < window.size(); ++i) {
    const int32_t index = static_cast<int32_t>(base + static_cast<int64_t>(i));
    const Token& t = window[i];
    if (t.source != index || t.mask != 0) effect->entries.push_back({index, t.source, t.value, t.mask});
  }
  return effect;
}

void applyNoise(const NoiseEffect& effect, std::vector<uint32_t>& pixels, int width, int height) {
  if (effect.pitch <= 0) return;
  const auto read = [&](int32_t index, bool& ok) -> uint32_t {
    const int sx = index % effect.pitch, sy = index / effect.pitch;
    ok = index >= 0 && sx < width && sy < height;
    return ok ? pixels[static_cast<size_t>(sy) * static_cast<size_t>(width) + static_cast<size_t>(sx)] : 0u;
  };
  std::vector<uint32_t> out(effect.entries.size(), 0);
  std::vector<char> valid(effect.entries.size(), 0);
  for (size_t i = 0; i < effect.entries.size(); ++i) {  // sources are read before any write
    const NoiseEffect::Entry& e = effect.entries[i];
    uint16_t v = e.value;
    if (e.source >= 0) {
      bool ok = false;
      const uint32_t px = read(e.source, ok);
      if (!ok) continue;
      v = quantize565(px);
    }
    out[i] = expand565(static_cast<uint16_t>(v | e.mask));
    valid[i] = 1;
  }
  for (size_t i = 0; i < effect.entries.size(); ++i) {
    if (!valid[i]) continue;
    const int32_t index = effect.entries[i].index;
    const int x = index % effect.pitch, y = index / effect.pitch;
    if (x < width && y < height) pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] = out[i];
  }
}

}  // namespace omikron::render

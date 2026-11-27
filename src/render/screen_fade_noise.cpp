#include "render/screen_fade_noise.h"

#include <algorithm>
#include <unordered_map>

#include "core/orig_addr.h"
#include "render/screen_noise.h"

namespace omikron::render {

namespace {

// Return addresses of the two `rand()` calls: step along the band, then band skip.
constexpr uint32_t kCallerStep = 0x0043301B, kCallerBand = 0x00433035;

using Segments = std::vector<ShiftSegment>;

// Low half of a double-word `SHL`: the top bit goes to the other word. A segment shifted by 16 or more is empty.
void shiftLeft(Segments& segments) {
  for (ShiftSegment& s : segments) {
    ++s.shift;
    s.mask = static_cast<uint16_t>(s.mask << 1);
  }
  segments.erase(std::remove_if(segments.begin(), segments.end(), [](const ShiftSegment& s) { return s.mask == 0 || s.shift >= 16; }), segments.end());
}

// Each segment's top bit enters bit 0 of the next word.
void carryInto(const Segments& low, Segments& high) {
  for (const ShiftSegment& s : low) {
    if ((s.mask & 0x8000) == 0) continue;
    const int shift = s.shift - 15;
    if (shift <= -16) continue;
    high.push_back({s.source, static_cast<int8_t>(shift), 1});
  }
}

// Merges segments with the same source and shift (masks ORed), in canonical order.
void merge(Segments& segments) {
  std::sort(segments.begin(), segments.end(), [](const ShiftSegment& a, const ShiftSegment& b) { return a.source != b.source ? a.source < b.source : a.shift < b.shift; });
  size_t out = 0;
  for (size_t i = 0; i < segments.size(); ++i) {
    if (out > 0 && segments[out - 1].source == segments[i].source && segments[out - 1].shift == segments[i].shift) segments[out - 1].mask |= segments[i].mask;
    else segments[out++] = segments[i];
  }
  segments.resize(out);
}

}  // namespace

uint16_t shiftSegmentValue(const ShiftSegment& s, uint16_t pixel) {
  const uint32_t shifted = s.shift >= 0 ? static_cast<uint32_t>(pixel) << s.shift : static_cast<uint32_t>(pixel) >> -s.shift;
  return static_cast<uint16_t>(shifted & s.mask);
}

void ScreenFadeNoise::start(uint32_t now) {
  ORIG_ADDR(0x00432f20);  // StartScreenFadeNoise
  active_ = true;
  start_ = now;
}

// Past `start + 2000` (signed compare) the effect turns off. Otherwise `n = (t * 15) / 2000 + 6` (t in ms) and, from the top of
// the surface, each band spans `2 * pitch` bytes, i.e. two lines (the original's pitch is in bytes while the loop counts 16-bit
// words; kept). In a band each step shifts the double word at `q` (pixels `q`, `q + 1`) and advances `rand() % (2 n)` pixels
// (a zero step shifts the same double word again); the next band starts `(rand() % n) * 2` lines + 1 pixel further.
// The decompiler mislabels screen height and width (0x90dfe6, 0x907fbc, set by `InitDirectDraw`) as pitch and depth.
std::shared_ptr<const ShiftEffect> ScreenFadeNoise::apply(uint32_t now, int width, int height, const Rand& rand) {
  ORIG_ADDR(0x00432f40);  // ApplyScreenFadeNoise
  if (!active_) return nullptr;
  if (static_cast<int32_t>(start_ + kDurationMs) < static_cast<int32_t>(now)) {
    active_ = false;
    return nullptr;
  }
  const int64_t pitch = std::max(1, width);
  const int64_t total = pitch * std::max(0, height);
  const int32_t elapsed = static_cast<int32_t>(now - start_);
  const int n = static_cast<int32_t>(static_cast<int32_t>(static_cast<uint32_t>(elapsed) * 15u) / 2000) + 6;
  auto effect = std::make_shared<ShiftEffect>();
  effect->pitch = static_cast<int>(pitch);
  if (total <= 0 || n <= 0) return effect;

  std::unordered_map<int64_t, Segments> touched;
  const auto get = [&](int64_t index) -> Segments {
    if (const auto it = touched.find(index); it != touched.end()) return it->second;
    if (index >= 0 && index < total) return {ShiftSegment{static_cast<int32_t>(index), 0, 0xFFFF}};
    return {};
  };
  // `MOV EDX,[EDI] ; SHL EDX,1 ; MOV [EDI],EDX` on pixels `q` (low word) and `q + 1` (high word, gets the old low word's top bit).
  const auto shiftDoubleWord = [&](int64_t q) {
    if (q < 0 || q >= total) return;
    Segments low = get(q), high = q + 1 < total ? get(q + 1) : Segments{};
    Segments newLow = low;
    shiftLeft(newLow);
    merge(newLow);
    touched[q] = std::move(newLow);
    if (q + 1 < total) {
      shiftLeft(high);
      carryInto(low, high);
      merge(high);
      touched[q + 1] = std::move(high);
    }
  };

  int64_t band = 0;
  while (band < total) {
    const int64_t bandEnd = band + 2 * pitch;
    int64_t q = band;
    do {
      shiftDoubleWord(q);
      q += rand(kCallerStep) % (2 * n);
    } while (q < bandEnd);
    band += static_cast<int64_t>(rand(kCallerBand) % n) * 2 * pitch + 1;
  }

  std::vector<int64_t> order;
  order.reserve(touched.size());
  for (const auto& [index, segments] : touched) order.push_back(index);
  std::sort(order.begin(), order.end());
  for (const int64_t index : order) {
    const Segments& segments = touched[index];
    if (segments.size() == 1 && segments[0].source == index && segments[0].shift == 0 && segments[0].mask == 0xFFFF) continue;  // back to itself
    effect->entries.push_back({static_cast<int32_t>(index), static_cast<uint32_t>(effect->segments.size()), static_cast<uint32_t>(segments.size())});
    effect->segments.insert(effect->segments.end(), segments.begin(), segments.end());
  }
  return effect;
}

void applyShift(const ShiftEffect& effect, std::vector<uint32_t>& pixels, int width, int height) {
  if (effect.pitch <= 0) return;
  const auto read = [&](int32_t index) -> uint16_t {  // outside the image: black
    const int sx = index % effect.pitch, sy = index / effect.pitch;
    if (index < 0 || sx >= width || sy >= height) return 0;
    return quantize565(pixels[static_cast<size_t>(sy) * static_cast<size_t>(width) + static_cast<size_t>(sx)]);
  };
  std::vector<uint32_t> out(effect.entries.size());
  for (size_t i = 0; i < effect.entries.size(); ++i) {  // all sources read before any write
    const ShiftEffect::Entry& e = effect.entries[i];
    uint16_t value = 0;
    for (uint32_t k = 0; k < e.count; ++k) {
      const ShiftSegment& s = effect.segments[e.first + k];
      value = static_cast<uint16_t>(value | shiftSegmentValue(s, read(s.source)));
    }
    out[i] = expand565(value);
  }
  for (size_t i = 0; i < effect.entries.size(); ++i) {
    const int32_t index = effect.entries[i].index;
    const int x = index % effect.pitch, y = index / effect.pitch;
    if (x < width && y < height) pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] = out[i];
  }
}

}  // namespace omikron::render

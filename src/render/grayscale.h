#pragma once

#include <cstdint>

namespace omikron::render {

// Render backend 1 of the original (`SelectRenderBackend(1)` (0x42fa00), tag opcodes 0x96 / 0x97): grayscale 3D rendering.
// Each color becomes its integer luminance (299 R + 587 G + 114 B) / 1000 in all three components.

// Luminance used by `Render3DSceneBackend1` (0x42ff80, vertex colors, fog) and `Create3DTextureSurfaceBackend1` (0x4311c0, 16-bit
// texture palette).
constexpr uint32_t luminance(uint32_t r, uint32_t g, uint32_t b) { return (r * 299 + g * 587 + b * 114) / 1000; }

// 0x00RRGGBB reduced to its luminance in all three components; bits 24 and up (alpha) are kept.
constexpr uint32_t grayRgb(uint32_t argb) {
  const uint32_t l = luminance((argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF);
  return (argb & 0xFF000000u) | (l * 0x010101u);
}

// Backend 1 clear color, from the table built by `BuildColorLookupTable` (0x431010) and read by `ClearBackSurfaceBackend1` (0x431410)
// and `FillBackSurfaceRectBackend1` (0x431460): components in steps of 4 (6 bits), gray = (3000 + 4 x (299 r + 587 g + 114 b)) / 1000.
// The original indexes the table by 16-bit surface color; the engine clears at 8 bits per component, with no 16-bit quantization.
constexpr uint32_t grayClearComponent(uint32_t r, uint32_t g, uint32_t b) { return (3000 + 4 * ((r >> 2) * 299 + (g >> 2) * 587 + (b >> 2) * 114)) / 1000; }

}  // namespace omikron::render

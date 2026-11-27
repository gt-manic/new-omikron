#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::game {

// Start-menu cloud overlay (`RenderCloudOverlay`, 0x4b1b00, hook +0x0C of seven pages): a 16-bit software 2D bump map (original
// source `I2D_Bump.c`) with `IMAGES\CLOUD.BMP` as height map. Each frame a light circles the center (radius 64); the 256 x 256 relief
// (differences with the right and lower pixels, weighted by distance to the light) picks one of 64 cloud colors into a 256 x 256
// texture, which the 640 x 480 screen reads through per-column and per-row wave offsets (`UpdateCloudWaveOffsets`, 0x4b1f40).
// `QueueCloudOverlayCommand(0)` queues the copy, keyed on black.
//
// Surface color (`ConvertRgbToSurfaceColor`, 0x440af0, display-format tables) is fixed to 5-6-5 here, as in `formats::colorKeyed`.
class CloudOverlay {
 public:
  static constexpr int kWidth = 640, kHeight = 480;

  // `LoadCloudBitmap`: 0x36-byte header, palette (biClrUsed or 256 entries), 256 x 256 indices flipped top-down; 64-color palette.
  static Result<CloudOverlay> load(std::span<const uint8_t> bmp);

  // `RenderCloudOverlay`: one frame (angles and phases advance).
  void render();

  // Deviation (widescreen): `margin` extra columns on each side; the original surface is 640 wide (margin 0). Extra columns extend the
  // wave tables with the same phase steps and the texture wraps, so clouds continue seamlessly; the central 640 columns are unchanged.
  void setMargin(int margin);
  int margin() const { return margin_; }
  int width() const { return kWidth + 2 * margin_; }

  // `width()` x 480 surface in 5-6-5 (never 0: 0 is the color key).
  const std::vector<uint16_t>& surface() const { return surface_; }
  // Same, as 0xAABBGGRR (alpha 255).
  std::vector<uint32_t> rgba() const;
  // For tests: flipped bitmap (256 x 256 indices), texture, offset tables (640 columns, 480 rows).
  const std::vector<uint8_t>& bitmap() const { return bitmap_; }
  const std::vector<uint16_t>& texture() const { return texture_; }
  const std::array<uint8_t, 640>& columns() const { return columns_; }
  const std::array<uint8_t, 480>& rows() const { return rows_; }
  // `g_wCloudBumpPalette`
  const std::array<uint16_t, 64>& palette() const { return palette_; }

  // Per-frame state (initial values from `.data`).
  struct State {
    double angle = 10.0;   // `DAT_004e5b80`: light angle
    double angle2 = 2.0;   // `DAT_004e5b88`
    double a = 0.0;        // `DAT_0069a750`
    double b = 1.0;        // `DAT_004e5b90`
    double c = 2.0;        // `DAT_004e5b98`
    double d = 0.5;        // `DAT_004e5ba0`
  };
  const State& state() const { return state_; }
  State& state() { return state_; }
  int lightX() const { return lightX_; }
  int lightY() const { return lightY_; }

 private:
  void updateTables();  // `UpdateCloudWaveOffsets`

  std::vector<uint8_t> bitmap_;    // 256 x 256 indices, top-down
  std::array<uint16_t, 64> palette_{};
  std::vector<uint16_t> texture_ = std::vector<uint16_t>(0x10000);   // `g_pCloudBumpTexture`
  std::vector<uint16_t> surface_ = std::vector<uint16_t>(static_cast<size_t>(kWidth) * kHeight);
  std::array<uint8_t, 640> columns_{};  // `g_dwCloudWaveColumnOffsets` (low byte)
  std::array<uint8_t, 480> rows_{};     // `g_dwCloudWaveRowOffsets`
  std::vector<uint8_t> wideColumns_;   // widescreen: columns -margin .. 639 + margin (empty without margin)
  int margin_ = 0;
  State state_;
  int lightX_ = 0, lightY_ = 0;         // `g_nCloudLightX`, `g_nCloudLightY`
};

}  // namespace omikron::game

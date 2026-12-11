#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "core/result.h"

namespace omikron::game {

// Reimplementation-only settings, set on the Video, Joypad and Interface Enhancement pages of the options screen (options
// added after the original's 74) and saved in a separate "key = value" text file so the `IAM\GAMES` header stays the original's.
// Defaults reproduce the original's image.
struct EngineSettings {
  enum class TextureFilter : uint8_t {
    Bilinear,  // the original (mode 0: `TEXTUREMAG` = `TEXTUREMIN` = linear)
    Nearest,   // sharp texels
  };
  TextureFilter textureFilter = TextureFilter::Bilinear;
  // World scene drawn at `supersampling` times the window size per axis, then downscaled (1: off; 2 or 4).
  int supersampling = 1;
  static constexpr int kSupersamplingFactors[] = {1, 2, 4};
  // World scene MSAA, resolved before the UI: smooths polygon edges, not texture interiors (supersampling does). The menu offers
  // only what the GPU accepts; the renderer clamps a value from elsewhere (`GameView::msaaSamples`). 1: off, as the original.
  int msaa = 1;
  static constexpr int kMsaaSamples[] = {1, 2, 4, 8};
  // Scales fonts with the resolution: the original's fonts are drawn for 640 x 480; on, they are multiplied by
  // `fontScaleForScreen` (`game/text_font`). Off, as the original.
  bool fontScaling = false;
  // Rune fonts 'I' (`MENUINTR.FNT`) and 'S' (`SNEAK.FNT`) redrawn from the `FONTS\OMIKRON.TTF` outlines (`game/text_font_vector`):
  // sharper when scaled. Off, as the original.
  bool vectorRuneFont = false;
  // Right stick aims in first-person shooting (`game::stickLookDelta`), the left stick then strafes
  // (`game::joystickTwinStickMask`). Off, as the original.
  bool rightStickAiming = false;
  // Native widescreen (Hor+, `SceneView::widescreen`): the world keeps the original vertical FOV and widens on the sides when the
  // window is not 4:3. Off, as the original (which stretches the 4:3 image).
  bool widescreen = false;
  // Per-pixel GPU evaluation of the original lights on lit objects (distance attenuation per pixel, interpolated normal) and soft
  // saturation instead of the 255 cap (`render/lighting`, `O3deRenderer`). Off, as the original.
  bool enhancedLighting = false;
  // Screen-space ambient occlusion from the world scene depth (`debug/ssao_renderer`), before the UI. Off, as the original.
  bool ambientOcclusion = false;
  // A light that starts or stops touching an object (`UpdateLightBounds`) fades in or out (`render::LightFade`) instead of
  // switching at once. Off, as the original.
  bool smoothLightTransitions = false;
  // Animated monochrome film grain on the world, stronger in midtones, after the supersampling downscale and before the UI
  // (`debug/film_grain_renderer`). 0: off, as the original; 1 to 3: low, medium, high.
  int filmGrain = 0;
  static constexpr const char* kFilmGrainNames[] = {"off", "low", "medium", "high"};
  // Game frame rate (`core/frame_timing`): 30 = the simulation rate, where the port is verified; 60 = `dt` 0.5, as the original on
  // a 60 Hz display.
  int frameRate = 30;
  static constexpr int kFrameRates[] = {30, 60};
  // Crowd and traffic LOD distance: the `BuildObjectLodChains` thresholds (passers 10, 20, 30, 40 m; traffic 20, 30, 40, 50 m)
  // times `kCrowdDetailScales` (`RenderObjectInstances`). 0: as the original; 1 and 2: doubled, quadrupled; 3: always the top LOD.
  int crowdDetail = 0;
  static constexpr const char* kCrowdDetailNames[] = {"original", "near", "far", "max"};
  static constexpr float kCrowdDetailScales[] = {1.0f, 2.0f, 4.0f, 0.0f};  // 0: no threshold, always the first level
  // Bottom-right loading logo (`IMAGES\TURNCD.BMP`) while the neighbouring area loads (`GameSession::queueTurnCdLogo`). On, as the
  // original.
  bool loadingLogo = true;
  // Subtitles of voiced lines (`Dialogue::subtitles`, `GameSession::drawMessage`): off, lines whose voice plays are not drawn and
  // advance when the voice ends; choices, unvoiced lines and other texts stay. On, as the original.
  bool subtitles = true;
  // Stick sensitivity, 0 to 100 in steps of 10 like the original sliders: the left stick (all-or-nothing in the original) through
  // its dead zone (`game::leftStickDeadZone`), the right (aiming) through its gain (`game::rightStickGain`). 50: pre-option values.
  int leftStickSensitivity = 50;
  int rightStickSensitivity = 50;
  // Fullscreen: applied at once (`OptionsScreen::Host::applyFullscreen`) and at launch (`main.cpp`); follows the window when F11
  // or its own controls switch it (`GameSession::windowFullscreenChanged`). --fullscreen / --windowed override it for one launch.
  // Off: windowed.
  bool fullscreen = false;
  // Game installation folder (UTF-8) found by the engine or chosen by the player (`main.cpp`, `core/game_locator`), reread on later
  // launches; empty: not known yet. Read verbatim to the end of the line (a `#` can be part of the path).
  std::string gameDir;

  bool operator==(const EngineSettings&) const = default;

  // One line per key, `#` starts a comment; an unknown key or out-of-range value is ignored (the default stays).
  static EngineSettings parse(std::string_view text);
  std::string serialize() const;
};

// Missing file: defaults; unreadable: an error.
Result<EngineSettings> loadEngineSettings(const std::filesystem::path& path);
// Writes the file (creating the folder if needed); false with `error` filled on failure.
bool saveEngineSettings(const std::filesystem::path& path, const EngineSettings& settings, std::string* error);

}  // namespace omikron::game

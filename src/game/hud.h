#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "game/random_source.h"

namespace omikron::game {

// Player HUD: vertical gauges (player health, both duel fighters), swim timer bar, stat panels, rings, gauge particles.
//
// What matters to the simulation: the particles draw from the main-thread `rand()` stream (`InitializeHudParticles`: 70 draws
// per `InitializeHudGauges`; `UpdateHudParticles`: 70 draws plus one per recycled particle on each `DrawHudBar` outside
// mode 1), identified by call site (`Caller`). Particle positions depend on the gauge height (`DrawHudGauge` returns the
// level Y), hence on displayed health, resolution and swim state. The rest (quads, blits, text panels) is display only: the
// HUD describes it to the host (`Host::draw*`) without drawing it.
class Hud {
 public:
  // Trace caller ids (address after the `rand()` call) of the five draw sites.
  struct Caller {
    static constexpr uint32_t kInitLeft = 0x446cb9;   // InitializeHudParticles, left array
    static constexpr uint32_t kInitRight = 0x446d9e;  // InitializeHudParticles, right array
    static constexpr uint32_t kMoveX = 0x446e5f;      // UpdateHudParticles: horizontal drift
    static constexpr uint32_t kMoveY = 0x446e75;      // UpdateHudParticles: rise
    static constexpr uint32_t kRespawn = 0x446f7d;    // UpdateHudParticles: offset of a recycled particle
  };

  static constexpr int kParticleCount = 35;         // 0x23 per array
  static constexpr int kGaugeMax = 200;             // health gauge scale
  static constexpr int kPanelCount = 6;
  static constexpr uint32_t kPanelDurationMs = 4000;  // `DrawHudBar` mode 2: stat panels stay 4 s after `InitializeHudGauges`
  static constexpr uint32_t kAnimationDurationMs = 3000;  // `UpdateAllCharacters`: Active-state gauge shows 3 s after a stat change
  static constexpr uint32_t kSideColor[2] = {0x0018AD8C, 0x008C1008};  // 0x004C79F0: left and right particle color, no alpha

  enum Side { kLeft = 0, kRight = 1 };
  // `DrawHudBar` display mode (4th argument).
  enum Mode { kGauge = 0, kSwimTimer = 1, kStats = 2 };

  // The screen as the scale functions see it: `g_dwScreenResolution` (width = low word, height = high word), the viewport
  // (`g_nViewportLeft/Right`, `g_dwScreenHeight`, `g_dwScreenYOffset`, reset to full screen each frame by `RenderGameFrame`)
  // and whether the player swims (`g_pPlayerPerso != 0 && state == 0xE`).
  struct Screen {
    uint16_t width = 640, height = 480;
    int viewportLeft = 0, viewportRight = 640;
    int viewportHeight = 480, viewportYOffset = 0;
    bool swimming = false;
    int scaleX(int x) const;
    int scaleY(int y) const;
  };

  struct Particle {
    int32_t x = 0, y = 0;
    uint32_t age = 0;  // 0x20000000 at birth, +0x04000000 per frame, recycled past 0xF0000000; high byte = diamond alpha
  };

  // What the HUD describes to the display host (nothing is drawn here).
  struct GaugeView {   // `DrawHudGauge` (0x4480d0)
    int side = 0;      // 0: left (the player), 1: right
    int percent = 0;   // 0 to 100, the full part
    int level = 0;     // screen Y of the level (return value of `DrawHudGauge`)
    int barOffset = 0; // `g_nHudGaugeBarOffset`: gauge texture offset
  };
  struct SwimTimerView {  // `DrawHudBar` mode 1: horizontal bar of the remaining swim time
    int percent = 0;
    int barOffset = 0;
  };
  struct PanelsView {  // `DrawHudPanels` (0x447000)
    // `DAT_00530cb0`: attack (0x10), text index, 0x11, 3, 0x12, 2 (out of 200; the second panel has no bar, its text is
    // `stringIndex`).
    std::array<int, kPanelCount> values{};
    int stringIndex = 0;                    // `g_nHudPanelStringIndex`: stat 0x13 / 41
    int barOffset = 0;                      // `g_nHudGaugeBarOffset`: bar texture offset
  };
  struct ParticleView {  // 4-wide diamond: (x - 2, y), (x, y - 2), (x + 2, y), (x, y + 2), render priority 5
    int side = 0;
    int x = 0, y = 0;
    uint32_t color = 0;  // kSideColor[side] | age (alpha from the age high byte)
  };

  class Host {
   public:
    virtual ~Host() = default;
    virtual Screen screen() { return {}; }
    // `GetElapsedTime` (0x412100), ms.
    virtual uint32_t elapsedTime() { return 0; }
    // `ExecuteScenarCommand(GetCharacterStat)` for `slot` (the player's: `GetPersoSlotIndex(g_pPlayerPerso)`; -1: the player).
    virtual int stat(int /*slot*/, int /*stat*/) { return 0; }
    // `g_pPlayerPerso != 0`: without a player, `InitializeHudGauges` does not reread the stats.
    virtual bool hasPlayer() { return true; }
    virtual void drawGauge(const GaugeView&) {}
    virtual void drawSwimTimer(const SwimTimerView&) {}
    virtual void drawPanels(const PanelsView&) {}
    virtual void drawParticle(const ParticleView&) {}
  };

  explicit Hud(Host& host) : host_(host) {}

  // Main-thread random stream (a replay replaces `random.fn`).
  RandomSource random;

  // --- Original functions ---
  // `InitializeHudParticles(side, 0x16)`: 35 particles at `y`, at the foot of the gauge, 35 draws.
  void initializeParticles(int side, int y);
  // `UpdateHudParticles(level, side)`: no effect when `level` is 0x1CA; otherwise the 35 particles rise and drift (2 draws
  // each), those leaving are recycled at the gauge level (1 more draw).
  void updateParticles(int level, int side);
  // `DrawHudGauge(percent, side)`: returns the level Y.
  int drawGauge(int percent, int side);
  // `DrawHudBar(value, max, side, mode)`.
  void drawBar(int value, int max, int side, int mode);
  // `InitializeHudGauges`: both particle arrays (70 draws), the start time, a copy of the player stats.
  void initializeGauges();
  // `UpdateHudGaugesOnStatChange`, once the caller has checked its conditions (the character is the player, not shooting,
  // stat neither 4 nor 5): the gauge animates.
  void onStatChange(int stat, int target, int display);
  // End of `UpdateAllCharacters` for a player in the Active state: the health gauge animation for 3 s.
  void updateActiveGauge();
  // `DrawCharacterGauges` (player in the DuelAI state): health of both fighters (stat 1 of `slotA` and `slotB`, as `short`).
  void drawCharacterGauges(int slotA, int slotB);
  // The simulation part of `RenderShootHealthGauge`: the shoot health gauge (`g_nShootHealthDisplay`). Returns the value given
  // to `SetObjectRenderFlags(radar, 0x40000001, …)`: 1 if the radar is hidden.
  int drawMinimapBar(bool radarAvailable);

  // `g_nShootHealthDisplay`: player health in shoot mode, copied by `UpdatePersoStatMirror` and `RefreshActivePersoShootValue`.
  int shootHealth() const { return shootHealth_; }
  void setShootHealth(int value) { shootHealth_ = value; }
  // `g_nHudAmmoCount` (0x90e11c): ammo shown by the shoot screen (-1: nothing; 0 before any write, BSS), written by
  // `Shooter::hudAmmo`.
  int ammoCount() const { return ammoCount_; }
  void setAmmoCount(int value) { ammoCount_ = value; }

  // `ComputeShootHealthBarBounds`: X extents of the shoot health bar from `g_nShootHealthDisplay` (clamped to 0 if negative).
  struct BarBounds {
    int16_t fill = 0;  // `_DAT_004c4346` and `_DAT_004c42fe`: percent × 0x1B2 / 100
    int16_t rest = 0;  // `_DAT_004c4342` and `_DAT_004c42fa`: 0x1C6 - fill
  };
  BarBounds computeBarBounds();
  // `UpdateHudRingsCounterText`: the element static text ("{C}" then blanks) with `sprintf(text + 3, "%d", rings)`.
  static std::string ringsCounterText(int rings);
  // `FormatHudAmmoCounterText`: `g_nHudAmmoCount`, empty if -1.
  static std::string recordCounterText(int value);
  // `FormatColorCommandString` (elements 0x004C4220 and 0x004C4268 of screen 0x21): `{C}{M}{I255255255}` then a player
  // "coordinate" (`x`, `z`: +0xF4 / +0xFC): `ftol(x x z)` for the first element, `ftol(x - z x -100)` for the second,
  // remainder of the division by 100000.
  static std::string mecaCoordinateText(bool first, float x, float z);

  // --- State (read by tests and the host) ---
  const std::array<Particle, kParticleCount>& particles(int side) const { return particles_[static_cast<size_t>(side)]; }
  std::array<Particle, kParticleCount>& particles(int side) { return particles_[static_cast<size_t>(side)]; }
  int gaugeMode() const { return gaugeMode_; }               // `g_nHudGaugeMode` @ 0x004E90A8
  int gaugeTarget() const { return gaugeTarget_; }           // `g_nHudGaugeTargetValue` @ 0x00910688
  int gaugeDisplay() const { return gaugeDisplay_; }         // `g_nHudGaugeDisplayValue` @ 0x00930748
  uint32_t animationStart() const { return animationStart_; }  // `g_dwHudGaugeAnimStart` @ 0x004E90A4
  uint32_t displayStart() const { return displayStart_; }    // `g_dwHudDisplayStartTime` @ 0x00531030
  int barOffset() const { return barOffset_; }               // `g_nHudGaugeBarOffset` @ 0x00530CA8
  uint32_t barCounter() const { return barCounter_; }        // `g_dwHudGaugeBarAnimCounter` @ 0x00531050
  const std::array<int, kPanelCount>& panelValues() const { return panelValues_; }
  int panelStringIndex() const { return panelValues_[1]; }
  // `g_nHudGaugeWidth` (0x530c98, width of `Images\jauge1.bmp`, loaded by `LoadHudResources`): the texture offset is taken
  // modulo this width - 3.
  void setGaugeImageWidth(int width) { gaugeImageWidth_ = width; }

 private:
  int rand(uint32_t caller) { return random.rand(caller); }
  // Particle start X: `24 × width / 640`, then scaled to the viewport while swimming.
  int particleBase(const Screen& s) const;
  // Offset of a new particle: `(rand() % 3 - 1) × width / 640`, then scaled to the viewport while swimming.
  static int particleJitter(const Screen& s, int r);

  Host& host_;
  std::array<std::array<Particle, kParticleCount>, 2> particles_{};
  int gaugeMode_ = 0, gaugeTarget_ = 0, gaugeDisplay_ = 0;
  uint32_t animationStart_ = 0, displayStart_ = 0, barCounter_ = 0;
  int barOffset_ = 0;
  int gaugeImageWidth_ = 0;
  std::array<int, kPanelCount> panelValues_{};
  int shootHealth_ = 0;
  int ammoCount_ = 0;
};

}  // namespace omikron::game

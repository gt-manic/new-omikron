#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "game/engine_settings.h"
#include "game/settings.h"
#include "game/ui_objects.h"

namespace omikron::game {

// The options screen (I2D screen `0x23`, task `ConfigureOptionsScreenSlide` 0x490d50), without display or hardware. It opens in
// an instance that stays hidden until the start menu (mode 1) or the Sneak (mode 0) calls `ActivatePoolSlot(0x23)`.
// Root page: Video / Audio / Game / Controls (and, in mode 1, "back" to the start menu). Each page is a list of 16 shared
// slots (`0x004dcde8` + 0x48 x i) that page entry reconfigures (`ConfigureObjectRenderByType`: which option, which child page).
// Options are 74 records of 35 words (table `0x004da574`, `tools/gen_option_table.py`); the current choice (`+0x08`) is read
// from a setting (`Clamp*Option`) on page entry and written back (`Apply*Option`) on every change. A "back" page opens the
// "save settings?" confirmation when a setting changed (`DAT_009103c8`). Settings are those of `game/settings`.
//
// Key binding: category 3 validates a row, then the first pressed key is bound; if another action of the same family had it,
// the two SWAP keys. Category 5 restores defaults. The two category 4 rows of the Video page: "Resolution" (option 2) lists
// the real display modes (`Host::displayModes`, the role of `EnumerateDisplayModes`), applied with `Host::applyDisplayMode`
// (`ApplyDisplayModeIndex`) and stored in `g_dwScreenResolution`; "Select 3D Acceleration" (option 8) has ONE choice, the GPU
// driver (`Host::graphicsDeviceName`).
// Deviation: the original lists Direct3D devices plus two software entries (`kSoftwareRenderEntries`).
//
// Bindings are three 56-word arrays of the settings (keyboard, mouse, joypad; index = family x 14 + action), copied into each
// category 3 row on page entry (`LoadInputBindingFromSystem`) and written back on change (`StoreInputBindingToSystem`).
// The original names are misleading: `g_dwJoystickInputBindings` is the KEYBOARD, `g_dwInputBindings` the MOUSE.
inline constexpr int kOptionCount = 74;
// Engine options (`game/engine_settings`), appended AFTER the original 74 (the original table is read as is, `flatWord`
// included). They are choice lists (category 0); their apply / reload functions are engine ids (`0xE000000x`), not original
// addresses, and their labels come from `engineOptionText` (section `kEngineTextSection`). No original page carries them:
// the root has three extra category 2 rows, each opening an engine page:
// - "Video Enhancement", after "Video": page `kEngineClassVideoEnhancements` (copy of the Game page) with Fullscreen
//   (applied at once, `Host::applyFullscreen`, and at launch by `main.cpp`), Widescreen,
//   Frame Rate, Texture Filtering, Supersampling, MSAA (only the sample counts the GPU accepts), Enhanced Lighting,
//   Ambient Occlusion, Smooth Light Transitions, Film Grain, Crowd Detail (see the matching `EngineSettings` fields);
// - "Joypad Enhancement", after "Controls": page `kEngineClassJoypadEnhancements` (copy of the Joypad page for its sliders,
//   parent = root) with Right Stick Aiming and two category 1 sliders, Left / Right Stick Sensitivity;
// - "Interface Enhancement", after "Joypad Enhancement" (before "back" in mode 1): page `kEngineClassInterfaceEnhancements`
//   (copy of the Game page) with Subtitles, Font Scaling (`FontSet::setScale`), Vector Rune Font (runic fonts 'I' and 'S'
//   redrawn from `OMIKRON.TTF`, `FontSet::setVectorGlyphs`) and Loading Logo.
inline constexpr int kEngineOptionCount = 21;
inline constexpr int kAllOptionCount = kOptionCount + kEngineOptionCount;
inline constexpr int kOptionTextureFilter = kOptionCount, kOptionSupersampling = kOptionCount + 1, kOptionInterfaceEnhancements = kOptionCount + 2, kOptionFontScaling = kOptionCount + 3,
                     kOptionVectorRuneFont = kOptionCount + 4, kOptionRightStickAiming = kOptionCount + 5,
                     kOptionWidescreen = kOptionCount + 6, kOptionEnhancedLighting = kOptionCount + 7,
                     kOptionAmbientOcclusion = kOptionCount + 8, kOptionSmoothLightTransitions = kOptionCount + 9,
                     kOptionFilmGrain = kOptionCount + 10, kOptionCrowdDetail = kOptionCount + 11, kOptionLoadingLogo = kOptionCount + 12,
                     kOptionJoypadEnhancements = kOptionCount + 13, kOptionLeftStickSensitivity = kOptionCount + 14, kOptionRightStickSensitivity = kOptionCount + 15,
                     kOptionSubtitles = kOptionCount + 16, kOptionVideoEnhancements = kOptionCount + 17, kOptionMsaa = kOptionCount + 18,
                     kOptionFrameRate = kOptionCount + 19, kOptionFullscreen = kOptionCount + 20;
inline constexpr int32_t kEngineTextSection = 0x7E00;
// Language of the installation texts. `Runtime.exe` is identical in the English and French versions (no language variable;
// multilingual exe tables such as slider map places are compared in all five languages): only the `IAM` files differ.
// The `IAM\ENGLISH` / `IAM\FRENCH` subfolders of the GOG install are never read.
enum class GameLanguage { English, French };
// Language from the first line of the options string table (`IAM\Options`: "Video" in English, CP1252 "Vidéo" in French);
// English otherwise.
GameLanguage optionsTextLanguage(const std::string& firstLine);
// Engine option label `index` in `language`, as CP1252 bytes (what text rendering expects); empty outside the table.
std::string engineOptionText(int index, GameLanguage language = GameLanguage::English);
// Software rendering entries the original appends to the 3D device list (`EnumDirect3DDevices`: the last one shows
// "Software Rendering" and selects video mode 2): none here.
inline constexpr int kSoftwareRenderEntries = 0;
inline constexpr size_t kOptionWords = 35;
struct OptionRecordDef {
  uint32_t w[kOptionWords];
};
extern const OptionRecordDef kOptionRecordDefs[kOptionCount];

class OptionsScreen {
 public:
  class Host {
   public:
    virtual ~Host() = default;
    // Live settings (`game/settings`); a host without a game keeps its own.
    virtual GameSettings& settings() { return defaultSettings; }
    // Engine settings (separate file), written by the engine options.
    virtual EngineSettings& engineSettings() { return defaultEngineSettings; }
    // A setting was just written (`Apply*Option`): the game reloads its settings.
    virtual void settingsChanged() {}
    // `ApplySoundVolumeOption` (0x48fe60) plays `LoadADPAnimation("zvod001.adp")` to test the voice volume;
    // `ApplyAudioDeviceOption` (0x4900b0) calls `SetSound3DMode(byte)` (1: DirectSound3D, 0: the game's own computation).
    virtual void testVoiceVolume() {}
    virtual void setSound3dMode(bool /*enabled*/) {}
    // `SaveGamesDataBase` (0x4092a0): the settings header is rewritten into `IAM\GAMES`.
    virtual void saveSettings() {}
    // A display mode (`EnumDisplayModeCallback`: width, height, color depth) as the host offers it.
    struct DisplayMode {
      int width = 0, height = 0, bitsPerPixel = 32;
      bool operator==(const DisplayMode&) const = default;
    };
    // `EnumerateDisplayModes` (0x43abd0): usable display modes, smallest first.
    // Deviation: the original keeps at most 32 16-bit modes of at least 640 x 480; here the screen modes SDL reports.
    virtual std::vector<DisplayMode> displayModes() { return {}; }
    // `ApplyDisplayModeIndex` (0x43ac70): the window (or fullscreen mode) takes this size.
    virtual void applyDisplayMode(int /*width*/, int /*height*/) {}
    // "Fullscreen" (engine option): the window enters or leaves fullscreen.
    virtual void applyFullscreen(bool /*fullscreen*/) {}
    // `EnumDirect3DDevices` (0x43a3f0): name of the 3D device in use (the GPU driver).
    virtual std::string graphicsDeviceName() { return {}; }
    // Whether the GPU accepts `samples` (2, 4 or 8) samples per pixel for the world scene; limits the MSAA choices ("Off" always stays).
    virtual bool msaaSupported(int /*samples*/) { return true; }
    // `GetFirstPressedButton(&code, deviceMask)` (0x43e360): first pressed button of the masked devices (1 keyboard: DirectInput
    // code; 2 mouse: 0xC, 0xD, 0xE; 4 joypad: 0x30 + button, or 0 / 4 for an axis); false if none.
    virtual bool firstPressedButton(int /*deviceMask*/, uint32_t& /*code*/) { return false; }
    // `ApplyInputBindings(family)` (0x45bff0): the family's bindings become the game's (and the player control slot restarts).
    virtual void applyInputBindings(int /*family*/) {}
    // `FindPoolSlotById`, `ActivatePoolSlot`, `ProcessPoolSlot`: the other pool screens (Sneak 9, start menu 0x1D).
    virtual bool slotPresent(int /*screen*/) { return false; }
    virtual void activateSlot(int /*screen*/) {}
    virtual void processSlot(int /*screen*/) {}
    GameSettings defaultSettings;
    EngineSettings defaultEngineSettings;
  };

  OptionsScreen(ui::System& system, Host& host);

  // `ConfigureOptionsScreenSlide` (0x490d50): the instance gets its mode (0: opened by the Sneak, 1: by the start menu),
  // the root page and activation.
  void initialize(ui::Instance& inst);

  // Engine pages and rows (on by default); off, pages are exactly the original's (machine-code comparisons).
  void showEngineOptions(bool on) { engineOptions_ = on; }
  // The "Fullscreen" row shows the setting again (the window changed from outside the page: F11, window controls).
  void refreshFullscreen() { clamp(kOptionFullscreen); }

  // Screen state (tests).
  int32_t optionWord(int option, size_t word) const { return records_[static_cast<size_t>(option)][word]; }
  // Word `word` of record `option` as the display reads it (`RenderUiElementText`): the table is contiguous, an index past 34
  // reads the next record; outside the table: 0. Engine options do not overflow (nor does the original table into them).
  int32_t flatWord(int option, int word) const {
    if (option >= kOptionCount) return option < kAllOptionCount && word >= 0 && word < static_cast<int>(kOptionWords) ? records_[static_cast<size_t>(option)][static_cast<size_t>(word)] : 0;
    const long index = static_cast<long>(option) * static_cast<long>(kOptionWords) + word;
    return index >= 0 && index < static_cast<long>(kOptionCount * kOptionWords) ? records_[static_cast<size_t>(index) / kOptionWords][static_cast<size_t>(index) % kOptionWords] : 0;
  }
  // `INT_004dd628`: row chosen on the Controls page (1: keyboard and mouse, option 0x14; 2: joypad, option 0x15; else 0).
  int deviceMode() const;
  bool dirty() const { return dirty_; }  // `DAT_009103c8`: a setting changed since the last save
  void clearDirty() { dirty_ = false; }  // cleared by `SaveGameSlotByClassId` / `ExecuteSaveGameSlotAction`
  bool capturing() const { return capturing_; }  // `INT_00660b84`: waiting for the key to bind
  int currentPageSelection() const;     // index of the chosen row in the shared list (`DAT_004dd2aa`)
  // Name list of a category 4 option (2: display modes, "width x height x depth bpp"; 8: 3D device), indexed by its current
  // choice; null until the Video page has been opened.
  const std::vector<std::string>* displayNames(int option) const;

 private:
  void bindHandlers();
  int cls(uint32_t address) const { return system_.classAt(address); }
  int widget(uint32_t address) const { return system_.widgetAt(address); }

  // `ConfigureObjectRenderByType` (0x490f90): slot `slot` shows option `option` and opens `child`.
  void configureSlot(int slot, int option, uint32_t child);
  void enterPage(ui::Instance& inst, int clsIndex);       // the `Init*Page` functions
  void layoutListEntryPositions(const ui::Instance& inst);  // `LayoutListEntryPositions` (0x4910b0)
  bool captureButton(int option, int cell);               // `HandleButtonInput` (0x492b50)
  int bindingInput(ui::Instance& inst, int widgetIndex, int option);  // category 3 of `ProcessObjectMenuInput`
  int restoreDefaults(ui::Instance& inst, int option);    // category 5
  void leavePage(ui::Instance& inst, int clsIndex);       // `StoreOptionsPageSelection` (0x492a60)
  int menuInput(ui::Instance& inst, int widgetIndex);     // `ProcessObjectMenuInput` (0x492da0)
  int screenInput(ui::Instance& inst, int clsIndex);      // `HandleOptionsScreenInput` (0x492ad0)
  void changed(int option);                               // `Apply*Option`, then the dirty flag
  void clamp(int option);                                 // `Clamp*Option`: current choice from the setting
  void apply(int option);                                 // `Apply*Option`: setting from the current choice

  int32_t& word(int option, size_t w) { return records_[static_cast<size_t>(option)][w]; }
  int32_t& valueCell(int option, int selection) { return word(option, static_cast<size_t>(23 + selection)); }  // -1: the word before

  void enumerateDisplayModes();   // `EnumerateDisplayModes` (option 2 list), then `SyncDisplayModeListOption`
  void enumerateDevices();        // `EnumDirect3DDevices` (option 8 list)
  void applyDisplayResolution(int option);  // `ChangeDisplayResolutionOption` (0x48fa50)
  void applyVideoMode(int option);          // `ApplyVideoModeOption` (0x48fd00)

  ui::System& system_;
  Host& host_;
  std::array<std::array<int32_t, kOptionWords>, kAllOptionCount> records_{};
  int clsMain_ = -1, clsConfirm_ = -1, wList_ = -1, wConfirm_ = -1;
  std::array<int, 16> slots_{};  // the elements of the 16 slots
  bool dirty_ = false;
  bool engineOptions_ = true;
  bool capturing_ = false;  // `INT_00660b84`
  int clsControls_ = -1;
  // The two Video page lists (`g_pDisplayModeList` at word 23 of option 2, `INT_006a2ee0` of option 8): names, and the
  // current choice (list `+8`) that `Sync*` copies into the option.
  std::vector<Host::DisplayMode> modes_;
  std::vector<std::string> modeNames_, deviceNames_;
  bool modesListed_ = false, devicesListed_ = false;
  int modeCurrent_ = 0, deviceCurrent_ = 0;
};

}  // namespace omikron::game

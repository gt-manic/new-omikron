#include "game/options_screen.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <string>

#include "core/orig_addr.h"
#include "game/joystick.h"

namespace omikron::game {

namespace {

constexpr uint32_t kClsMain = 0x004dd438, kClsConfirm = 0x004dd3d0, kClsDisplay = 0x004dd4a0, kClsAudio = 0x004dd508, kClsGame = 0x004dd570, kClsControls = 0x004dd5d8, kClsRedefine = 0x004dd640,
                   kClsAdventure = 0x004dd6a8, kClsSwim = 0x004dd710, kClsShoot = 0x004dd778, kClsFight = 0x004dd7e0, kClsController = 0x004dd848, kClsDevice = 0x004dd8b0;
constexpr uint32_t kWList = 0x004dd2a8, kWConfirm = 0x004dd3b0, kOptionsTabElement = 0x004de0d0;
constexpr uint32_t kFirstSlot = 0x004dcde8, kSlotStride = 0x48;
constexpr int kOptionBack = 0x48;  // the "back" button (category 6)
constexpr size_t kWCategory = 0, kWCount = 1, kWSelected = 2, kWApply = 3, kWClamp = 4, kWFlags = 33, kWValues = 23;
constexpr int kScreenSneak = 9, kScreenStartMenu = 0x1D;

enum Fn : uint32_t {
  kEnterMain = 0x00491200, kLeaveAny = 0x00492a60, kMainInput = 0x00492ad0, kEnterConfirm = 0x00492a70, kLeaveConfirm = 0x00492aa0, kSaveAndMain = 0x00492ab0, kMenuInput = 0x00492da0,
  kEnterDisplay = 0x004913f0, kEnterAudio = 0x00491640, kEnterGame = 0x00491810, kEnterControls = 0x004919e0, kEnterController = 0x004926c0, kEnterDevice = 0x00492890,
  kEnterRedefine = 0x00491bb0, kEnterAdventure = 0x00491da0, kLeaveAdventure = 0x00491fe0, kEnterSwim = 0x00492000, kEnterShoot = 0x00492240, kEnterFight = 0x00492480,
  kStoreBinding = 0x004902c0, kLoadBinding = 0x00490320,
  // Apply / reload functions of the option table.
  kChangeResolution = 0x0048fa50, kSyncModes = 0x0048fa90, kApplyClip = 0x0048fac0, kClampClip = 0x0048fb10, kApplyMesh = 0x0048fb80, kClampMesh = 0x0048fbb0, kApplyChar = 0x0048fbe0,
  kClampChar = 0x0048fc10, kApplyStreet = 0x0048fc40, kClampStreet = 0x0048fc70, kApplyDetail = 0x0048fca0, kClampDetail = 0x0048fcd0, kApplyVideo = 0x0048fd00, kSyncVideo = 0x0048fde0,
  kApplySound = 0x0048fe60, kClampSound = 0x0048fec0, kApplyCd = 0x0048ff30, kClampCd = 0x0048ff80, kApplyVoice = 0x0048fff0, kClampVoice = 0x00490040, kApplyDevice = 0x004900b0,
  kClampDevice = 0x00490110, kApplyDuelOrbit = 0x00490140, kClampDuelOrbit = 0x00490170, kApplyConfigByte = 0x004901a0, kClampConfigByte = 0x004901d0, kApplyFightDifficulty = 0x00490200,
  kClampFightDifficulty = 0x00490230, kApplyShootDifficulty = 0x00490260, kClampShootDifficulty = 0x00490290, kApplySensitivity = 0x00490380, kStoreSensitivity = 0x004903c0, kApplyPitch = 0x00490420,
  kClampPitch = 0x00490450, kWritePitchMode = 0x00490480,
};

struct SlotConfig {
  int option;
  uint32_t child;
};
struct PageConfig {
  uint32_t cls;
  std::array<SlotConfig, 16> slots;
};

constexpr SlotConfig none{-1, 0};
// Slots that depend on the row chosen on the Controls page: keyboard and mouse (option 0x14) -> the given option;
// joypad (0x15) -> empty slot; neither -> slot left as is.
struct ModeSlot {
  uint32_t cls;
  int slot;
  int keyboardOption;
};
constexpr ModeSlot kModeSlots[] = {
    {kClsAdventure, 1, 0x1D}, {kClsAdventure, 2, 0x1E}, {kClsAdventure, 3, 0x1F}, {kClsAdventure, 4, 0x20},
    {kClsSwim, 1, 0x28},      {kClsSwim, 2, 0x29},      {kClsSwim, 3, 0x2A},      {kClsSwim, 4, 0x2B},
    {kClsShoot, 1, 0x30},     {kClsShoot, 2, 0x31},     {kClsShoot, 10, 0x39},    {kClsShoot, 11, 0x3A},
    {kClsFight, 1, 0x3E},     {kClsFight, 2, 0x3F},     {kClsFight, 5, 0x42},     {kClsFight, 6, 0x43},
};
constexpr int kOptionRestore = 0x49;  // the "defaults" slot (category 5)
// Binding record words: family (+0x5C), action (+0x70); cells 24 / 25 / 26 are keyboard, joypad, mouse.
constexpr int kBindingWordFamily = 23, kBindingWordAction = 28;
constexpr uint32_t kCaptureFreezeMs = 500;
// The `Init*Page` functions, 0x491200 to 0x492890 (`ConfigureObjectRenderByType` per slot; unlisted slots are empty).
// The root has a last, mode-dependent slot (see `enterPage`).
constexpr PageConfig kPages[] = {
    {kClsMain, {{{1, kClsDisplay}, {kOptionVideoEnhancements, ui::kEngineClassVideoEnhancements}, {9, kClsAudio}, {0xE, kClsGame}, {0x13, kClsControls}, {kOptionJoypadEnhancements, ui::kEngineClassJoypadEnhancements}, {kOptionInterfaceEnhancements, ui::kEngineClassInterfaceEnhancements}, none, none, none, none, none, none, none, none, none}}},
    {kClsDisplay, {{{1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}, {7, 0}, {8, 0}, {kOptionBack, kClsConfirm}, none, none, none, none, none, none, none}}},
    {kClsAudio, {{{9, 0}, {10, 0}, {0xB, 0}, {0xC, 0}, {0xD, 0}, {kOptionBack, kClsConfirm}, none, none, none, none, none, none, none, none, none, none}}},
    {kClsGame, {{{0xE, 0}, {0x10, 0}, {0x11, 0}, {0x12, 0}, {kOptionBack, kClsConfirm}, none, none, none, none, none, none, none, none, none, none, none}}},
    {kClsControls, {{{0x13, 0}, {0x14, kClsRedefine}, {0x15, kClsRedefine}, {0x16, kClsController}, {kOptionBack, kClsConfirm}, none, none, none, none, none, none, none, none, none, none, none}}},
    {kClsRedefine, {{none, {0x1C, kClsAdventure}, {0x27, kClsSwim}, {0x2F, kClsShoot}, {0x3D, kClsFight}, {kOptionBack, kClsControls}, none, none, none, none, none, none, none, none, none, none}}},
    {kClsAdventure, {{{0x1C, 0}, none, none, none, none, {0x21, 0}, {0x22, 0}, {0x23, 0}, {0x24, 0}, {0x25, 0}, {0x26, 0}, {kOptionRestore, 0}, {kOptionBack, kClsRedefine}, none, none, none}}},
    {kClsSwim, {{{0x27, 0}, none, none, none, none, {0x2C, 0}, {0x2D, 0}, {0x2E, 0}, {kOptionRestore, 0}, {kOptionBack, kClsRedefine}, none, none, none, none, none, none}}},
    {kClsShoot, {{{0x2F, 0}, none, none, {0x32, 0}, {0x33, 0}, {0x34, 0}, {0x35, 0}, {0x36, 0}, {0x37, 0}, {0x38, 0}, none, none, {0x3B, 0}, {0x3C, 0}, {kOptionRestore, 0}, {kOptionBack, kClsRedefine}}}},
    {kClsFight, {{{0x3D, 0}, none, none, {0x40, 0}, {0x41, 0}, none, none, {0x44, 0}, {0x45, 0}, {0x46, 0}, {0x47, 0}, {kOptionRestore, 0}, {kOptionBack, kClsRedefine}, none, none, none}}},
    {kClsController, {{{0x16, 0}, {0x17, 0}, {0x18, 0}, {0x19, 0}, {kOptionBack, kClsControls}, none, none, none, none, none, none, none, none, none, none, none}}},
    {kClsDevice, {{{0x1A, 0}, {0x1B, 0}, {kOptionBack, kClsControls}, none, none, none, none, none, none, none, none, none, none, none, none, none}}},
    // As on original pages, the first slot is the title: the root row's category 2 label, no child page (disabled).
    {ui::kEngineClassVideoEnhancements, {{{kOptionVideoEnhancements, 0}, {kOptionFullscreen, 0}, {kOptionWidescreen, 0}, {kOptionFrameRate, 0}, {kOptionTextureFilter, 0}, {kOptionSupersampling, 0}, {kOptionMsaa, 0}, {kOptionEnhancedLighting, 0}, {kOptionAmbientOcclusion, 0}, {kOptionSmoothLightTransitions, 0}, {kOptionFilmGrain, 0}, {kOptionCrowdDetail, 0}, {kOptionBack, kClsConfirm}, none, none, none}}},
    {ui::kEngineClassInterfaceEnhancements, {{{kOptionInterfaceEnhancements, 0}, {kOptionSubtitles, 0}, {kOptionFontScaling, 0}, {kOptionVectorRuneFont, 0}, {kOptionLoadingLogo, 0}, {kOptionBack, kClsConfirm}, none, none, none, none, none, none, none, none, none, none}}},
    {ui::kEngineClassJoypadEnhancements, {{{kOptionJoypadEnhancements, 0}, {kOptionRightStickAiming, 0}, {kOptionLeftStickSensitivity, 0}, {kOptionRightStickSensitivity, 0}, {kOptionBack, kClsConfirm}, none, none, none, none, none, none, none, none, none, none, none}}},
};

// Engine option apply / reload functions: ids, not original addresses.
constexpr uint32_t kApplyTextureFilter = 0xE0000001, kClampTextureFilter = 0xE0000002, kApplySupersampling = 0xE0000003, kClampSupersampling = 0xE0000004, kApplyFontScaling = 0xE0000005,
                   kClampFontScaling = 0xE0000006, kApplyVectorRuneFont = 0xE0000007, kClampVectorRuneFont = 0xE0000008, kApplyRightStickAiming = 0xE0000009,
                   kClampRightStickAiming = 0xE000000A, kApplyWidescreen = 0xE000000B, kClampWidescreen = 0xE000000C, kApplyEnhancedLighting = 0xE000000D,
                   kClampEnhancedLighting = 0xE000000E, kApplyAmbientOcclusion = 0xE000000F, kClampAmbientOcclusion = 0xE0000010,
                   kApplySmoothLightTransitions = 0xE0000011, kClampSmoothLightTransitions = 0xE0000012, kApplyFilmGrain = 0xE0000013, kClampFilmGrain = 0xE0000014,
                   kApplyCrowdDetail = 0xE0000015, kClampCrowdDetail = 0xE0000016, kApplyLoadingLogo = 0xE0000017, kClampLoadingLogo = 0xE0000018,
                   kApplyLeftStickSensitivity = 0xE0000019, kClampLeftStickSensitivity = 0xE000001A, kApplyRightStickSensitivity = 0xE000001B, kClampRightStickSensitivity = 0xE000001C,
                   kApplySubtitles = 0xE000001D, kClampSubtitles = 0xE000001E, kApplyMsaa = 0xE000001F, kClampMsaa = 0xE0000020, kApplyFrameRate = 0xE0000021, kClampFrameRate = 0xE0000022,
                   kApplyFullscreen = 0xE0000023, kClampFullscreen = 0xE0000024;
// Engine option labels in English and French (`GameLanguage`). Words the original already has (Off / On, Low / Medium / High,
// Near / Far) come from its table (`kGameText*`, section 0) and follow the installation language.
enum EngineText : int32_t { kTextTextureFilter, kTextBilinear, kTextNearest, kTextSupersampling, kText2x, kText4x, kTextInterfaceEnhancements, kTextFontScaling, kTextVectorRuneFont, kTextRightStickAiming,
                            kTextWidescreen, kTextEnhancedLighting, kTextAmbientOcclusion, kTextSmoothLightTransitions, kTextFilmGrain, kTextCrowdDetail, kTextOriginal, kTextMax, kTextLoadingLogo,
                            kTextJoypadEnhancements, kTextLeftStick, kTextRightStick, kTextSubtitles, kTextVideoEnhancements, kTextMsaa, kText8x, kTextFrameRate, kText30Fps, kText60Fps, kTextFullscreen, kEngineTextCount};
constexpr const char* kEngineTextsEnglish[] = {"Texture Filtering", "Bilinear", "Nearest", "Supersampling", "2x", "4x", "Interface Enhancement", "Font Scaling", "Vector Rune Font",
                                               "Right Stick Aiming", "Widescreen", "Enhanced Lighting", "Ambient Occlusion", "Smooth Light Transitions", "Film Grain", "Crowd Detail", "Original", "Max",
                                               "Loading Logo", "Joypad Enhancement", "Left Stick Sensitivity", "Right Stick Sensitivity", "Subtitles", "Video Enhancement", "MSAA", "8x", "Frame Rate",
                                               "30 fps", "60 fps", "Fullscreen"};
// UTF-8 here, converted to CP1252 on read (text rendering indexes fonts by CP1252 byte, see `DialogEntry::textRaw`).
constexpr const char* kEngineTextsFrench[] = {"Filtrage des textures", "Bilinéaire", "Au plus proche", "Suréchantillonnage", "2x", "4x", "Améliorations interface", "Mise à l'échelle des polices",
                                              "Police runique vectorielle", "Visée au stick droit", "Écran large", "Éclairage amélioré", "Occlusion ambiante", "Transitions de lumière douces",
                                              "Grain de pellicule", "Détail de la foule", "Original", "Max", "Logo de chargement", "Améliorations manette", "Sensibilité stick gauche",
                                              "Sensibilité stick droit", "Sous-titres", "Améliorations vidéo", "MSAA", "8x", "Fréquence d'images", "30 fps", "60 fps",
                                              "Plein écran"};
static_assert(std::size(kEngineTextsEnglish) == kEngineTextCount && std::size(kEngineTextsFrench) == kEngineTextCount);
// Rows of the screen string table (`IAM\Options`, same indices in English and French).
constexpr int32_t kGameTextFar = 0x04, kGameTextNear = 0x06, kGameTextOff = 0x3E, kGameTextOn = 0x3F, kGameTextLow = 0x49, kGameTextMedium = 0x4A, kGameTextHigh = 0x4B;

// Maps U+0080..U+00FF (two UTF-8 bytes) to the CP1252 byte of the same value; the rest as is (labels are ASCII plus accented Latin).
std::string latin1FromUtf8(const char* text) {
  std::string out;
  for (const char* c = text; *c != '\0'; ++c) {
    const auto b = static_cast<unsigned char>(*c);
    if ((b == 0xC2 || b == 0xC3) && c[1] != '\0') {
      out.push_back(static_cast<char>(((b & 0x03u) << 6) | (static_cast<unsigned char>(c[1]) & 0x3Fu)));
      ++c;
    } else {
      out.push_back(*c);
    }
  }
  return out;
}

struct EngineChoice {
  int32_t text, section, value;
};
// A choice-list record like the original's (names and sections of absent choices at -1, last word = index + 1).
std::array<int32_t, kOptionWords> engineRecord(int option, uint32_t apply, uint32_t clamp, int32_t name, std::initializer_list<EngineChoice> choices) {
  std::array<int32_t, kOptionWords> r{};
  r[kWCount] = static_cast<int32_t>(choices.size());
  r[kWApply] = static_cast<int32_t>(apply);
  r[kWClamp] = static_cast<int32_t>(clamp);
  r[6] = name;
  r[7] = kEngineTextSection;
  for (size_t i = 0; i < 5; ++i) r[13 + i] = r[18 + i] = -1;
  size_t i = 0;
  for (const EngineChoice& c : choices) {
    r[13 + i] = c.text;
    r[18 + i] = c.section;
    r[kWValues + i] = c.value;
    ++i;
  }
  r[34] = option + 1;
  return r;
}

}  // namespace

std::string engineOptionText(int index, GameLanguage language) {
  if (index < 0 || index >= kEngineTextCount) return {};
  return language == GameLanguage::French ? latin1FromUtf8(kEngineTextsFrench[index]) : std::string(kEngineTextsEnglish[index]);
}

GameLanguage optionsTextLanguage(const std::string& firstLine) { return firstLine == "Vid\xE9o" ? GameLanguage::French : GameLanguage::English; }

OptionsScreen::OptionsScreen(ui::System& system, Host& host) : system_(system), host_(host) {
  for (int i = 0; i < kOptionCount; ++i) {
    for (size_t k = 0; k < kOptionWords; ++k) records_[static_cast<size_t>(i)][k] = static_cast<int32_t>(kOptionRecordDefs[i].w[k]);
  }
  records_[kOptionTextureFilter] = engineRecord(kOptionTextureFilter, kApplyTextureFilter, kClampTextureFilter, kTextTextureFilter,
                                                {{kTextBilinear, kEngineTextSection, static_cast<int32_t>(EngineSettings::TextureFilter::Bilinear)},
                                                 {kTextNearest, kEngineTextSection, static_cast<int32_t>(EngineSettings::TextureFilter::Nearest)}});
  records_[kOptionSupersampling] = engineRecord(kOptionSupersampling, kApplySupersampling, kClampSupersampling, kTextSupersampling,
                                                {{kGameTextOff, 0, 1}, {kText2x, kEngineTextSection, 2}, {kText4x, kEngineTextSection, 4}});
  records_[kOptionMsaa] = engineRecord(kOptionMsaa, kApplyMsaa, kClampMsaa, kTextMsaa,
                                       {{kGameTextOff, 0, 1}, {kText2x, kEngineTextSection, 2}, {kText4x, kEngineTextSection, 4}, {kText8x, kEngineTextSection, 8}});
  records_[kOptionInterfaceEnhancements] = engineRecord(kOptionInterfaceEnhancements, 0, 0, kTextInterfaceEnhancements, {});  // category 2 label opening a page
  records_[kOptionInterfaceEnhancements][kWCategory] = 2;
  records_[kOptionVideoEnhancements] = engineRecord(kOptionVideoEnhancements, 0, 0, kTextVideoEnhancements, {});  // same
  records_[kOptionVideoEnhancements][kWCategory] = 2;
  records_[kOptionFontScaling] = engineRecord(kOptionFontScaling, kApplyFontScaling, kClampFontScaling, kTextFontScaling, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionVectorRuneFont] = engineRecord(kOptionVectorRuneFont, kApplyVectorRuneFont, kClampVectorRuneFont, kTextVectorRuneFont, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionRightStickAiming] =
      engineRecord(kOptionRightStickAiming, kApplyRightStickAiming, kClampRightStickAiming, kTextRightStickAiming, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionFullscreen] =
      engineRecord(kOptionFullscreen, kApplyFullscreen, kClampFullscreen, kTextFullscreen, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionWidescreen] = engineRecord(kOptionWidescreen, kApplyWidescreen, kClampWidescreen, kTextWidescreen, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionEnhancedLighting] =
      engineRecord(kOptionEnhancedLighting, kApplyEnhancedLighting, kClampEnhancedLighting, kTextEnhancedLighting, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionAmbientOcclusion] =
      engineRecord(kOptionAmbientOcclusion, kApplyAmbientOcclusion, kClampAmbientOcclusion, kTextAmbientOcclusion, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionSmoothLightTransitions] = engineRecord(kOptionSmoothLightTransitions, kApplySmoothLightTransitions, kClampSmoothLightTransitions, kTextSmoothLightTransitions,
                                                         {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionFilmGrain] = engineRecord(kOptionFilmGrain, kApplyFilmGrain, kClampFilmGrain, kTextFilmGrain,
                                            {{kGameTextOff, 0, 0}, {kGameTextLow, 0, 1}, {kGameTextMedium, 0, 2}, {kGameTextHigh, 0, 3}});
  records_[kOptionFrameRate] = engineRecord(kOptionFrameRate, kApplyFrameRate, kClampFrameRate, kTextFrameRate, {{kText30Fps, kEngineTextSection, 30}, {kText60Fps, kEngineTextSection, 60}});
  records_[kOptionCrowdDetail] = engineRecord(kOptionCrowdDetail, kApplyCrowdDetail, kClampCrowdDetail, kTextCrowdDetail,
                                              {{kTextOriginal, kEngineTextSection, 0}, {kGameTextNear, 0, 1}, {kGameTextFar, 0, 2}, {kTextMax, kEngineTextSection, 3}});
  records_[kOptionLoadingLogo] = engineRecord(kOptionLoadingLogo, kApplyLoadingLogo, kClampLoadingLogo, kTextLoadingLogo,
                                              {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionSubtitles] = engineRecord(kOptionSubtitles, kApplySubtitles, kClampSubtitles, kTextSubtitles, {{kGameTextOff, 0, 0}, {kGameTextOn, 0, 1}});
  records_[kOptionJoypadEnhancements] = engineRecord(kOptionJoypadEnhancements, 0, 0, kTextJoypadEnhancements, {});  // same
  records_[kOptionJoypadEnhancements][kWCategory] = 2;
  records_[kOptionLeftStickSensitivity] = engineRecord(kOptionLeftStickSensitivity, kApplyLeftStickSensitivity, kClampLeftStickSensitivity, kTextLeftStick, {{-1, -1, kStickSensitivityDefault}});
  records_[kOptionRightStickSensitivity] = engineRecord(kOptionRightStickSensitivity, kApplyRightStickSensitivity, kClampRightStickSensitivity, kTextRightStick, {{-1, -1, kStickSensitivityDefault}});
  records_[kOptionLeftStickSensitivity][kWCategory] = records_[kOptionRightStickSensitivity][kWCategory] = 1;  // sliders 0..100 (word 23)
  bindHandlers();
}

void OptionsScreen::bindHandlers() {
  clsMain_ = cls(kClsMain);
  clsConfirm_ = cls(kClsConfirm);
  wList_ = widget(kWList);
  wConfirm_ = widget(kWConfirm);
  for (size_t i = 0; i < slots_.size(); ++i) slots_[i] = system_.elementAt(kFirstSlot + static_cast<uint32_t>(i) * kSlotStride);

  ui::System& u = system_;
  clsControls_ = cls(kClsControls);
  for (const uint32_t entry : std::initializer_list<uint32_t>{kEnterMain, kEnterDisplay, kEnterAudio, kEnterGame, kEnterControls, kEnterController, kEnterDevice, kEnterRedefine, kEnterAdventure, kEnterSwim, kEnterShoot, kEnterFight,
                               ui::kEngineEnterInterfaceEnhancements, ui::kEngineEnterJoypadEnhancements, ui::kEngineEnterVideoEnhancements}) {
    u.bind(entry, [this](ui::Instance& i, int c) {
      enterPage(i, c);
      return 0;
    });
  }
  u.bind(kLeaveAny, [this](ui::Instance& i, int c) {
    leavePage(i, c);
    return 0;
  });
  u.bind(kLeaveAdventure, [this](ui::Instance& i, int c) {
    ORIG_ADDR(0x00491fe0);  // LeaveAdventureControlsPage: keeps the chosen row and applies the adventure bindings
    leavePage(i, c);
    host_.applyInputBindings(0);
    return 0;
  });
  u.bind(kMainInput, [this](ui::Instance& i, int c) { return screenInput(i, c); });
  u.bind(kMenuInput, [this](ui::Instance& i, int w) { return menuInput(i, w); });
  u.bind(kEnterConfirm, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x00492a70);  // EnterOptionsScreen: nothing changed, no confirmation, back to the root
    if (dirty_) system_.widget(wConfirm_).index = 1;
    else system_.switchClass(i, clsMain_);
    return 0;
  });
  u.bind(kLeaveConfirm, [this](ui::Instance&, int) {
    ORIG_ADDR(0x00492aa0);  // ClearOptionsDirtyFlag
    dirty_ = false;
    return 0;
  });
  u.bind(kSaveAndMain, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x00492ab0);  // SaveGameAndChangeClass
    host_.saveSettings();
    system_.switchClass(i, clsMain_);
    return 0;
  });
}

// Mode from the screens present: Sneak (9) gives 0, else start menu (0x1D) gives 1. Every record loses the "apply later"
// flag (bit 1) and gains "apply now" (bit 2). The root is the instance class, then activated (`InitOptionsMainPage`).
void OptionsScreen::initialize(ui::Instance& inst) {
  ORIG_ADDR(0x00490d50);  // ConfigureOptionsScreenSlide
  inst.cls = clsMain_;
  if (host_.slotPresent(kScreenSneak)) inst.mode = 0;
  else if (host_.slotPresent(kScreenStartMenu)) inst.mode = 1;
  for (int i = 0; i < kAllOptionCount; ++i) {
    int32_t& flags = word(i, kWFlags);
    flags = (flags & ~1) | 2;
  }
  // Layout. Element `0x004de0d0` is the Sneak "Options" button; its color (`+8`) is `g_abOptionsScreenColor`. Mode 0 (Sneak tab):
  // list at x = 100, confirmation at 0xA0; mode 1 (start menu): 0x46 and 0x78, confirmation in white. Flag 0x200 (choice sparks)
  // only in mode 0. The root page is placed at once (zero-length `StartDirectionalSlide`): at the origin in mode 0, off-screen
  // right (x = 640) in mode 1, from where the start menu slides it in (`EnterStartMenuOptionsPage`). In mode 0 the instance is
  // unhidden (`SetInstanceRenderFlags(…, 0x40000001, 0)`) and the Sneak hides it again at once (`InitializeSneakDeviceScreen`).
  const ui::Element& tab = system_.element(system_.elementAt(kOptionsTabElement));
  if (inst.mode == 0) {
    system_.setListColor(wList_, tab.colorR, tab.colorG, tab.colorB);
    system_.setListColor(wConfirm_, tab.colorR, tab.colorG, tab.colorB);
    system_.setListX(wList_, 100);
    system_.setListX(wConfirm_, 0xA0);
    system_.applyObjectFlagsToList(wList_, 0x40000200, true);
    system_.applyObjectFlagsToList(wConfirm_, 0x40000200, true);
    inst.hidden = false;
    system_.startDirectionalSlide(inst.cls, 0, 0.0f, 0x40010000u);
  } else if (inst.mode == 1) {
    system_.setListColor(wList_, tab.colorR, tab.colorG, tab.colorB);
    system_.setListColor(wConfirm_, 0xFF, 0xFF, 0xFF);
    system_.setListX(wList_, 0x46);
    system_.setListX(wConfirm_, 0x78);
    system_.applyObjectFlagsToList(wList_, 0x40000200, false);
    system_.applyObjectFlagsToList(wConfirm_, 0x40000200, false);
    system_.startDirectionalSlide(inst.cls, 3, 0.0f, 0x40010000u);
  }
  system_.activate(inst);
}

// Used slots (`+0x3C` != -1) are spread vertically from 0x50 (mode 0) or 0x78 (mode 1); n >= 2 slots step by
// (0x118 - 20 n [- 140 if n <= 3]) / (n - 1) + 20 (truncating division). Empty slots keep their y.
void OptionsScreen::layoutListEntryPositions(const ui::Instance& inst) {
  ORIG_ADDR(0x004910b0);  // LayoutListEntryPositions
  ui::System& u = system_;
  const ui::Widget& list = u.widget(wList_);
  int used = 0;
  for (int i = 0; i < list.count; ++i) used += u.element(list.elements[static_cast<size_t>(i)]).listIndex != -1 ? 1 : 0;
  if (used == 0) return;
  int step = 0;
  if (used >= 2) step = ((used <= 3 ? -140 : 0) + 0x118 - used * 0x14) / (used - 1) + 0x14;
  int y = inst.mode == 0 ? 0x50 : 0x78;
  for (int i = 0; i < list.count; ++i) {
    ui::Element& e = u.element(list.elements[static_cast<size_t>(i)]);
    if (e.listIndex == -1) continue;
    e.y = static_cast<int16_t>(y);
    y += step;
  }
}

int OptionsScreen::currentPageSelection() const { return const_cast<ui::System&>(system_).widget(wList_).index; }

// The option choice is reloaded from the setting (`Clamp*`); the slot keeps the option (`+0x3c`) and child page. Flags depend
// on the category: a label (2) without child page is disabled and hidden, an empty slot (-1) disabled.
void OptionsScreen::configureSlot(int slot, int option, uint32_t child) {
  ORIG_ADDR(0x00490f90);  // ConfigureObjectRenderByType
  ui::System& u = system_;
  const int e = slots_[static_cast<size_t>(slot)];
  if (option != -1) clamp(option);
  ui::Element& el = u.element(e);
  el.listIndex = option;
  el.child = child == 0 ? -1 : cls(child);
  u.setObjectRenderFlags(e, 0x8000001c, false);
  u.setObjectRenderFlags(e, 0x40000008, false);
  u.setObjectRenderFlags(e, 0x80000001, true);
  bool usable = false;
  if (option != -1) {
    const int category = word(option, kWCategory);
    if (category == 2) {
      u.setObjectRenderFlags(e, 0x80000010, true);
      el.type = (el.type & ~0xFFu) | 0x53;  // `*(char *)(slot + 0x24)`: the font
      if (child == 0) {
        u.setObjectRenderFlags(e, 0x40000008, true);
        u.setObjectRenderFlags(e, 0x80000001, false);
      } else {
        usable = true;
      }
    } else if (category == 6) {
      u.setObjectRenderFlags(e, 0x80000010, true);
      el.type = (el.type & ~0xFFu) | 0x53;  // `*(char *)(slot + 0x24)`: the font
      usable = true;
    } else {
      u.setObjectRenderFlags(e, category == 5 ? 0x80000010 : 0x80000008, true);
      el.type = (el.type & ~0xFFu) | 0x4A;
      usable = true;
    }
  }
  u.setObjectRenderFlags(e, 0x20000004, !usable);
}

// The `Init*Page` functions (0x491200 to 0x492890). Each page configures its slots (`kPages`), restores the row chosen on its
// last visit (class `+0x50`; the first visit of a page whose first slot is disabled starts at row 1), takes the first usable
// row if the restored one is empty or "back", clears the instance's new keys and leaves key capture. The root's last slot
// depends on the mode: empty for the Sneak, "back" (to the start menu) for the start menu.
void OptionsScreen::enterPage(ui::Instance& inst, int clsIndex) {
  ui::System& u = system_;
  const uint32_t address = u.cls(clsIndex).address;
  const PageConfig* page = nullptr;
  for (const PageConfig& p : kPages) {
    if (p.cls == address) page = &p;
  }
  if (page == nullptr) return;
  if (address == kClsDisplay) {  // `InitDisplaySettingsMenu` (0x4913f0): devices, then modes, on every entry
    enumerateDevices();
    enumerateDisplayModes();
  }
  std::array<SlotConfig, 16> slots = page->slots;
  // Without engine options, only the original slots, in order (those after engine options move up).
  const auto end = std::remove_if(slots.begin(), slots.end(), [&](const SlotConfig& s) {
    const bool engine = s.option >= kOptionCount && s.option < kAllOptionCount;
    return engine && !engineOptions_;
  });
  std::fill(end, slots.end(), none);
  for (size_t i = 0; i < slots.size(); ++i) {
    SlotConfig s = slots[i];
    if (address == kClsMain && i == (engineOptions_ ? 7u : 4u)) s = {inst.mode == 1 ? kOptionBack : -1, 0};  // root's last slot
    if (address == kClsRedefine && i == 0) s = {deviceMode() == 1 ? 0x14 : deviceMode() == 2 ? 0x15 : -1, 0};  // title: chosen device family
    configureSlot(static_cast<int>(i), s.option, s.child);
  }
  for (const ModeSlot& m : kModeSlots) {
    if (m.cls != address) continue;
    if (deviceMode() == 1) configureSlot(m.slot, m.keyboardOption, 0);
    else if (deviceMode() == 2) configureSlot(m.slot, -1, 0);
  }
  ui::Class& c = u.cls(clsIndex);
  if (c.f50 == 0 && (u.element(slots_[0]).f30 & 4) != 0) c.f50 = 1;
  ui::Widget& list = u.widget(wList_);
  list.index = static_cast<int>(c.f50);
  const int selected = u.selectedElement(wList_);
  if (selected >= 0) {
    const int option = u.element(selected).listIndex;
    if (option == kOptionBack || option == -1) {
      for (int i = 0; i < list.count; ++i) {
        if ((u.element(list.elements[static_cast<size_t>(i)]).f30 & 4) == 0) {
          list.index = i;
          break;
        }
      }
    }
  }
  layoutListEntryPositions(inst);
  inst.keys = 0;
  capturing_ = false;  // `INT_00660b84 = 0` at the end of every `Init*Page`
  // The four binding pages arm timer 6 (500 ms) last: the page stays frozen until the validation key that opened it is released.
  if (address == kClsAdventure || address == kClsSwim || address == kClsShoot || address == kClsFight) system_.invokeTimer(6, kCaptureFreezeMs, inst);
}

// `INT_004dd628` is `+0x50` of the Controls page class (the row `StoreOptionsPageSelection` kept): 1 for option 0x14
// (keyboard and mouse), 2 for option 0x15 (joypad); `FUN_00490b90` maps it to option 0x14, 0x15 or -1.
int OptionsScreen::deviceMode() const {
  const uint32_t selection = const_cast<ui::System&>(system_).cls(clsControls_).f50;
  return selection == 1 ? 1 : selection == 2 ? 2 : 0;
}

// Leaving a page keeps the chosen row.
void OptionsScreen::leavePage(ui::Instance&, int clsIndex) {
  ORIG_ADDR(0x00492a60);  // StoreOptionsPageSelection
  system_.cls(clsIndex).f50 = static_cast<uint32_t>(system_.widget(wList_).index);
}

// Root handler. Mode 1 (start menu): "back" returns the keys to the menu. Mode 0 (Sneak): left / right return the keys to the
// Sneak (which changes tab); "back" or "close" closes the Sneak.
int OptionsScreen::screenInput(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x00492ad0);  // HandleOptionsScreenInput
  if (inst.mode == 1) {
    if ((inst.keys & 0x20) != 0) {
      host_.activateSlot(kScreenStartMenu);
      system_.startDirectionalSlide(clsIndex, 3, 15.0f, 0x40010000u);  // the page slides out right in 15 frames
      return 1;
    }
  } else if (inst.mode == 0) {
    if ((inst.keys & 3) != 0) {
      host_.activateSlot(kScreenSneak);
      return 1;
    }
    if ((inst.keys & 0x20) != 0 || (inst.keys & 0x2000) != 0) {
      host_.processSlot(kScreenSneak);
      return 1;
    }
  }
  return 0;
}

// `SetObjectStateFlag` or a call to the apply function depending on record flag 2, then `DAT_009103c8` = 1.
void OptionsScreen::changed(int option) {
  int32_t& flags = word(option, kWFlags);
  if ((flags & 2) == 0) {
    flags |= 1;
  } else {
    apply(option);
    flags &= ~1;
  }
  dirty_ = true;
}

// Shared list handler: up / down move the row (validating a row with a child page opens it), then the row's option handles
// the keys: a choice list (0, and 4) cycles with left (backwards) and right / validate, a slider (1) moves by 10 with left /
// right (0 to 100), "back" to the start menu (6) on the root returns the keys to the menu. Categories 3 and 5 are below.
int OptionsScreen::menuInput(ui::Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x00492da0);  // ProcessObjectMenuInput
  if (!capturing_) system_.moveMenuElementSelection(inst, widgetIndex, 4, 8);
  const int selected = system_.selectedElement(widgetIndex);
  if (selected < 0) return 0;
  const int option = system_.element(selected).listIndex;
  if (option < 0 || option >= kAllOptionCount) return 0;
  const int category = word(option, kWCategory);
  const uint32_t keys = inst.keys;
  switch (category) {
    case 0:
    case 4: {  // category 4 cycles like 0; choosing the device (option 8) then enumerates its modes
      const int count = word(option, kWCount);
      int32_t& choice = word(option, kWSelected);
      if ((keys & 1) != 0) {
        int next = choice == 0 ? count - 1 : choice - 1;
        if (choice != 0 && count <= next) next = count - 1;
        choice = next;
      } else if ((keys & 0x12) != 0) {
        int next;
        if (choice == count - 1) {
          next = 0;
          if (count < 1) next = count - 1;
        } else {
          next = choice + 1;
          if (count <= next) next = count - 1;
        }
        choice = next;
      } else {
        return 0;
      }
      changed(option);
      if (option == 8) {  // `FreeDisplayModeList`, `EnumerateDisplayModes`, `DispatchObjectCallback(2)`: modes reread for the new device
        enumerateDisplayModes();
        clamp(2);
      }
      return 0;
    }
    case 1: {
      const int choice = word(option, kWSelected);
      int32_t& value = valueCell(option, choice);
      if ((keys & 1) != 0) {
        value = std::max(value - 10, 0);
      } else if ((keys & 0x12) != 0) {
        value = std::min(value + 10, 100);
      } else {
        return 0;
      }
      changed(option);
      return 0;
    }
    case 3: return bindingInput(inst, widgetIndex, option);
    case 5: return restoreDefaults(inst, option);
    case 6:
      if ((keys & 0x10) != 0 && inst.cls == clsMain_) {
        host_.activateSlot(kScreenStartMenu);
        system_.startDirectionalSlide(inst.cls, 3, 15.0f, 0x40010000u);
      }
      return 0;
    default:
      return 0;  // 2: label
  }
}

// `cell` is the record cell receiving the button: 1 keyboard (device 1), 3 mouse (2), 2 joypad (4); -1 only detects a
// keyboard key (true without binding). Codes 0, 1 and 4 are refused (none, Escape, an axis). If another category 3 row of the
// same family had the code, it gets this row's old code (the keys SWAP; first row found, possibly this one).
bool OptionsScreen::captureButton(int option, int cell) {
  ORIG_ADDR(0x00492b50);  // HandleButtonInput
  const int mask = cell == 2 ? 4 : cell == 3 ? 2 : 1;
  uint32_t code = 0;
  if (!host_.firstPressedButton(mask, code)) return false;
  if (cell == -1) return true;
  if (code == 1 || code == 0 || code == 4) return false;
  int other = -1;
  if (word(option, kWCategory) == 3) {
    for (int k = 0; k < kOptionCount; ++k) {
      if (word(k, kWCategory) == 3 && word(k, kBindingWordFamily) == word(option, kBindingWordFamily) && word(k, static_cast<size_t>(kBindingWordFamily + cell)) == static_cast<int32_t>(code)) {
        other = k;
        break;
      }
    }
  }
  if (other != -1) {
    word(other, static_cast<size_t>(kBindingWordFamily + cell)) = word(option, static_cast<size_t>(kBindingWordFamily + cell));
    changed(other);
  }
  word(option, static_cast<size_t>(kBindingWordFamily + cell)) = static_cast<int32_t>(code);
  changed(option);
  return true;
}

// `ProcessObjectMenuInput` category 3 (key binding). Validating a row starts capture: timer 6 freezes the screen 500 ms (so the
// validation itself is not taken), the row is marked and the page's "back" key no longer propagates (class flag 0x80). While
// capturing the row is fixed: keyboard then mouse are polled on the keyboard-and-mouse page, joypad then keyboard (which
// cancels) on the joypad page; an accepted button (or a cancelling key) arms 500 ms of freeze and ends capture.
int OptionsScreen::bindingInput(ui::Instance& inst, int widgetIndex, int option) {
  ui::System& u = system_;
  const int selected = u.selectedElement(widgetIndex);
  if (!capturing_) {
    if ((inst.keys & 0x10) == 0) return 0;
    // (the original also refuses while timer 6 runs: the instance is then frozen and this handler is not called)
    u.invokeTimer(6, kCaptureFreezeMs, inst);
    capturing_ = true;
    u.setObjectRenderFlags(selected, 0x40000002, true);
    u.setRenderFlagBits(u.cls(inst.cls), 0x20000080, true);
    return 0;
  }
  const int mode = deviceMode();
  bool done = false;
  if (mode == 1) done = captureButton(option, 1) || captureButton(option, 3);
  else if (mode == 2) done = captureButton(option, 2) || captureButton(option, -1);
  if (done) {
    u.invokeTimer(6, kCaptureFreezeMs, inst);
    capturing_ = false;
  }
  if (!capturing_) {
    u.setObjectRenderFlags(selected, 0x40000002, false);
    u.setRenderFlagBits(u.cls(inst.cls), 0x20000080, false);
  }
  return 0;
}

// `ProcessObjectMenuInput` category 5 (defaults). Validating restores the `InitializeSaveDefaults` values: keyboard and mouse
// arrays on the keyboard-and-mouse page, the joypad array on the joypad page; the page is reentered (rows reread the bindings)
// and the settings are marked dirty.
int OptionsScreen::restoreDefaults(ui::Instance& inst, int option) {
  if ((inst.keys & 0x10) == 0) return 0;
  GameSettings& s = host_.settings();
  const int mode = deviceMode();
  if (mode == 1) {
    for (size_t i = 0; i < GameSettings::kBindingCount; ++i) {
      s.keyboardBindings[i] = kDefaultKeyboardBindings[i];
      s.mouseBindings[i] = kDefaultMouseBindings[i];
    }
  } else if (mode == 2) {
    // Deviation: Dreamcast bindings; the original uses its own joypad defaults.
    for (size_t i = 0; i < GameSettings::kBindingCount; ++i) s.joystickBindings[i] = kDreamcastJoystickBindings[i];
  } else {
    return 0;
  }
  system_.switchClass(inst, inst.cls);
  int32_t& flags = word(option, kWFlags);
  if ((flags & 2) == 0) flags |= 1;
  dirty_ = true;
  return 0;
}

// ---- Settings ----

namespace {
int clampToCount(int value, int count) { return count <= value ? count - 1 : value; }
}  // namespace

// The table's reload (`Clamp*Option`, `StoreSensitivityOption`, `SyncVideoModeOption`...) and apply (`Apply*Option`...)
// functions, dispatched on the original function address. Volume conversions were read from the disassembly (the decompiler
// loses the x87 value).
void OptionsScreen::clamp(int option) {
  const uint32_t fn = static_cast<uint32_t>(word(option, kWClamp));
  if (fn == 0) return;
  GameSettings& s = host_.settings();
  int32_t& selected = word(option, kWSelected);
  const int count = word(option, kWCount);
  auto sliderFromVolume = [&](int32_t volume) {  // 100 - volume x 2.5 (0 above 40), truncated
    const double slider = volume > 40 ? 0.0 : 100.0 - static_cast<double>(volume) * 2.5;
    selected = count < 1 ? count - 1 : 0;
    valueCell(option, selected) = static_cast<int32_t>(slider);
  };
  switch (fn) {
    case kClampClip: {
      int i = 0;
      if (static_cast<uint32_t>(word(option, kWValues)) < s.clipDistance) {
        int32_t v;
        do {
          if (count <= i) break;
          ++i;
          v = word(option, kWValues + static_cast<size_t>(i));
        } while (static_cast<uint32_t>(v) < s.clipDistance);
      }
      selected = clampToCount(i, count);
      break;
    }
    case kClampMesh: selected = clampToCount(static_cast<int8_t>(s.miscMeshFollow), count); break;
    case kClampChar: selected = clampToCount(static_cast<int8_t>(s.characterRender), count); break;
    case kClampStreet: selected = clampToCount(static_cast<int8_t>(s.streetActivity), count); break;
    case kClampDetail: selected = clampToCount(static_cast<int8_t>(s.detailLevel), count); break;
    case kClampSound: sliderFromVolume(s.soundVolume); break;
    case kClampCd: sliderFromVolume(s.cdVolume); break;
    case kClampVoice: sliderFromVolume(s.voiceVolume); break;
    case kClampDevice: selected = clampToCount(static_cast<int8_t>(s.audioDevice), count); break;
    case kClampDuelOrbit: selected = clampToCount(static_cast<int8_t>(s.duelOrbit), count); break;
    case kClampConfigByte: selected = clampToCount(static_cast<int8_t>(s.audioConfig), count); break;
    case kClampFightDifficulty: selected = clampToCount(s.fightDifficulty, count); break;
    case kClampShootDifficulty: selected = clampToCount(s.shootDifficulty, count); break;
    case kClampPitch: selected = clampToCount(static_cast<int8_t>(s.pitchInvert), count); break;
    case kLoadBinding: {  // `LoadInputBindingFromSystem` (0x490320): the three cells from the settings bindings
      const size_t index = static_cast<size_t>(word(option, kBindingWordAction) + word(option, kBindingWordFamily) * static_cast<int32_t>(GameSettings::kActionsPerFamily));
      if (index < GameSettings::kBindingCount) {
        word(option, kBindingWordFamily + 1) = static_cast<int32_t>(s.keyboardBindings[index]);
        word(option, kBindingWordFamily + 2) = static_cast<int32_t>(s.joystickBindings[index]);
        word(option, kBindingWordFamily + 3) = static_cast<int32_t>(s.mouseBindings[index]);
      }
      break;
    }
    case kClampLeftStickSensitivity:
    case kClampRightStickSensitivity:
      selected = 0;
      valueCell(option, 0) = fn == kClampLeftStickSensitivity ? host_.engineSettings().leftStickSensitivity : host_.engineSettings().rightStickSensitivity;
      break;
    case kStoreSensitivity:
      selected = count < 1 ? count - 1 : 0;
      if (option == 0x17) valueCell(option, selected) = s.turnSensitivity;
      else if (option == 0x18) valueCell(option, selected) = s.pitchSpeed;
      break;
    case kSyncModes:    // `SyncDisplayModeListOption` (0x48fa90): list count and clamped current mode into option 2; no list, nothing
    case kSyncVideo: {  // `SyncVideoModeOption` (0x48fde0): same for the option 8 device list
      const bool modesList = fn == kSyncModes;
      if (modesList ? !modesListed_ : !devicesListed_) break;
      const int listCount = static_cast<int>(modesList ? modeNames_.size() : deviceNames_.size());
      word(option, kWCount) = listCount;
      selected = modesList ? modeCurrent_ : deviceCurrent_;
      if (listCount <= selected) selected = listCount - 1;
      word(option, kWValues) = 1;  // `*(word 23)`: the list pointer (non-null: it exists)
      break;
    }
    case kClampMsaa: {  // GPU-supported choices; an unsupported setting shows the largest supported one below (what the renderer uses)
      constexpr EngineChoice kChoices[] = {{kGameTextOff, 0, 1}, {kText2x, kEngineTextSection, 2}, {kText4x, kEngineTextSection, 4}, {kText8x, kEngineTextSection, 8}};
      int listed = 0;
      selected = 0;
      for (size_t i = 0; i < 5; ++i) {
        word(option, 13 + i) = word(option, 18 + i) = -1;
        word(option, kWValues + i) = 0;
      }
      for (const EngineChoice& c : kChoices) {
        if (c.value > 1 && !host_.msaaSupported(c.value)) continue;
        word(option, 13 + static_cast<size_t>(listed)) = c.text;
        word(option, 18 + static_cast<size_t>(listed)) = c.section;
        word(option, kWValues + static_cast<size_t>(listed)) = c.value;
        if (c.value <= host_.engineSettings().msaa) selected = listed;
        ++listed;
      }
      word(option, kWCount) = listed;
      break;
    }
    case kClampTextureFilter:
    case kClampSupersampling:
    case kClampFontScaling:
    case kClampVectorRuneFont:
    case kClampRightStickAiming:
    case kClampWidescreen:
    case kClampFullscreen:
    case kClampEnhancedLighting:
    case kClampAmbientOcclusion:
    case kClampSmoothLightTransitions:
    case kClampFilmGrain:
    case kClampCrowdDetail:
    case kClampFrameRate:
    case kClampLoadingLogo:
    case kClampSubtitles: {  // engine options: the choice whose value matches the setting (else the first)
      const EngineSettings& e = host_.engineSettings();
      const int32_t current = fn == kClampTextureFilter ? static_cast<int32_t>(e.textureFilter) : fn == kClampSupersampling ? e.supersampling
                            : fn == kClampFontScaling   ? (e.fontScaling ? 1 : 0)
                            : fn == kClampVectorRuneFont ? (e.vectorRuneFont ? 1 : 0)
                            : fn == kClampRightStickAiming ? (e.rightStickAiming ? 1 : 0)
                            : fn == kClampWidescreen     ? (e.widescreen ? 1 : 0)
                            : fn == kClampFullscreen ? (e.fullscreen ? 1 : 0)
                            : fn == kClampEnhancedLighting ? (e.enhancedLighting ? 1 : 0)
                            : fn == kClampAmbientOcclusion ? (e.ambientOcclusion ? 1 : 0)
                            : fn == kClampSmoothLightTransitions ? (e.smoothLightTransitions ? 1 : 0)
                            : fn == kClampFilmGrain      ? e.filmGrain
                            : fn == kClampCrowdDetail    ? e.crowdDetail
                            : fn == kClampFrameRate      ? e.frameRate
                            : fn == kClampLoadingLogo    ? (e.loadingLogo ? 1 : 0)
                                                         : (e.subtitles ? 1 : 0);
      selected = 0;
      for (int i = 0; i < count; ++i) {
        if (valueCell(option, i) == current) selected = i;
      }
      break;
    }
    default: break;
  }
}

void OptionsScreen::apply(int option) {
  const uint32_t fn = static_cast<uint32_t>(word(option, kWApply));
  if (fn == 0) return;
  GameSettings& s = host_.settings();
  if (fn == kStoreBinding) {  // `StoreInputBindingToSystem` (0x4902c0); reread in `ApplyInputBindings`
    const size_t index = static_cast<size_t>(word(option, kBindingWordAction) + word(option, kBindingWordFamily) * static_cast<int32_t>(GameSettings::kActionsPerFamily));
    if (index < GameSettings::kBindingCount) {
      s.keyboardBindings[index] = static_cast<uint32_t>(word(option, kBindingWordFamily + 1));
      s.joystickBindings[index] = static_cast<uint32_t>(word(option, kBindingWordFamily + 2));
      s.mouseBindings[index] = static_cast<uint32_t>(word(option, kBindingWordFamily + 3));
    }
    return;
  }
  if (fn == kChangeResolution) {
    applyDisplayResolution(option);
    host_.settingsChanged();
    return;
  }
  if (fn == kApplyVideo) {
    applyVideoMode(option);
    host_.settingsChanged();
    return;
  }
  const int32_t selected = word(option, kWSelected);
  const int32_t value = valueCell(option, selected);
  auto volumeFromSlider = [&]() { return static_cast<int32_t>(static_cast<double>(100 - value) * 0.4000000059604645); };  // (100 - slider) x 0.4, truncated
  switch (fn) {
    case kApplyClip: s.clipDistance = std::min<uint32_t>(static_cast<uint32_t>(value), 200); break;
    case kApplyMesh: s.miscMeshFollow = static_cast<uint8_t>(value); break;
    case kApplyChar: s.characterRender = static_cast<uint8_t>(value); break;
    case kApplyStreet: s.streetActivity = static_cast<uint8_t>(value); break;
    case kApplyDetail: s.detailLevel = static_cast<uint8_t>(value); break;
    case kApplySound:
      s.soundVolume = volumeFromSlider();
      host_.testVoiceVolume();  // `LoadADPAnimation("zvod001.adp")`
      break;
    case kApplyCd: s.cdVolume = volumeFromSlider(); break;
    case kApplyVoice: s.voiceVolume = volumeFromSlider(); break;
    case kApplyDevice:
      s.audioDevice = static_cast<uint8_t>(value);
      host_.setSound3dMode(static_cast<int8_t>(s.audioDevice) != 0);  // `SetSound3DMode((char)byte)`
      break;
    case kApplyDuelOrbit: s.duelOrbit = static_cast<uint8_t>(value); break;
    case kApplyConfigByte: s.audioConfig = static_cast<uint8_t>(value); break;
    case kApplyFightDifficulty: s.fightDifficulty = static_cast<int16_t>(value); break;
    case kApplyShootDifficulty: s.shootDifficulty = static_cast<int16_t>(value); break;
    case kApplyPitch: s.pitchInvert = static_cast<uint8_t>(value); break;
    case kWritePitchMode: s.pitchMode = static_cast<uint8_t>(value); break;
    case kApplySensitivity:
      if (option == 0x17) s.turnSensitivity = static_cast<int16_t>(value);
      else if (option == 0x18) s.pitchSpeed = static_cast<int16_t>(value);
      break;
    case kApplyTextureFilter: host_.engineSettings().textureFilter = static_cast<EngineSettings::TextureFilter>(value); break;
    case kApplySupersampling: host_.engineSettings().supersampling = value; break;
    case kApplyMsaa: host_.engineSettings().msaa = value; break;
    case kApplyFontScaling: host_.engineSettings().fontScaling = value != 0; break;
    case kApplyVectorRuneFont: host_.engineSettings().vectorRuneFont = value != 0; break;
    case kApplyRightStickAiming: host_.engineSettings().rightStickAiming = value != 0; break;
    case kApplyWidescreen: host_.engineSettings().widescreen = value != 0; break;
    case kApplyFullscreen:  // the window switches at once, like a resolution change
      host_.engineSettings().fullscreen = value != 0;
      host_.applyFullscreen(value != 0);
      break;
    case kApplyEnhancedLighting: host_.engineSettings().enhancedLighting = value != 0; break;
    case kApplyAmbientOcclusion: host_.engineSettings().ambientOcclusion = value != 0; break;
    case kApplySmoothLightTransitions: host_.engineSettings().smoothLightTransitions = value != 0; break;
    case kApplyFilmGrain: host_.engineSettings().filmGrain = value; break;
    case kApplyCrowdDetail: host_.engineSettings().crowdDetail = value; break;
    case kApplyFrameRate: host_.engineSettings().frameRate = value; break;
    case kApplyLoadingLogo: host_.engineSettings().loadingLogo = value != 0; break;
    case kApplySubtitles: host_.engineSettings().subtitles = value != 0; break;
    case kApplyLeftStickSensitivity: host_.engineSettings().leftStickSensitivity = value; break;
    case kApplyRightStickSensitivity: host_.engineSettings().rightStickSensitivity = value; break;
    default: return;
  }
  host_.settingsChanged();
}

const std::vector<std::string>* OptionsScreen::displayNames(int option) const {
  if (option == 2) return modesListed_ ? &modeNames_ : nullptr;
  if (option == 8) return devicesListed_ ? &deviceNames_ : nullptr;
  return nullptr;
}

// With `EnumDisplayModeCallback` (0x43ae70). Modes are named "%d x %d x %d bpp"; the current one has the size of
// `g_dwScreenResolution` (else the first). `SyncDisplayModeListOption` (`clamp(2)`) then copies the bounds into option 2.
// Deviation: the original keeps at most 32 16-bit modes (`AllocateStringList(0x20, 0x100)`) of at least 640 x 480 (windowed:
// smaller than the desktop). Here: all host screen modes, plus the current size if missing (the window can have any size).
void OptionsScreen::enumerateDisplayModes() {
  ORIG_ADDR(0x0043abd0);  // EnumerateDisplayModes
  modes_ = host_.displayModes();
  const GameSettings& s = host_.settings();
  const int currentWidth = s.screenWidth, currentHeight = s.screenHeight;
  if (currentWidth != 0 && currentHeight != 0) {
    const bool known = std::any_of(modes_.begin(), modes_.end(), [&](const Host::DisplayMode& m) { return m.width == currentWidth && m.height == currentHeight; });
    if (!known) {
      const Host::DisplayMode current{currentWidth, currentHeight, modes_.empty() ? 32 : modes_.front().bitsPerPixel};
      const auto at = std::find_if(modes_.begin(), modes_.end(), [&](const Host::DisplayMode& m) { return m.width * m.height > currentWidth * currentHeight; });
      modes_.insert(at, current);
    }
  }
  modeNames_.clear();
  modeCurrent_ = 0;
  for (size_t i = 0; i < modes_.size(); ++i) {
    modeNames_.push_back(std::to_string(modes_[i].width) + " x " + std::to_string(modes_[i].height) + " x " + std::to_string(modes_[i].bitsPerPixel) + " bpp");
    if (modes_[i].width == currentWidth && modes_[i].height == currentHeight) modeCurrent_ = static_cast<int>(i);
  }
  modesListed_ = true;
  clamp(2);
}

// Deviation: one entry, the GPU driver. The original lists the Direct3D devices (DirectDrawEnumerate), then "DirectX software
// render" and "The Nomad Soul software render" (`kSoftwareRenderEntries`); the current choice is the settings video mode.
void OptionsScreen::enumerateDevices() {
  ORIG_ADDR(0x0043a3f0);  // EnumDirect3DDevices
  deviceNames_.assign(1, host_.graphicsDeviceName());
  deviceCurrent_ = 0;
  devicesListed_ = true;
  clamp(8);
}

// `ApplyDisplayModeIndex(choice)`: `g_dwScreenResolution` becomes the mode's (width, height) and the window is resized (no
// DirectDraw surfaces or clouds to recreate: the host applies the size). A choice outside the list does nothing.
void OptionsScreen::applyDisplayResolution(int option) {
  ORIG_ADDR(0x0048fa50);  // ChangeDisplayResolutionOption
  const int32_t selected = word(option, kWSelected);
  if (selected < 0 || static_cast<size_t>(selected) >= modes_.size()) return;
  const Host::DisplayMode& mode = modes_[static_cast<size_t>(selected)];
  GameSettings& s = host_.settings();
  s.screenWidth = static_cast<uint16_t>(mode.width);
  s.screenHeight = static_cast<uint16_t>(mode.height);
  host_.applyDisplayMode(mode.width, mode.height);
}

// The last two list entries select software rendering (mode 1 then 2 in the second byte of `g_dwGameSettings`, first byte 0);
// the others a device (second byte 0, first byte = index). `ReinitializeDirect3DDevice` is not needed on the GPU. Options 3 to 7
// then reload their setting (`Clamp*`: software rendering forces defaults the page must show).
void OptionsScreen::applyVideoMode(int option) {
  ORIG_ADDR(0x0048fd00);  // ApplyVideoModeOption
  GameSettings& s = host_.settings();
  const int devices = word(option, kWCount) - kSoftwareRenderEntries, choice = word(option, kWSelected);
  if (choice < devices) {
    s.windowMode = 0;
    s.videoMode = static_cast<uint8_t>(choice);
  } else if (choice - devices < kSoftwareRenderEntries) {  // software entries (none here)
    s.windowMode = static_cast<uint8_t>(choice - devices + 1);
    s.videoMode = 0;
  }
  for (int k = 3; k <= 7; ++k) clamp(k);
}

}  // namespace omikron::game

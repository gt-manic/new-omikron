#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::game {

// Persistent game settings: the 0xDA8-byte header of `IAM\GAMES` (`g_abSaveGameData` 0x90e180), read at startup by
// `LoadSaveGame` (0x409200; signature "OMK_SAVE", version 0x10000 or 0x10001) and rewritten by `SaveGamesDataBase`
// (0x4092a0). Only the settings the options screen (0x23) changes and the simulation reads are decoded (they are written
// by the `Apply*Option` / `Clamp*Option` functions, 0x48fa50 to 0x490480); the rest of the header (debug flags...) is
// kept as is so rewriting does not lose it.
struct GameSettings {
  static constexpr size_t kHeaderSize = 0xDA8;
  // Offsets in the header (global address - 0x0090e180).
  enum Offset : size_t {
    kResolution = 0x0C,      // g_dwScreenResolution: width (low word), height
    kMiscMeshFollow = 0x10,  // g_bSkyEnabled ("Display Sky" option)
    kCharacterRender = 0x11, // g_bCharacterRenderActive
    kClipDistance = 0x14,    // g_nDefaultClipDistance
    kSoundVolume = 0x18,     // g_dwSoundVolume
    kCdVolume = 0x1C,        // g_nCdAudioVolume
    kVoiceVolume = 0x20,     // g_nAllVoiceVolume
    kAudioDevice = 0x24,     // BYTE_0090e1a4
    kAudioConfig = 0x25,     // BYTE_0090e1a5
    kFightDifficulty = 0x26, // DAT_0090e1a6 (short): fight difficulty (options screen option 16)
    kShootDifficulty = 0x28, // g_nDifficultyLevel (low word): shoot difficulty (option 17)
    kDuelOrbit = 0x2A,       // g_nDifficultyLevel._2_1_: duel camera orbit (option 18)
    kTurnSensitivity = 0x2C, // g_wTurnSensitivityPercent
    kPitchSpeed = 0x2E,      // g_nCameraPitchSpeed (low word)
    kPitchInvert = 0x30,     // g_nCameraPitchSpeed._2_1_ (option 25)
    kPitchMode = 0x31,       // g_nCameraPitchSpeed._3_1_ (option 27)
    kKeyboardBindings = 0x34,  // g_dwJoystickInputBindings 0x90e1b4 (misnamed: KEYBOARD keys), 56 words
    kMouseBindings = 0x114,    // g_dwInputBindings 0x90e294 (misnamed: MOUSE), 56 words
    kJoystickBindings = 0x1F4, // g_dwJoystickBindings 0x90e374, 56 words
    kBestTimes = 0x2D4,      // DAT_0090e454: best times, 4 pages of 5 entries of 0x24 bytes (`InsertSortedTagStat`)
    kVideoMode = 0x5A4,      // g_dwGameSettings._0_1_: video mode
    kWindowMode = 0x5A5,     // g_dwGameSettings._1_1_: 0 fullscreen, 1 / 2 windowed
    kStreetActivity = 0x5A6, // g_dwGameSettings._2_1_: street activity (3 by default)
    kDetailLevel = 0x5A7,    // g_dwGameSettings._3_1_: detail level
  };

  // `g_dwScreenResolution` (width = low word, height = high word); 0: none in the header (the engine keeps 640 x 480). The
  // options screen changes it (`ApplyDisplayModeIndex`).
  uint16_t screenWidth = 0, screenHeight = 0;
  uint32_t clipDistance = 150;
  uint8_t miscMeshFollow = 1, characterRender = 1;
  int32_t soundVolume = 0, cdVolume = 0, voiceVolume = 0;
  uint8_t audioDevice = 1, audioConfig = 1;
  int16_t fightDifficulty = 1;
  int16_t shootDifficulty = 1;
  uint8_t duelOrbit = 1;
  int16_t turnSensitivity = 20, pitchSpeed = 15;
  uint8_t pitchInvert = 0, pitchMode = 0;
  uint8_t videoMode = 0, windowMode = 0, streetActivity = 3, detailLevel = 2;

  // Key bindings, read by command family by `ApplyInputBindings` (0x45bff0): 0 adventure, 1 swim, 2 shoot, 3 fight; 14
  // actions each; index = family x 14 + action. Values are keyboard DirectInput codes, joystick buttons (0x30 + n) and
  // mouse buttons (0xC, 0xD, 0xE). Defaults are `InitializeSaveDefaults`' (`binding_defaults.cpp`).
  static constexpr size_t kBindingCount = 56;
  static constexpr size_t kActionsPerFamily = 14;
  std::array<uint32_t, kBindingCount> keyboardBindings{}, joystickBindings{}, mouseBindings{};
  GameSettings();

  // Scene stopwatch best times (`DAT_0090e454`, page `page` at `+ page * 0xB4`, 5 entries of 0x24 bytes: 32-byte character
  // name, then time in ms; a name whose first byte is zero is an empty entry). `InitializeSaveDefaults` zeroes the 4 x
  // 0xB4 bytes. Part of the `IAM\GAMES` header, so saved with the settings.
  static constexpr int kBestTimePages = 4, kBestTimeEntries = 5;
  static constexpr size_t kBestTimeSize = 0x24;
  struct BestTime {
    std::array<uint8_t, 32> name{};
    int32_t time = 0;
    bool empty() const { return name[0] == 0; }
  };
  std::array<std::array<BestTime, kBestTimeEntries>, kBestTimePages> bestTimes{};
  // `InsertSortedTagStat` (0x409370): inserts `name` / `time` at the page's first entry with a GREATER time (or empty), the
  // following ones shift down and the last drops; a page full of lower or equal times is unchanged. True if inserted.
  // Deviation: the original does not check `page` (it would write out of the array); a page outside 0 to 3 is refused.
  bool insertBestTime(int page, const std::array<uint8_t, 32>& name, int32_t time);

  // Raw header (0xDA8 bytes): undecoded fields are kept here.
  std::vector<uint8_t> header;

  // `LoadSaveGame`: checks signature and version, decodes the fields. A short header or another signature is refused.
  static Result<GameSettings> fromHeader(std::span<const uint8_t> bytes);
  // Decoded fields copied back into the raw header (to rewrite `IAM\GAMES`).
  std::vector<uint8_t> toHeader() const;
};

// Default bindings (`tools/gen_option_table.py` -> `binding_defaults.cpp`).
extern const uint32_t kDefaultKeyboardBindings[GameSettings::kBindingCount];
extern const uint32_t kDefaultMouseBindings[GameSettings::kBindingCount];
extern const uint32_t kDefaultJoystickBindings[GameSettings::kBindingCount];
// Deviation: the joystick defaults to the Dreamcast manual's controls instead of `kDefaultJoystickBindings` (buttons 0 .. 9
// in order). Used by fresh settings and by "Restore default settings" on the joystick page.
extern const uint32_t kDreamcastJoystickBindings[GameSettings::kBindingCount];

}  // namespace omikron::game

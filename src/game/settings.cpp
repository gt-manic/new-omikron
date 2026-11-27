#include "game/settings.h"

#include <cstring>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {
template <typename T>
T read(const std::vector<uint8_t>& h, size_t off) {
  T v{};
  std::memcpy(&v, h.data() + off, sizeof v);
  return v;
}
template <typename T>
void write(std::vector<uint8_t>& h, size_t off, T v) {
  std::memcpy(h.data() + off, &v, sizeof v);
}
}  // namespace

// The Dreamcast manual's controls on a modern gamepad: A, B, X, Y in the same places (buttons 0 .. 3: 0x30 .. 0x33),
// triggers L / R = buttons 10 / 11 (0x3A / 0x3B, see `kTriggerButtons`), d-pad and left stick on the axes (actions 0 .. 3,
// unchanged). Labels come from `IAM\Options`. 0: unbound (as on the keyboard). Actions the Dreamcast leaves unbound
// (shoot: crouch, look up / down, replaced by its analog stick) go to the remaining buttons; Back and Start stay free.
const uint32_t kDreamcastJoystickBindings[GameSettings::kBindingCount] = {
    // adventure: 4 action / use (A), 5 cancel / jump (B), 7 first-person view (X), 10 sidestep / turn around (L), 11 run (R), 13 Sneak (Y)
    0x0, 0x0, 0x4, 0x4, 0x30, 0x31, 0x0, 0x32, 0x0, 0x0, 0x3a, 0x3b, 0x0, 0x33,
    // swim: 4 action / use (A), 5 dive (B), 11 crawl (R)
    0x0, 0x0, 0x4, 0x4, 0x30, 0x31, 0x0, 0x0, 0x0, 0x0, 0x0, 0x3b, 0x0, 0x0,
    // shoot: 4 fire (X), 5 jump (B), 6 crouch (left stick click), 8 action / use (A), 9 look up (RB), 10 / 11 sidestep (L / R),
    // 12 look down (LB), 13 weapon (Y)
    0x0, 0x0, 0x4, 0x4, 0x32, 0x31, 0x38, 0x0, 0x30, 0x35, 0x3a, 0x3b, 0x34, 0x33,
    // fight: 2 / 3 jump / crouch (d-pad), 4 / 5 punch 1 / 2 (X / Y), 6 / 7 kick 1 / 2 (A / B), 10 / 11 sidestep (L / R)
    0x0, 0x0, 0x4, 0x4, 0x32, 0x33, 0x30, 0x31, 0x0, 0x0, 0x3a, 0x3b, 0x0, 0x0,
};

// Bindings part of `InitializeSaveDefaults` (0x41f4c0): keyboard and mouse tables are the executable's.
// Deviation: the joystick takes `kDreamcastJoystickBindings`.
GameSettings::GameSettings() {
  for (size_t i = 0; i < kBindingCount; ++i) {
    keyboardBindings[i] = kDefaultKeyboardBindings[i];
    mouseBindings[i] = kDefaultMouseBindings[i];
    joystickBindings[i] = kDreamcastJoystickBindings[i];
  }
}

// Checks the "OMK_SAVE" signature and version 0x10000 / 0x10001 (migrating 0x10000 forces the first two bytes of
// `g_dwGameSettings` to 0).
Result<GameSettings> GameSettings::fromHeader(std::span<const uint8_t> bytes) {
  ORIG_ADDR(0x00409200);  // LoadSaveGame
  if (bytes.size() < kHeaderSize) return fail("Settings: IAM\\GAMES header too short");
  if (std::memcmp(bytes.data(), "OMK_SAVE", 8) != 0) return fail("Settings: IAM\\GAMES lacks the OMK_SAVE signature");
  GameSettings s;
  s.header.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(kHeaderSize));
  const uint32_t version = read<uint32_t>(s.header, 8);
  if (version != 0x10000 && version != 0x10001) return fail("Settings: unknown IAM\\GAMES header version");
  s.screenWidth = read<uint16_t>(s.header, kResolution);
  s.screenHeight = read<uint16_t>(s.header, kResolution + 2);
  s.miscMeshFollow = s.header[kMiscMeshFollow];
  s.characterRender = s.header[kCharacterRender];
  s.clipDistance = read<uint32_t>(s.header, kClipDistance);
  s.soundVolume = read<int32_t>(s.header, kSoundVolume);
  s.cdVolume = read<int32_t>(s.header, kCdVolume);
  s.voiceVolume = read<int32_t>(s.header, kVoiceVolume);
  s.audioDevice = s.header[kAudioDevice];
  s.audioConfig = s.header[kAudioConfig];
  s.fightDifficulty = read<int16_t>(s.header, kFightDifficulty);
  s.shootDifficulty = read<int16_t>(s.header, kShootDifficulty);
  s.duelOrbit = s.header[kDuelOrbit];
  s.turnSensitivity = read<int16_t>(s.header, kTurnSensitivity);
  s.pitchSpeed = read<int16_t>(s.header, kPitchSpeed);
  s.pitchInvert = s.header[kPitchInvert];
  s.pitchMode = s.header[kPitchMode];
  s.videoMode = version == 0x10000 ? 0 : s.header[kVideoMode];
  s.windowMode = version == 0x10000 ? 0 : s.header[kWindowMode];
  s.streetActivity = s.header[kStreetActivity];
  s.detailLevel = s.header[kDetailLevel];
  for (size_t i = 0; i < kBindingCount; ++i) {
    s.keyboardBindings[i] = read<uint32_t>(s.header, kKeyboardBindings + 4 * i);
    s.mouseBindings[i] = read<uint32_t>(s.header, kMouseBindings + 4 * i);
    s.joystickBindings[i] = read<uint32_t>(s.header, kJoystickBindings + 4 * i);
  }
  for (int page = 0; page < kBestTimePages; ++page) {
    for (int i = 0; i < kBestTimeEntries; ++i) {
      const size_t at = kBestTimes + static_cast<size_t>(page) * kBestTimeEntries * kBestTimeSize + static_cast<size_t>(i) * kBestTimeSize;
      BestTime& entry = s.bestTimes[static_cast<size_t>(page)][static_cast<size_t>(i)];
      std::memcpy(entry.name.data(), s.header.data() + at, entry.name.size());
      entry.time = read<int32_t>(s.header, at + 0x20);
    }
  }
  return s;
}

// Header part of `SaveGamesDataBase`; the version written is the current one (0x10001).
std::vector<uint8_t> GameSettings::toHeader() const {
  ORIG_ADDR(0x004092a0);  // SaveGamesDataBase
  std::vector<uint8_t> h = header.empty() ? std::vector<uint8_t>(kHeaderSize, 0) : header;
  std::memcpy(h.data(), "OMK_SAVE", 8);        // `InitializeSaveDefaults` sets the signature
  write<uint32_t>(h, 8, 0x10001);              // and the current version (`LoadSaveGame` also upgrades a 0x10000 header)
  write<uint16_t>(h, kResolution, screenWidth);
  write<uint16_t>(h, kResolution + 2, screenHeight);
  h[kMiscMeshFollow] = miscMeshFollow;
  h[kCharacterRender] = characterRender;
  write<uint32_t>(h, kClipDistance, clipDistance);
  write<int32_t>(h, kSoundVolume, soundVolume);
  write<int32_t>(h, kCdVolume, cdVolume);
  write<int32_t>(h, kVoiceVolume, voiceVolume);
  h[kAudioDevice] = audioDevice;
  h[kAudioConfig] = audioConfig;
  write<int16_t>(h, kFightDifficulty, fightDifficulty);
  write<int16_t>(h, kShootDifficulty, shootDifficulty);
  h[kDuelOrbit] = duelOrbit;
  write<int16_t>(h, kTurnSensitivity, turnSensitivity);
  write<int16_t>(h, kPitchSpeed, pitchSpeed);
  h[kPitchInvert] = pitchInvert;
  h[kPitchMode] = pitchMode;
  h[kVideoMode] = videoMode;
  h[kWindowMode] = windowMode;
  h[kStreetActivity] = streetActivity;
  h[kDetailLevel] = detailLevel;
  for (size_t i = 0; i < kBindingCount; ++i) {
    write<uint32_t>(h, kKeyboardBindings + 4 * i, keyboardBindings[i]);
    write<uint32_t>(h, kMouseBindings + 4 * i, mouseBindings[i]);
    write<uint32_t>(h, kJoystickBindings + 4 * i, joystickBindings[i]);
  }
  for (int page = 0; page < kBestTimePages; ++page) {
    for (int i = 0; i < kBestTimeEntries; ++i) {
      const size_t at = kBestTimes + static_cast<size_t>(page) * kBestTimeEntries * kBestTimeSize + static_cast<size_t>(i) * kBestTimeSize;
      const BestTime& entry = bestTimes[static_cast<size_t>(page)][static_cast<size_t>(i)];
      std::memcpy(h.data() + at, entry.name.data(), entry.name.size());
      write<int32_t>(h, at + 0x20, entry.time);
    }
  }
  return h;
}

// `DAT_0090e454 + page * 0x2d` and `DAT_0090e4e4 + page * 0xb4` in the original are the same array (0xB4 bytes per page,
// the second is entry 4). Position = first entry that is empty or has a strictly greater time; entries from there to the
// second-to-last shift down (9 words each: name and time), then the name (8 words) is copied and the time written.
bool GameSettings::insertBestTime(int page, const std::array<uint8_t, 32>& name, int32_t time) {
  ORIG_ADDR(0x00409370);  // InsertSortedTagStat
  if (page < 0 || page >= kBestTimePages) return false;
  auto& entries = bestTimes[static_cast<size_t>(page)];
  int position = -1;
  for (int i = 0; i < kBestTimeEntries; ++i) {
    if (time < entries[static_cast<size_t>(i)].time || entries[static_cast<size_t>(i)].empty()) {
      position = i;
      break;
    }
  }
  if (position == -1) return false;
  for (int i = kBestTimeEntries - 1; i > position; --i) entries[static_cast<size_t>(i)] = entries[static_cast<size_t>(i - 1)];
  entries[static_cast<size_t>(position)].name = name;
  entries[static_cast<size_t>(position)].time = time;
  return true;
}

}  // namespace omikron::game

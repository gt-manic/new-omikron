#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/iam_state.h"
#include "formats/save_games.h"
#include "game/game_session.h"
#include "game/save_thumbnail.h"

using namespace omikron;
using namespace omikron::game;
using omikron::formats::kSaveFileSize;
using omikron::formats::kSaveHeaderSize;
using omikron::formats::kSaveSlotSize;

// Writing `IAM\GAMES` from the game. These tests NEVER touch a real game file: they work on copies in a temporary directory each
// one removes at the end. They read files the ORIGINAL wrote (the installation's and the oracle sessions' `IAM\GAMES`) and skip
// what is not available (OMIKRON_GAME_DIR, OMIKRON_ORACLE_TRACES).

namespace {

std::vector<uint8_t> readAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct TempDir {
  std::filesystem::path path;
  TempDir() {
    static std::atomic<int> counter{0};
    path = std::filesystem::temp_directory_path() / ("omikron_test_save_" + std::to_string(static_cast<long>(std::rand())) + "_" + std::to_string(counter++));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

struct RealSave {
  std::filesystem::path file;
  std::string label;
  int slot = -1;  // a slot whose load yields a player (-1: search for one)
};

// `IAM\GAMES` files written by the original game: the installation's (the user's game) and the oracle sessions'.
std::vector<RealSave> realSaves() {
  std::vector<RealSave> out;
  if (const char* gameDir = std::getenv("OMIKRON_GAME_DIR")) {
    const GameFiles files(gameDir);
    if (auto resolved = files.resolve("IAM/GAMES"); resolved.ok()) out.push_back({resolved.value(), "installation", -1});
  }
  if (const char* traces = std::getenv("OMIKRON_ORACLE_TRACES")) {
    const std::filesystem::path root(traces);
    for (const auto& [name, slot] : std::vector<std::pair<std::string, int>>{{"Session 2/GAMES", 1}, {"Session 4/GAMES", 1}, {"Session 5/GAMES", 14}, {"Session 1/IAM_GAMES_2026-10-02", 0}}) {
      if (std::filesystem::exists(root / name)) out.push_back({root / name, name, slot});
    }
  }
  return out;
}

std::span<const uint8_t> view(const std::vector<uint8_t>& v, size_t off, size_t n) { return std::span<const uint8_t>(v).subspan(off, n); }

constexpr float kStep = 0.15378937f;  // the saved position step: 1 / (0.0254 x 256) meter

// A float position and heading that `SaveScenarioState` maps back exactly to the `raw` integers (0.3 step away from the candidate:
// both truncation and rounding to nearest land on it).
formats::SavePose poseOfRaw(const formats::ScenarioState& state) {
  const auto toFloat = [](int32_t raw) { return (static_cast<float>(raw) + (raw < 0 ? -0.3f : 0.3f)) * kStep; };
  return {true, toFloat(state.positionRaw(0)), toFloat(state.positionRaw(1)), toFloat(state.positionRaw(2)), (static_cast<float>(state.angleRaw()) + 0.5f) * 0.087890625f};
}

}  // namespace

TEST_CASE("Save files: every slot written by the original is rebuilt identically by the write functions") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty()) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: real files skipped");
    return;
  }
  for (const RealSave& save : saves) {
    INFO(save.label);
    const std::vector<uint8_t> real = readAll(save.file);
    REQUIRE(real.size() == kSaveFileSize);
    const std::span<const uint8_t> header(real.data(), kSaveHeaderSize);
    // A new file (header + empty slots), then each slot rewritten: the original file, byte for byte.
    auto rebuilt = formats::makeNewSaveFile(header);
    REQUIRE(rebuilt.ok());
    int slots = 0, withPlayer = 0;
    for (int slot = 0; slot < formats::kSaveSlotCount; ++slot) {
      const size_t base = formats::saveSlotOffset(slot);
      if (real[base] == 0) continue;
      ++slots;
      const auto parsed = formats::parseSaveSlot(view(real, base, formats::kSaveSlotUsedSize));
      REQUIRE(parsed.ok());
      auto state = formats::ScenarioState::fromBuffer(parsed.value().state);
      REQUIRE_MESSAGE(state.ok(), "slot " << slot << ": " << (state.ok() ? "" : state.error()));
      // The state is reserialized by `SaveScenarioState`: area, linked scene, position (requantized from a float that maps back) and
      // heading do not change a byte.
      const formats::ScenarioState original = state.value();
      const bool hasPlayer = original.activePersoId() != -1;
      withPlayer += hasPlayer;
      const std::array<uint8_t, formats::kScenarioStateSize> serialized =
          state.value().serializeForSave(original.currentArea(), original.linkedScene(), hasPlayer ? poseOfRaw(original) : formats::SavePose{});
      CHECK_MESSAGE(std::memcmp(serialized.data(), original.bytes().data(), serialized.size()) == 0, "slot " << slot << ": the reserialized state differs");
      formats::SaveSlotImage image;
      std::copy(parsed.value().rawName.begin(), parsed.value().rawName.end(), image.name.begin());
      image.clockTime = parsed.value().clockTime;
      image.subHour = parsed.value().subHour;
      image.state = serialized;
      image.thumbnail = view(real, base + formats::kSaveThumbnailOffset, formats::kSaveThumbnailSize);
      REQUIRE(formats::writeSaveSlot(rebuilt.value(), slot, header, image).ok());
    }
    CHECK(slots > 0);
    CHECK(withPlayer > 0);
    CHECK_MESSAGE(rebuilt.value() == real, save.label << ": " << slots << " slots, the rebuilt file differs from the original");
  }
}

TEST_CASE("Save files: the settings header read then rewritten matches the file") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty()) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: real files skipped");
    return;
  }
  for (const RealSave& save : saves) {
    INFO(save.label);
    const std::vector<uint8_t> real = readAll(save.file);
    REQUIRE(real.size() == kSaveFileSize);
    auto settings = GameSettings::fromHeader(std::span<const uint8_t>(real.data(), kSaveHeaderSize));
    REQUIRE(settings.ok());
    const std::vector<uint8_t> header = settings.value().toHeader();
    CHECK(header == std::vector<uint8_t>(real.begin(), real.begin() + kSaveHeaderSize));
  }
}

namespace {

// A session on a COPY of a real file, with `IAM\GAMES` writing enabled.
struct Playing {
  TempDir dir;
  std::filesystem::path file;
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<GameSession> session;
  int slot = -1;
  bool ready = false;

  GameSession& g() { return *session; }
  void frames(int n) {
    for (int i = 0; i < n; ++i) session->frame(1.0f);
  }
};

// Loads the slot right away, then two frames: a player created by `InitializeScenario` (the state's active character), no error.
bool loadSlot(GameSession& g, int slot) {
  g.loadSaveNow(slot);
  for (int i = 0; i < 2; ++i) g.frame(1.0f);
  return g.persos().player() != nullptr && g.errors().empty() && g.world().scenario().activePersoId() != -1;
}

// `source`: the file to copy; `slot`: the slot to load (-1: the first one yielding a player).
void openCopy(Playing& p, const RealSave& source, bool writeBack = true) {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  REQUIRE(gameDir != nullptr);
  p.files = std::make_unique<GameFiles>(gameDir);
  p.file = p.dir.path / "GAMES";
  std::filesystem::copy_file(source.file, p.file, std::filesystem::copy_options::overwrite_existing);
  auto created = GameSession::create(*p.files);
  REQUIRE(created.ok());
  p.session = std::move(created.value());
  p.session->setSaveFile(p.file);
  p.session->enableSaveWriteBack(writeBack);
  p.session->start();
  const std::vector<int> candidates = source.slot >= 0 ? std::vector<int>{source.slot} : std::vector<int>{2, 1, 3, 4, 5, 0, 6, 7};
  for (int slot : candidates) {
    if (loadSlot(*p.session, slot)) {
      p.slot = slot;
      p.ready = true;
      break;
    }
  }
}

struct Snap {
  std::array<float, 3> position{};
  float yaw = 0;
  int state = 0;
  std::array<float, 3> camera{}, target{};
  uint64_t scenario = 0;
  bool operator==(const Snap& o) const = default;
};

// A frame's observable state: player, camera, scenario state EXCEPT the fields `SaveScenarioState` rewrites (quantized position and
// heading +0x2C..+0x3B, area and linked scene +0x586..+0x589).
Snap snapshot(GameSession& g) {
  Snap s;
  const Perso* player = g.persos().player();
  REQUIRE(player != nullptr);
  for (size_t i = 0; i < 3; ++i) s.position[i] = player->position[i];
  s.yaw = player->yaw;
  s.state = static_cast<int>(player->state);
  const CameraObject& cam = g.camera().current();
  for (size_t i = 0; i < 3; ++i) {
    s.camera[i] = cam.pivotTarget[i];
    s.target[i] = cam.aimTarget[i];
  }
  std::vector<uint8_t> bytes(g.world().scenario().bytes().begin(), g.world().scenario().bytes().end());
  REQUIRE(bytes.size() >= 0x58A);
  std::fill(bytes.begin() + 0x2C, bytes.begin() + 0x3C, uint8_t{0});
  std::fill(bytes.begin() + 0x586, bytes.begin() + 0x58A, uint8_t{0});
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : bytes) h = (h ^ b) * 0x100000001B3ull;
  s.scenario = h;
  return s;
}

}  // namespace

TEST_CASE("In-game save: the written slot reads back exactly, the rest of the file is unchanged") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  size_t tested = 0;
  for (const RealSave& source : saves) {
    INFO(source.label);
    Playing p;
    openCopy(p, source);
    if (!p.ready) {
      MESSAGE(source.label << ": no slot yields a player, skipped");
      continue;
    }
    ++tested;
    GameSession& g = p.g();
    p.frames(5);
    // A recognizable thumbnail: red grows with the column, green with the row.
    std::array<uint16_t, 0x3000> thumb{};
    for (int y = 0; y < 96; ++y) {
      for (int x = 0; x < 128; ++x) thumb[static_cast<size_t>(y * 128 + x)] = static_cast<uint16_t>(((x >> 2) << 10) | ((y / 3) << 5) | ((x + y) & 31));
    }
    g.captureSaveThumbnail(thumb);
    CHECK_FALSE(g.saveThumbnailPending());
    const std::vector<uint8_t> before = readAll(p.file);
    REQUIRE(before.size() == kSaveFileSize);
    const int target = 200;
    REQUIRE(before[formats::saveSlotOffset(target)] == 0);  // a free slot
    REQUIRE(g.saveCurrentGameToSlot(target));
    CHECK(g.errors().empty());
    const std::vector<uint8_t> after = readAll(p.file);
    REQUIRE(after.size() == kSaveFileSize);
    // Nothing but the header and the target slot changed.
    for (int slot = 0; slot < formats::kSaveSlotCount; ++slot) {
      if (slot == target) continue;
      const size_t base = formats::saveSlotOffset(slot);
      CHECK_MESSAGE(std::equal(before.begin() + static_cast<std::ptrdiff_t>(base), before.begin() + static_cast<std::ptrdiff_t>(base + kSaveSlotSize), after.begin() + static_cast<std::ptrdiff_t>(base)), "slot " << slot << " modified");
    }
    // The slot: the last saves' name, the game clock, the current scenario state, the thumbnail.
    const size_t base = formats::saveSlotOffset(target);
    const auto parsed = formats::parseSaveSlot(view(after, base, formats::kSaveSlotUsedSize));
    REQUIRE(parsed.ok());
    CHECK(parsed.value().rawName == g.saveHeaderDefaults());
    CHECK(parsed.value().clockTime == g.gameClockTime());
    CHECK(static_cast<int32_t>(parsed.value().subHour) == formats::gameTimeHourOffset(g.gameTimeMilliseconds(), 3600000));
    CHECK(std::memcmp(parsed.value().state.data(), g.world().scenario().bytes().data(), formats::kScenarioStateSize) == 0);
    for (size_t i = 0; i < thumb.size(); ++i) {
      const uint16_t pixel = static_cast<uint16_t>(after[base + formats::kSaveThumbnailOffset + 2 * i] | (after[base + formats::kSaveThumbnailOffset + 2 * i + 1] << 8));
      if (pixel != thumb[i]) {
        FAIL("thumbnail: pixel " << i);
        break;
      }
    }
    // The header holds the game settings (`g_abSaveGameData`).
    CHECK(std::vector<uint8_t>(after.begin(), after.begin() + kSaveHeaderSize) == g.settings().toHeader());
    // The written state holds the player pose, quantized like the original: read back with the same rule.
    auto state = formats::ScenarioState::fromBuffer(parsed.value().state);
    REQUIRE(state.ok());
    const Perso* player = g.persos().player();
    REQUIRE(player != nullptr);
    for (int axis = 0; axis < 3; ++axis) CHECK(state.value().positionRaw(axis) == formats::ScenarioState::quantizePosition(player->position[static_cast<size_t>(axis)]));
    CHECK(state.value().angleRaw() == formats::ScenarioState::quantizeAngle(player->yaw));
    CHECK(state.value().currentArea() == static_cast<int16_t>(g.slots().slot(g.slots().activeSlot).areaId));

    // The load menu reads the slot back: its name and thumbnail.
    CHECK(g.loadSlotThumbnail(target) != nullptr);
    CHECK(g.loadSlotThumbnail(target)->pixels.size() == 0x3000);
  }
  CHECK(tested > 0);
}

TEST_CASE("In-game save: another engine loads the saved game and gets the same state back") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  size_t tested = 0;
  for (const RealSave& source : saves) {
    INFO(source.label);
    Playing a;
    openCopy(a, source);
    if (!a.ready) continue;
    ++tested;
    a.frames(12);
    const int target = 201;
    REQUIRE(a.g().saveCurrentGameToSlot(target));
    const std::vector<uint8_t> saved(a.g().world().scenario().bytes().begin(), a.g().world().scenario().bytes().end());
    const Perso* playerA = a.g().persos().player();
    REQUIRE(playerA != nullptr);
    const std::array<float, 3> positionA = {playerA->position[0], playerA->position[1], playerA->position[2]};
    const uint32_t clockA = a.g().gameClockTime();
    const uint32_t msA = a.g().gameTimeMilliseconds();

    // A second engine on the written file (one more copy) loads the slot.
    Playing b;
    b.file = b.dir.path / "GAMES";
    std::filesystem::copy_file(a.file, b.file, std::filesystem::copy_options::overwrite_existing);
    b.files = std::make_unique<GameFiles>(std::getenv("OMIKRON_GAME_DIR"));
    auto created = GameSession::create(*b.files);
    REQUIRE(created.ok());
    b.session = std::move(created.value());
    b.session->setSaveFile(b.file);
    b.session->enableSaveWriteBack(true);
    b.session->start();
    REQUIRE(loadSlot(*b.session, target));
    CHECK(b.g().errors().empty());
    // Everything the save keeps: scenario state (variables, flags, object lists, active character, area, linked scene, quantized
    // position), the clock.
    CHECK(std::memcmp(b.g().world().scenario().bytes().data(), saved.data(), saved.size()) == 0);
    CHECK(b.g().gameClockTime() == clockA);
    CHECK(b.g().gameTimeMilliseconds() % 3600000 == msA % 3600000);
    // The player resumes at the saved position under the original's rule: `InitializeScenario` subtracts one inch (1.0) that
    // `SaveScenarioState` does not add back, and the save step is 0.154.
    const Perso* playerB = b.g().persos().player();
    REQUIRE(playerB != nullptr);
    for (size_t axis = 0; axis < 3; axis += 2) CHECK_MESSAGE(std::fabs(playerB->position[axis] - (positionA[axis] - 1.0f)) < 0.2f, "axis " << axis << ": " << playerB->position[axis] << " instead of " << positionA[axis] - 1.0f);
    CHECK(std::fabs(playerB->position[1] - positionA[1]) < 1.5f);  // height: physics grounds the player right after the load
    // Two engines resuming the same save replay the same frames: player, camera and scenario state frame by frame.
    Playing c;
    c.file = c.dir.path / "GAMES";
    std::filesystem::copy_file(a.file, c.file, std::filesystem::copy_options::overwrite_existing);
    c.files = std::make_unique<GameFiles>(std::getenv("OMIKRON_GAME_DIR"));
    auto createdC = GameSession::create(*c.files);
    REQUIRE(createdC.ok());
    c.session = std::move(createdC.value());
    c.session->setSaveFile(c.file);
    c.session->start();
    REQUIRE(loadSlot(*c.session, target));
    REQUIRE(snapshot(b.g()) == snapshot(c.g()));
    for (int frame = 0; frame < 40; ++frame) {
      b.frames(1);
      c.frames(1);
      if (!(snapshot(b.g()) == snapshot(c.g()))) {
        FAIL("frame " << frame << " after resume: two engines on the same save diverge");
        break;
      }
    }
    // And saving again gives the same save (except the position, shifted one inch by the load).
    REQUIRE(b.g().saveCurrentGameToSlot(202));
    const std::vector<uint8_t> second = readAll(b.file);
    const auto parsedSecond = formats::parseSaveSlot(view(second, formats::saveSlotOffset(202), formats::kSaveSlotUsedSize));
    REQUIRE(parsedSecond.ok());
    for (size_t i = 0; i < formats::kScenarioStateSize; ++i) {
      if (i >= 0x2C && i < 0x3C) continue;  // the pose
      if (parsedSecond.value().state[i] != saved[i]) {
        FAIL("the re-saved state differs at byte " << i << ": " << int(parsedSecond.value().state[i]) << " instead of " << int(saved[i]));
        break;
      }
    }
  }
  CHECK(tested > 0);
}

TEST_CASE("In-game save: saving does not change how the game continues") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  size_t tested = 0;
  for (const RealSave& source : saves) {
    INFO(source.label);
    Playing control, saving;
    openCopy(control, source);
    if (!control.ready) continue;
    openCopy(saving, source);
    REQUIRE(saving.ready);
    ++tested;
    control.frames(8);
    saving.frames(8);
    REQUIRE(snapshot(control.g()) == snapshot(saving.g()));  // the engine is deterministic: two identical games stay identical
    REQUIRE(saving.g().saveCurrentGameToSlot(210));
    for (int frame = 0; frame < 40; ++frame) {
      control.frames(1);
      saving.frames(1);
      if (!(snapshot(control.g()) == snapshot(saving.g()))) {
        FAIL("frame " << frame << " after the save: the game that saved differs from the other");
        break;
      }
    }
  }
  CHECK(tested > 0);
}

TEST_CASE("In-game save: with writing disabled the save stays in memory and the file is untouched") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  Playing p;
  openCopy(p, saves.front(), false);
  if (!p.ready) return;
  const std::vector<uint8_t> before = readAll(p.file);
  CHECK(p.g().saveCurrentGameToSlot(220));
  CHECK(readAll(p.file) == before);
}

TEST_CASE("Save name: the loaded slot's name, then the typed name copied over it with its null byte") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  Playing p;
  openCopy(p, saves.front(), false);
  if (!p.ready) return;
  const std::array<uint8_t, 32> loaded = p.g().saveHeaderDefaults();
  const std::vector<uint8_t> real = readAll(saves.front().file);
  CHECK(std::memcmp(loaded.data(), real.data() + formats::saveSlotOffset(p.slot), 32) == 0);  // the loaded slot's name, all 32 bytes
  CHECK(p.g().saveName() == std::string(reinterpret_cast<const char*>(loaded.data()), strnlen(reinterpret_cast<const char*>(loaded.data()), 32)));
}


TEST_CASE("Save screen 0x1E: keys write the free slot to IAM\\GAMES and stat 5 drops by one") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  size_t tested = 0;
  for (const RealSave& source : saves) {
    INFO(source.label);
    Playing p;
    openCopy(p, source);
    if (!p.ready) continue;
    ++tested;
    GameSession& g = p.g();
    uint32_t ms = 0;
    const auto step = [&] {
      ms += 1000 / 30 + 1;
      g.world().elapsedMs = ms;
      g.frame(1.0f);
    };
    const auto press = [&](uint32_t key) {
      g.characters().globals.polledInput = key;
      step();
      g.characters().globals.polledInput = 0;
      for (int i = 0; i < 12; ++i) step();
    };
    constexpr uint32_t kOk = 0x10;
    const std::vector<uint8_t> before = readAll(p.file);
    std::array<std::string, StartMenu::kSlotCount> names;
    for (int slot = 0; slot < formats::kSaveSlotCount; ++slot) {
      const size_t base = formats::saveSlotOffset(slot);
      names[static_cast<size_t>(slot)] = before[base] == 0 ? std::string() : std::string(reinterpret_cast<const char*>(before.data() + base), strnlen(reinterpret_cast<const char*>(before.data() + base), 32));
    }
    const int free = static_cast<int>(std::find(names.begin(), names.end(), std::string()) - names.begin());  // `FindFreeSaveSlot`
    REQUIRE(free < formats::kSaveSlotCount);
    g.tagCharacters().setCharacterStat(g.persos().activeSceneIndex, 5, 3);  // stat 5: the number of saves left
    const int stat = g.tagCharacters().getCharacterStat(g.persos().activeSceneIndex, 5).value();
    REQUIRE(stat == 3);
    // The save screen, opened by a script (argument -1: it costs one save), then the Save button, the free slot, the confirmation.
    REQUIRE(g.i2d().open(0x1E, -1));
    for (int i = 0; i < 20; ++i) step();
    press(kOk);
    for (int i = 0; i < 8; ++i) step();
    press(kOk);
    for (int i = 0; i < 8; ++i) step();
    press(kOk);
    CHECK(g.errors().empty());
    const std::vector<uint8_t> after = readAll(p.file);
    REQUIRE(after.size() == kSaveFileSize);
    // The lowest free slot is written: the last saves' name, the current state.
    const size_t base = formats::saveSlotOffset(free);
    REQUIRE_MESSAGE(after[base] != 0, "free slot " << free << " was not written");
    CHECK(std::memcmp(after.data() + base, g.saveHeaderDefaults().data(), 32) == 0);
    const auto parsed = formats::parseSaveSlot(view(after, base, formats::kSaveSlotUsedSize));
    REQUIRE(parsed.ok());
    CHECK(parsed.value().clockTime == g.gameClockTime());
    // The written state is the game's, with stat 5 already one lower (the cost is paid before writing).
    CHECK(std::memcmp(parsed.value().state.data(), g.world().scenario().bytes().data(), formats::kScenarioStateSize) == 0);
    CHECK(g.tagCharacters().getCharacterStat(g.persos().activeSceneIndex, 5).value() == stat - 1);
    // The other slots did not change.
    for (int slot = 0; slot < formats::kSaveSlotCount; ++slot) {
      if (slot == free) continue;
      const size_t other = formats::saveSlotOffset(slot);
      CHECK(std::equal(before.begin() + static_cast<std::ptrdiff_t>(other), before.begin() + static_cast<std::ptrdiff_t>(other + kSaveSlotSize), after.begin() + static_cast<std::ptrdiff_t>(other)));
    }
  }
  CHECK(tested > 0);
}

namespace {

// A session at the start menu (nothing loaded) on a copy of a real file, with writing enabled.
struct AtMenu {
  TempDir dir;
  std::filesystem::path file;
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<GameSession> session;
  uint32_t ms = 0;
  void step() {
    ms += 1000 / 30 + 1;
    session->world().elapsedMs = ms;
    session->frame(1.0f);
  }
  void press(uint32_t key) {
    session->characters().globals.polledInput = key;
    step();
    session->characters().globals.polledInput = 0;
    for (int i = 0; i < 12; ++i) step();
  }
  void idle(int n) {
    for (int i = 0; i < n; ++i) step();
  }
  // empty `source`: no file at all.
  bool open(const std::filesystem::path& source) {
    const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
    if (gameDir == nullptr) return false;
    files = std::make_unique<GameFiles>(gameDir);
    file = dir.path / "GAMES";
    if (!source.empty()) std::filesystem::copy_file(source, file, std::filesystem::copy_options::overwrite_existing);
    auto created = GameSession::create(*files);
    if (!created.ok()) return false;
    session = std::move(created.value());
    session->setSaveFile(file);
    session->enableSaveWriteBack(true);
    session->enableSettingsWriteBack(true);
    session->start();
    idle(40);
    return session->i2d().slotPresent(0x1D);
  }
};

constexpr uint32_t kUp = 0x4, kDown = 0x8, kOkKey = 0x10;

}  // namespace

TEST_CASE("Start menu: deleting a save clears its name in IAM\\GAMES and nothing else") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  AtMenu m;
  REQUIRE(m.open(saves.front().file));
  const std::vector<uint8_t> before = readAll(m.file);
  m.press(kDown);  // Load
  m.press(kOkKey);
  m.idle(8);
  m.press(kDown);  // the current name's first save
  m.idle(8);
  m.press(kOkKey);  // focus moves to the buttons
  m.idle(8);
  m.press(kDown);  // Load -> Delete
  m.press(kOkKey);
  m.press(kUp);  // Yes (focus is on No)
  m.press(kOkKey);
  CHECK(m.session->errors().empty());
  const std::vector<uint8_t> after = readAll(m.file);
  REQUIRE(after.size() == before.size());
  std::vector<size_t> changed;
  for (size_t i = 0; i < after.size(); ++i) {
    if (after[i] != before[i]) changed.push_back(i);
  }
  REQUIRE(changed.size() == 1);
  CHECK(changed[0] == formats::saveSlotOffset(0));  // slot 0: the first with that name
  CHECK(after[changed[0]] == 0);
}

TEST_CASE("Start menu: a new game with a taken name erases that name's saves and copies the name with its null byte") {
  const std::vector<RealSave> saves = realSaves();
  if (saves.empty() || std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR and OMIKRON_ORACLE_TRACES not set: in-game save skipped");
    return;
  }
  // The session 2 file: two saves named "Guillaume".
  const RealSave* two = nullptr;
  for (const RealSave& s : saves) {
    if (s.label == "Session 2/GAMES") two = &s;
  }
  if (two == nullptr) {
    MESSAGE("oracle session 2 not available: skipped");
    return;
  }
  AtMenu m;
  REQUIRE(m.open(two->file));
  const std::vector<uint8_t> before = readAll(m.file);
  m.press(kOkKey);  // New game
  for (char c : std::string("Guillaume")) {
    m.session->typeCharacter(c);
    m.press(0);
  }
  m.session->typeCharacter('\r');
  m.press(0);
  m.press(kOkKey);  // Create: the name exists
  m.press(kUp);     // Yes: overwrite
  m.press(kOkKey);
  CHECK(m.session->errors().empty());
  const std::vector<uint8_t> after = readAll(m.file);
  REQUIRE(after.size() == before.size());
  CHECK(after[formats::saveSlotOffset(0)] == 0);  // both "Guillaume" saves are cleared
  CHECK(after[formats::saveSlotOffset(1)] == 0);
  size_t changed = 0;
  for (size_t i = 0; i < after.size(); ++i) changed += after[i] != before[i];
  CHECK(changed == 2);  // only each one's validity byte
  CHECK(m.session->saveName() == "Guillaume");
  CHECK(m.session->saveHeaderDefaults()[9] == 0);  // the typed string, null byte included
}

TEST_CASE("Start menu: without IAM\\GAMES a new game creates it (WriteSaveGameData) with default settings") {
  if (std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR not set: skipped");
    return;
  }
  AtMenu m;
  REQUIRE(m.open({}));
  REQUIRE_FALSE(std::filesystem::exists(m.file));
  m.press(kOkKey);  // New game
  for (char c : std::string("Bob")) {
    m.session->typeCharacter(c);
    m.press(0);
  }
  m.session->typeCharacter('\r');
  m.press(0);
  m.press(kOkKey);  // Create
  CHECK(m.session->errors().empty());
  REQUIRE(std::filesystem::exists(m.file));
  const std::vector<uint8_t> file = readAll(m.file);
  REQUIRE(file.size() == kSaveFileSize);
  CHECK(std::vector<uint8_t>(file.begin(), file.begin() + kSaveHeaderSize) == m.session->settings().toHeader());
  CHECK(std::all_of(file.begin() + kSaveHeaderSize, file.end(), [](uint8_t b) { return b == 0; }));  // 256 empty slots
  CHECK(std::memcmp(file.data(), "OMK_SAVE", 8) == 0);
  CHECK(m.session->saveName() == "Bob");
}

TEST_CASE("Start menu: one typed character waits to be read (WM_CHAR, ConsumeCapturedKeyboardChar), ignored outside text entry") {
  if (std::getenv("OMIKRON_GAME_DIR") == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR not set: skipped");
    return;
  }
  AtMenu m;
  REQUIRE(m.open({}));
  CHECK_FALSE(m.session->capturingChars());
  m.session->typeCharacter('X');  // before the new game page: capture is off
  m.press(kOkKey);                // New game
  CHECK(m.session->capturingChars());
  m.session->typeCharacter('A');
  m.session->typeCharacter('B');  // same frame: replaces "A"
  m.press(0);
  m.session->typeCharacter('o');
  m.press(0);
  m.session->typeCharacter('\r');
  m.press(0);
  m.press(kOkKey);  // Create
  CHECK(m.session->errors().empty());
  CHECK(m.session->saveName() == "Bo");
}

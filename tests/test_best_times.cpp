#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/game_session.h"
#include "game/settings.h"
#include "game/ui_text.h"

using namespace omikron;
using namespace omikron::game;

// The best-times table (`DAT_0090e454` in the `IAM\GAMES` header) and tag opcode 0x8E (`InsertTagBestTimeAndShowScores` (0x405CD0)).

namespace {

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  std::istringstream in(s);
  while (std::getline(in, cur, sep)) out.push_back(cur);
  return out;
}

std::vector<uint8_t> fromHex(const std::string& hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  return out;
}

GameSettings::BestTime entryOf(const std::vector<uint8_t>& bytes, size_t at) {
  GameSettings::BestTime e;
  std::memcpy(e.name.data(), bytes.data() + at, 32);
  std::memcpy(&e.time, bytes.data() + at + 32, 4);
  return e;
}

std::array<uint8_t, 32> nameOf(const char* text) {
  std::array<uint8_t, 32> name{};
  std::memcpy(name.data(), text, std::strlen(text));
  return name;
}

}  // namespace

// tools/gen_best_times_golden.py: `InsertSortedTagStat` machine code run on 300 random pages (empty, full, ties);
// the port must give the same page byte for byte.
TEST_CASE("Best times: InsertSortedTagStat sorted insertion matches the original machine code") {
  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/best_times_golden.tsv");
  REQUIRE(in.good());
  std::string line;
  size_t cases = 0, inserted = 0, refused = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> f = split(line, '\t');
    REQUIRE(f.size() == 6);
    const int page = std::stoi(f[1]);
    const int32_t time = static_cast<int32_t>(std::stol(f[2]));
    const std::vector<uint8_t> name = fromHex(f[3]), before = fromHex(f[4]), after = fromHex(f[5]);
    REQUIRE(name.size() == 32);
    REQUIRE(before.size() == 5 * GameSettings::kBestTimeSize);
    REQUIRE(after.size() == before.size());
    GameSettings s;
    for (size_t i = 0; i < 5; ++i) s.bestTimes[static_cast<size_t>(page)][i] = entryOf(before, i * GameSettings::kBestTimeSize);
    std::array<uint8_t, 32> key{};
    std::memcpy(key.data(), name.data(), 32);
    const bool did = s.insertBestTime(page, key, time);
    for (size_t i = 0; i < 5; ++i) {
      const GameSettings::BestTime want = entryOf(after, i * GameSettings::kBestTimeSize);
      const GameSettings::BestTime& got = s.bestTimes[static_cast<size_t>(page)][i];
      CHECK_MESSAGE((got.name == want.name && got.time == want.time), "case " << f[0] << " entry " << i);
    }
    CHECK_MESSAGE(did == (before != after), "case " << f[0]);
    did ? ++inserted : ++refused;
    ++cases;
  }
  CHECK(cases == 300);
  CHECK(inserted > 100);  // the data covers both cases: insertion and a page full of better times
  CHECK(refused > 10);
}

TEST_CASE("Best times: sorting, ties, full page and out-of-range page") {
  GameSettings s;
  CHECK(s.insertBestTime(1, nameOf("B"), 2000));
  CHECK(s.insertBestTime(1, nameOf("A"), 1000));
  CHECK(s.insertBestTime(1, nameOf("C"), 2000));  // tie: after the first entry with the same time
  CHECK(s.insertBestTime(1, nameOf("D"), 3000));
  CHECK(s.insertBestTime(1, nameOf("E"), 4000));
  const auto names = [&] {
    std::string out;
    for (const auto& e : s.bestTimes[1]) out += e.empty() ? '-' : static_cast<char>(e.name[0]);
    return out;
  };
  CHECK(names() == "ABCDE");
  CHECK_FALSE(s.insertBestTime(1, nameOf("F"), 4000));  // not faster than the last one: nothing
  CHECK(s.insertBestTime(1, nameOf("G"), 1500));        // the last entry drops out
  CHECK(names() == "AGBCD");
  CHECK_FALSE(s.insertBestTime(4, nameOf("H"), 1));     // Deviation: the original has no bounds check; the page is refused here
  CHECK_FALSE(s.insertBestTime(-1, nameOf("H"), 1));
  CHECK(s.bestTimes[0][0].empty());
}

TEST_CASE("Best times: stored in the IAM\\GAMES header at offset 0x2D4") {
  GameSettings s;
  s.insertBestTime(2, nameOf("KAY'L"), 61234);
  s.insertBestTime(2, nameOf("AHRIMAN"), 55000);
  const std::vector<uint8_t> header = s.toHeader();
  const size_t page2 = 0x2D4 + 2 * 0xB4;
  CHECK(std::memcmp(header.data() + page2, "AHRIMAN", 8) == 0);
  int32_t time;
  std::memcpy(&time, header.data() + page2 + 0x20, 4);
  CHECK(time == 55000);
  CHECK(std::memcmp(header.data() + page2 + 0x24, "KAY'L", 6) == 0);
  auto back = GameSettings::fromHeader(header);
  REQUIRE(back.ok());
  CHECK(back.value().bestTimes[2][1].time == 61234);
  CHECK(back.value().bestTimes[2][0].time == 55000);
  CHECK(back.value().toHeader() == header);
  CHECK(header[0x2D4] == 0);  // the other pages stay empty
}

namespace {

// A session on the real data with a player (a slot of the installation's save); not ready if the game or a playable slot is missing.
struct Played {
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<GameSession> session;
  bool ready = false;
  Played() {
    const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
    if (!gameDir) return;
    files = std::make_unique<GameFiles>(gameDir);
    for (int slot : {2, 1, 3, 4, 5, 0, 6, 7}) {
      auto created = GameSession::create(*files);
      if (!created.ok()) return;
      session = std::move(created.value());
      session->start();
      session->loadSaveNow(slot);
      for (int i = 0; i < 2; ++i) session->frame(1.0f);
      if (session->persos().player() != nullptr && session->errors().empty() && session->world().scenario().activePersoId() != -1) {
        ready = true;
        return;
      }
    }
  }
  // Opcode 0x8E (character, variable, page) run by the session VM, as a script does.
  vm::TagStatus run(int16_t character, int16_t variable, int16_t page) {
    std::vector<uint8_t> code = {0x8E};
    for (int16_t v : {character, variable, page}) {
      code.push_back(static_cast<uint8_t>(v & 0xFF));
      code.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    code.push_back(0x03);
    vm::TagVm& machine = session->vm();
    vm::TagContext* ctx = machine.createContext(0, code, 0);
    REQUIRE(ctx != nullptr);
    ctx->state = vm::kTagStateRunning;
    ctx->cursor = 0;
    ctx->mode = 2;
    ctx->locals = std::array<int16_t, 4>{0, 0, 0, 0};
    machine.activeScriptDepth = 1;
    const auto stepped = machine.step(*ctx, vm::TagPass::Execute);
    REQUIRE(stepped.ok());
    return stepped.value();
  }
};

}  // namespace

// Follows the decompilation (no trace runs the opcode). The game's 6 call sites (area 59): character 340 (outside 0-99: the active
// character's record), variables 344 to 346, pages 0 to 3.
TEST_CASE("Best times: 0x8E inserts the time under the active character's name and opens the screen on the page") {
  Played p;
  if (!p.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable slot: game data test skipped");
    return;
  }
  GameSession& g = *p.session;
  const auto record = g.persos().ficheBytes(-1);
  REQUIRE(record.size() >= 8 + 32);
  std::array<uint8_t, 32> name{};
  std::memcpy(name.data(), record.data() + 8, 32);
  g.settings().bestTimes = {};  // the installation header holds the user's real scores
  REQUIRE(g.world().scenario().setScenarioVariable(345, 91230));
  REQUIRE(g.world().scenario().setScenarioVariable(344, 40000));

  SUBCASE("page 0 opens the interactive screen and keeps the player paused") {
    CHECK(p.run(340, 345, 0) != vm::TagStatus::NotPorted);
    CHECK(g.errors().empty());
    CHECK(g.settings().bestTimes[0][0].time == 91230);
    CHECK(g.settings().bestTimes[0][0].name == name);
    CHECK(g.settings().bestTimes[2][0].empty());
    CHECK(g.i2d().modelled());
    CHECK(g.i2d().activeMode() == 0);
    CHECK(g.persos().player()->state == PersoState::ScriptPause);
    CHECK(g.world().unsupported().count(0x8E) == 0);
  }
  SUBCASE("page 2 only displays and the game resumes at once") {
    p.run(340, 345, 2);
    CHECK(g.settings().bestTimes[2][0].time == 91230);
    // the caption is line 0 of the screen's text table (`IAM\\HScore`); the third `LoadI2DBitmap` argument is -1, not 0
    const auto bytes = p.files->read("IAM/HScore");
    REQUIRE(bytes.ok());
    const ui::TextObject object{bytes.value()};
    CHECK_FALSE(ui::textLineByIndex(&object, 0, -1).empty());
    CHECK(g.i2d().message() == ui::textLineByIndex(&object, 0, -1));
    CHECK(g.i2d().modelled());
    CHECK(g.i2d().activeMode() == 2);
    CHECK(g.persos().player()->state != PersoState::ScriptPause);
  }
  SUBCASE("a faster time goes first and character -1 is the active player") {
    p.run(340, 345, 3);
    g.i2d().update(0);
    p.run(-1, 344, 3);
    CHECK(g.settings().bestTimes[3][0].time == 40000);
    CHECK(g.settings().bestTimes[3][0].name == name);
    CHECK(g.settings().bestTimes[3][1].time == 91230);
  }
  SUBCASE("an out-of-range variable logs an error and inserts nothing") {
    p.run(340, 0x3FFF, 0);
    CHECK_FALSE(g.errors().empty());
    CHECK(g.settings().bestTimes[0][0].empty());
  }
}

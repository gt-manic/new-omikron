#include <doctest/doctest.h>

#include <cstdlib>
#include <memory>

#include "core/game_files.h"
#include "formats/iam_objects.h"
#include "game/game_session.h"

using namespace omikron;
using namespace omikron::game;

// Opcode 0x5C (`DisplayTagMessage`) on game data: the object's `IAM\OBJECT` text is shown by `DisplayTextMessage`, laid out by
// `FormatTextString`.
TEST_CASE("DisplayTagMessage: an object's text shows at the bottom of the screen") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/OBJECT");
  REQUIRE(bytes.ok());
  const auto catalog = formats::parseObjectCatalog(bytes.value());
  REQUIRE(catalog.ok());

  int id = -1;
  for (const auto& r : catalog.value()) {
    if (r.type != 0x10 && r.type != 0xFFFF && r.longDescriptionRaw.size() > 30) {
      id = r.id;
      break;
    }
  }
  REQUIRE(id >= 0);
  const formats::ObjectRecord& record = catalog.value()[static_cast<size_t>(id)];

  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& g = *created.value();
  g.start();

  const int32_t args[] = {id};
  g.displayTagMessage(args);
  REQUIRE(g.message().active());
  CHECK(g.message().text() == record.longDescriptionRaw);  // the player is not in shoot mode: no "{C}"
  CHECK(g.messageJingle() == record.name + ".ADP");
  CHECK(g.messageImage().empty());
  CHECK(g.message().y() > 0);  // below the top of the screen: its laid-out height is subtracted

  SUBCASE("id -1 does nothing") {
    auto other = GameSession::create(files);
    REQUIRE(other.ok());
    GameSession& h = *other.value();
    h.start();
    const int32_t none[] = {-1};
    h.displayTagMessage(none);
    CHECK_FALSE(h.message().active());
  }
}

// Deviation: "Subtitles" option. Only a message whose `VOICEOFF\<name>.ADP` exists and is not a jingle is voiced, hence hidden
// without subtitles; the others (most, and `ZVOT...` / `ZVOP...` replaced by `JINGOFF3`) stay text. Hidden, it expires as if drawn.
TEST_CASE("DisplayTagMessage: only a message voiced by VOICEOFF is a subtitle") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto bytes = files.read("IAM/OBJECT");
  REQUIRE(bytes.ok());
  const auto catalog = formats::parseObjectCatalog(bytes.value());
  REQUIRE(catalog.ok());
  int voiced = -1, silent = -1, jingle = -1;
  for (const auto& r : catalog.value()) {
    if (r.type == 0x10 || r.type == 0xFFFF || r.longDescriptionRaw.empty() || r.name.size() < 1) continue;
    const bool hasFile = files.resolve("VOICEOFF/" + r.name + ".ADP").ok();
    const bool zvotp = r.name.rfind("ZVOT", 0) == 0 || r.name.rfind("ZVOP", 0) == 0;
    if (hasFile && !zvotp && r.name.rfind("JINGOFF", 0) != 0 && voiced < 0) voiced = r.id;
    if (!hasFile && !zvotp && silent < 0) silent = r.id;
    if (zvotp && jingle < 0) jingle = r.id;
  }
  REQUIRE(voiced >= 0);
  REQUIRE(silent >= 0);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& g = *created.value();
  g.start();
  const int32_t a[] = {voiced};
  g.displayTagMessage(a);
  CHECK(g.messageVoiced());
  const int32_t b[] = {silent};
  g.displayTagMessage(b);
  CHECK_FALSE(g.messageVoiced());
  if (jingle >= 0) {
    const int32_t c[] = {jingle};
    g.displayTagMessage(c);
    CHECK(g.messageJingle() == "JINGOFF3.ADP");
    CHECK_FALSE(g.messageVoiced());
  }

  TextMessage m;  // hidden: nothing is drawn, same expiry
  TextLayoutHost host;
  host.screen.width = 640;
  host.screen.height = 480;
  m.show("Hello", 1000, host);
  CHECK_FALSE(m.frame(1000, false, host, false));
  CHECK(m.active());
  CHECK_FALSE(m.frame(1000 + 2000, false, host, false));
  CHECK_FALSE(m.active());
}

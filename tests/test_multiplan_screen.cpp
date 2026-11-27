#include <doctest/doctest.h>

#include <cstdlib>
#include <vector>

#include "core/game_files.h"
#include "game/game_session.h"
#include "game/i2d.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kUp = 0x4, kDown = 0x8, kOk = 0x10, kBack = 0x20, kClose = 0x2000;
constexpr uint32_t kMainPage = 0x004e5930, kExaminePage = 0x004e5998, kDeletePage = 0x004e5a00;

// Multiplan screen (`game/multiplan_screen`), checked against the decompilation. List commands are the original ones, reduced to
// what the screen reads: inventory (list 0) and chest (list 1) are object sequences (id, type, movable?);
// `MoveObjectBetweenLists` follows kinds 6 to 10 of `ExecuteScenarOpcode`.
struct Chest {
  CharacterGlobals globals;
  struct Item {
    int id;
    int type;
    bool movable;
  };
  struct TestHost : I2dScreens::Host {
    std::vector<Item> inventory{{20, 15, true}, {21, 1, true}, {22, 2, false}};
    std::vector<Item> chest{{30, 15, true}, {31, 15, false}};
    int capacity1 = 256;
    int current = 1;
    std::vector<int> contexts, loaded, zones, messages;
    std::vector<std::pair<int, int>> moves;  // (index, kind)
    int cleared = 0;
    std::vector<Item>& list() { return current == 0 ? inventory : chest; }
    void setObjectListContext(int l) override {
      current = l;
      contexts.push_back(l);
    }
    Reply objectListCount() override { return {static_cast<int>(list().size()), 0}; }
    Reply loadActiveObjectRecord(int index) override {
      loaded.push_back(index);
      return {0, 0};
    }
    Reply moveObjectBetweenLists(int index, int kind) override {
      if (kind >= 6 && kind <= 8) moves.emplace_back(index, kind);  // kinds 9 and 10 are the row drawing queries
      if (index < 0 || index >= static_cast<int>(list().size())) return {0, kind};
      Item it = list()[static_cast<size_t>(index)];
      switch (kind) {
        case 6:
          if (!it.movable) return {0, 2};
          chest.erase(chest.begin() + index);
          return {0, 1};
        case 7:
          if (it.type == 1 || static_cast<int>(chest.size()) >= capacity1) return {0, 2};
          chest.insert(chest.begin(), it);
          inventory.erase(inventory.begin() + index);
          return {0, 1};
        case 8:
          if (inventory.size() >= 18) return {0, 2};
          inventory.insert(inventory.begin(), it);
          chest.erase(chest.begin() + index);
          return {0, 1};
        case 9: return {0, it.type != 1 ? 1 : 2};
        case 10: return {0, it.movable ? 1 : 2};
        default: return {0, kind};
      }
    }
    void addZoneToScene(int zone, int /*slot*/) override { zones.push_back(zone); }
    void message(int line) override { messages.push_back(line); }
    void clearActiveObjectSlot() override { ++cleared; }
    std::vector<int32_t> sounds;  // `PlaySoundByIndex` / `PlayObjectEventSound`
    void playUiSound(int32_t id) override { sounds.push_back(id); }
  } host;
  I2dScreens ui{globals, host};
  uint32_t now = 100000;

  Chest() {
    globals.gamePauseState = 2;
    globals.scriptStateValue = -1;
  }
  void frame(uint32_t polled) {
    globals.polledInput = polled;
    ui.pollInput();
    now += 33;
    ui.update(now);
  }
  void press(uint32_t key, int times = 1) {
    for (int i = 0; i < times; ++i) {
      frame(key);
      frame(0);
    }
  }
  void open() {
    REQUIRE(ui.open(0x02));
    frame(0);
  }
};

}  // namespace

TEST_CASE("Multiplan: opening shows the inventory (list 0) with focus on the buttons") {
  Chest c;
  c.open();
  CHECK(c.ui.modelled());
  CHECK(c.globals.inputButtonMask == 0x203f);
  CHECK(c.ui.activeClassAddress() == kMainPage);
  CHECK(c.ui.multiplan().list() == 0);
  CHECK(c.ui.multiplan().total() == 3);
  REQUIRE_FALSE(c.host.contexts.empty());
  CHECK(c.host.contexts.front() == 0);
  CHECK_FALSE(c.ui.open(0x02) == false);  // already loaded: nothing more
}

TEST_CASE("Multiplan: up/down change button and the shown list follows (inventory, chest, chest, chest)") {
  Chest c;
  c.open();
  c.press(kDown);
  CHECK(c.ui.multiplan().list() == 1);
  CHECK(c.ui.multiplan().total() == 2);
  c.press(kDown);
  CHECK(c.ui.multiplan().list() == 1);
  c.press(kDown);
  CHECK(c.ui.multiplan().list() == 1);
  c.press(kDown);  // the widget wraps: back to button 0
  CHECK(c.ui.multiplan().list() == 0);
  CHECK(c.ui.multiplan().total() == 3);
  // the inventory list grays type-1 objects (flag 0x10000), the chest list grays nothing
  const auto gray = [&](int row) { return (c.ui.ui().element(c.ui.ui().widget(c.ui.ui().widgetAt(0x004e5670)).elements[static_cast<size_t>(row)]).f34 & 0x02000000) != 0; };
  CHECK(gray(1));
  c.press(kDown);
  CHECK_FALSE(gray(1));
  c.press(kUp);
  CHECK(gray(1));
  c.press(kUp);    // and upwards: the last button
  CHECK(c.ui.multiplan().list() == 1);
}

TEST_CASE("Multiplan: button 0 gives the inventory list, sends an object to the chest, message 8") {
  Chest c;
  c.open();
  c.press(kOk);  // button 0: focus moves to the list
  CHECK(c.ui.activeClassAddress() == kMainPage);
  c.press(kOk);  // row 0: object 20 goes to the chest (kind 7)
  REQUIRE_FALSE(c.host.moves.empty());
  CHECK(c.host.moves.back() == std::make_pair(0, 7));
  CHECK(c.host.chest.size() == 3);
  CHECK(c.host.chest.front().id == 20);
  CHECK(c.host.inventory.size() == 2);
  CHECK(c.host.messages.back() == 8);
  CHECK(c.ui.multiplan().total() == 2);
}

TEST_CASE("Multiplan: type-1 object or full chest refuses the store, message 7") {
  Chest c;
  c.open();
  c.press(kOk);
  c.press(kDown);  // row 1: object 21, type 1
  c.press(kOk);
  CHECK(c.host.moves.back() == std::make_pair(1, 7));
  CHECK(c.host.inventory.size() == 3);
  CHECK(c.host.messages.back() == 7);
  c.host.capacity1 = 2;  // chest full
  c.press(kUp);
  c.press(kOk);
  CHECK(c.host.inventory.size() == 3);
  CHECK(c.host.messages.back() == 7);
}

TEST_CASE("Multiplan: button 1 returns a chest object to the inventory, message 8; full inventory, message 6") {
  Chest c;
  c.open();
  c.press(kDown);   // button 1: chest
  c.press(kOk);     // focus to the list
  c.press(kOk);     // row 0: object 30 comes back (kind 8)
  CHECK(c.host.moves.back() == std::make_pair(0, 8));
  CHECK(c.host.inventory.size() == 4);
  CHECK(c.host.inventory.front().id == 30);
  CHECK(c.host.chest.size() == 1);
  CHECK(c.host.messages.back() == 8);
  c.host.inventory.resize(18, Chest::Item{99, 15, true});
  c.press(kOk);
  CHECK(c.host.chest.size() == 1);
  CHECK(c.host.messages.back() == 6);
}

TEST_CASE("Multiplan: emptying the list returns focus to the buttons") {
  Chest c;
  c.host.chest = {{30, 15, true}};
  c.open();
  c.press(kDown);
  c.press(kOk);
  c.press(kOk);  // the only row goes back to the inventory: the list is empty
  CHECK(c.ui.multiplan().total() == 0);
  CHECK(c.ui.ui().cls(c.ui.ui().classAt(kMainPage)).current == 0);  // focus is back on the buttons
  c.press(kRight);  // focus on the buttons: right does not move it to an empty list
  c.press(kOk);     // validating button 1 on an empty list does not focus the list
  CHECK(c.host.moves.size() == 1);
}

TEST_CASE("Multiplan: left/right move focus between buttons and list") {
  Chest c;
  c.open();
  c.press(kRight);  // the list (not empty)
  c.press(kDown);   // inventory row 1
  c.press(kLeft);   // back to the buttons
  c.press(kOk);     // button 0: focus moves to the list
  c.press(kOk);     // row 0 (the list was redrawn from the first row)
  CHECK(c.host.moves.back() == std::make_pair(0, 7));
}

TEST_CASE("Multiplan: examining a row opens the examine page, loads the object, freezes 500 ms, then returns") {
  Chest c;
  c.open();
  c.press(kDown, 2);  // button 2: examine
  c.press(kOk);       // focus to the list
  c.press(kDown);     // chest row 1
  c.host.loaded.clear();
  c.frame(kOk);
  CHECK(c.ui.activeClassAddress() == kExaminePage);
  REQUIRE_FALSE(c.host.loaded.empty());
  CHECK(c.host.loaded.back() == 1);
  CHECK(c.host.zones.back() == 4);
  c.frame(0);  // first handler call: key mask drops, 500 ms freeze
  CHECK(c.globals.inputButtonMask == 0);
  CHECK(c.ui.frozen());
  int frames = 0;
  while (c.ui.frozen() && frames < 100) {
    c.frame(frames < 15 ? kBack : 0);  // back key is lost during the freeze (the last pass lifts it and handles keys)
    ++frames;
  }
  CHECK(frames == 16);  // 500 ms at 33 ms per frame
  CHECK(c.ui.activeClassAddress() == kExaminePage);
  c.press(kBack);
  CHECK(c.ui.activeClassAddress() == kMainPage);
  CHECK(c.globals.inputButtonMask == 0x203f);
}

// `ShowScenarObjectPreview` sets instance flag 0x2000 (`SetInstanceRenderFlags(instance, 0x20002000, 1)`), read by
// `PlayObjectEventSound`: up/down scroll the object text without the move sound; `HideScenarObjectPreview` clears it before the
// back key sound, which plays.
TEST_CASE("Multiplan: examine page scrolling is silent, back is not") {
  Chest c;
  c.open();
  c.host.sounds.clear();
  c.press(kDown);  // a move on the main page: move sound
  CHECK(c.host.sounds.size() == 1);
  c.press(kDown);
  c.press(kOk);
  c.frame(kOk);  // examine page
  REQUIRE(c.ui.activeClassAddress() == kExaminePage);
  for (int i = 0; i < 20; ++i) c.frame(0);  // 500 ms freeze
  c.host.sounds.clear();
  for (int i = 0; i < 10; ++i) c.frame(i < 5 ? kDown : kUp);  // key mask is 0: a held key counts every frame
  CHECK(c.host.sounds.empty());
  c.frame(kBack);
  CHECK(c.ui.activeClassAddress() == kMainPage);
  CHECK(c.host.sounds.size() == 1);  // back key sound
  c.frame(0);
  c.host.sounds.clear();
  c.press(kDown);
  CHECK(c.host.sounds.size() == 1);
}

TEST_CASE("Multiplan: delete asks for confirmation, Yes deletes, an unmovable object is refused (message 4)") {
  Chest c;
  c.open();
  c.press(kDown, 3);  // button 3: delete
  c.press(kOk);
  c.press(kOk);       // row 0: object 30
  CHECK(c.ui.activeClassAddress() == kDeletePage);
  c.press(kOk);       // Yes (initial focus)
  CHECK(c.host.moves.back() == std::make_pair(0, 6));
  CHECK(c.host.chest.size() == 1);
  CHECK(c.ui.activeClassAddress() == kMainPage);
  c.press(kOk);       // focus stayed on the list: row 0 is now object 31, unmovable: confirmation
  c.press(kOk);       // Yes: refused
  CHECK(c.host.moves.back() == std::make_pair(0, 6));
  CHECK(c.host.chest.size() == 1);
  CHECK(c.host.messages.back() == 4);
  CHECK(c.ui.activeClassAddress() == kMainPage);
}

TEST_CASE("Multiplan: No and the back key return to the main page without deleting") {
  for (const bool useBack : {false, true}) {
    Chest c;
    c.open();
    c.press(kDown, 3);
    c.press(kOk);
    c.press(kOk);
    REQUIRE(c.ui.activeClassAddress() == kDeletePage);
    if (useBack) {
      c.press(kBack);
    } else {
      c.press(kRight);  // No
      c.press(kOk);
    }
    CHECK(c.ui.activeClassAddress() == kMainPage);
    CHECK(c.host.chest.size() == 2);
    CHECK(c.host.moves.empty());
  }
}

TEST_CASE("Multiplan: close key closes the screen, resumes the game and clears the active object") {
  Chest c;
  c.open();
  c.frame(kClose);
  CHECK_FALSE(c.ui.modelled());
  CHECK(c.host.cleared == 1);
  CHECK(c.ui.lastClosing().screen == 0x02);
  CHECK(c.ui.lastClosing().state == -1);  // closed without a choice
  CHECK(c.globals.inputButtonMask == 0);
}

TEST_CASE("Multiplan: rows are grayed from kind 9 (store) and kind 10 (move) statuses") {
  Chest c;
  c.open();
  // Inventory: object 21 is type 1 (cannot be stored); chest, delete button: object 31 cannot move.
  const auto grayed = [&](int row) { return (c.ui.ui().element(c.ui.ui().widget(c.ui.ui().widgetAt(0x004e5670)).elements[static_cast<size_t>(row)]).f34 & 0x02000000) != 0; };
  CHECK_FALSE(grayed(0));
  CHECK(grayed(1));
  CHECK_FALSE(grayed(2));
  c.press(kDown, 3);
  CHECK_FALSE(grayed(0));
  CHECK(grayed(1));
}

// `MoveObjectBetweenLists` kinds 6 to 10 on real `IAM\OBJECT` objects (real session, no replay): a type-1 object cannot be
// stored, an object without flag 2 cannot move or be deleted.
TEST_CASE("Multiplan: MoveObjectBetweenLists command in a real session (kinds 6 to 10)") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (gameDir == nullptr) {
    MESSAGE("OMIKRON_GAME_DIR not set: real command skipped");
    return;
  }
  const omikron::GameFiles files(gameDir);
  auto session = GameSession::create(files);
  REQUIRE(session.ok());
  GameSession& g = *session.value();
  ObjectLists& lists = g.world().objectLists();
  // Three objects: A of type 1, B movable of another type, C of another type without flag 2.
  int a = -1, b = -1, c = -1;
  for (int id = 0; id < 1002 && (a < 0 || b < 0 || c < 0); ++id) {
    const ObjectLists::Header* h = lists.catalog ? lists.catalog(id) : nullptr;
    if (h == nullptr) continue;
    if (h->type == 1 && a < 0) a = id;
    else if (h->type != 1 && h->type != 0xC && h->type != 0xD && (h->flags & 2) != 0 && b < 0) b = id;
    else if (h->type != 1 && h->type != 0xC && h->type != 0xD && (h->flags & 2) == 0 && c < 0) c = id;
  }
  REQUIRE(a >= 0);
  REQUIRE(b >= 0);
  REQUIRE(c >= 0);
  for (size_t i = 0; i < 18; ++i) g.world().scenario().setObjectSlot(0, i, -1);
  for (size_t i = 0; i < 256; ++i) g.world().scenario().setObjectSlot(1, i, -1);
  lists.recount(0, 18);
  lists.recount(1, 256);
  REQUIRE(lists.insert(0, a));
  REQUIRE(lists.insert(0, b));
  REQUIRE(lists.insert(0, c));  // inventory: [c, b, a]
  I2dScreens& ui = g.i2d();
  uint32_t now = 100000;
  const auto frame = [&](uint32_t polled) {
    g.characters().globals.polledInput = polled;
    ui.pollInput();
    now += 33;
    ui.update(now);
  };
  const auto press = [&](uint32_t key) {
    frame(key);
    frame(0);
  };
  REQUIRE(ui.open(0x02));
  frame(0);
  // Inventory [c, b, a]: only `a` (type 1, kind 9 -> status 2) is grayed; delete grays what cannot move (kind 10): chest `c`,
  // below.
  const auto grayed = [&](int row) {
    ui::System& u = ui.ui();
    return (u.element(u.widget(u.widgetAt(0x004e5670)).elements[static_cast<size_t>(row)]).f34 & 0x02000000) != 0;
  };
  CHECK_FALSE(grayed(0));
  CHECK_FALSE(grayed(1));
  CHECK(grayed(2));
  press(kOk);   // button 0: focus to the inventory list [c, b, a]
  press(kDown);
  press(kDown); // row 2: a (type 1)
  press(kOk);   // refused
  CHECK(lists.count(0) == 3);
  CHECK(lists.count(1) == 0);
  press(kUp);   // row 1: b
  press(kOk);   // to the chest
  CHECK(lists.count(0) == 2);
  CHECK(lists.count(1) == 1);
  CHECK(lists.slot(1, 0) == b);
  press(kUp);   // row 0: c
  press(kOk);   // to the chest, at the head: c goes before b
  CHECK(lists.count(1) == 2);
  CHECK(lists.slot(1, 0) == c);
  CHECK(lists.slot(1, 1) == b);
  // Chest [c, b]: deleting c (no flag 2) is refused, deleting b succeeds.
  press(kLeft);  // back to the buttons
  press(kDown);  // button 1 (chest)
  press(kDown);  // button 2
  press(kDown);  // button 3: delete
  press(kOk);    // focus to the list
  press(kOk);    // row 0: c, confirmation
  press(kOk);    // Yes: refused
  CHECK(lists.count(1) == 2);
  CHECK(grayed(0));  // c cannot move: grayed in the delete list; b is not
  CHECK_FALSE(grayed(1));
  press(kDown);  // row 1: b
  press(kOk);
  press(kOk);    // Yes
  CHECK(lists.count(1) == 1);
  CHECK(lists.slot(1, 0) == c);
  // Button 1: c goes back to the inventory, at the head.
  press(kLeft);
  press(kUp);
  press(kUp);    // button 1
  press(kOk);
  press(kOk);
  CHECK(lists.count(1) == 0);
  CHECK(lists.count(0) == 2);  // [c, a]
  CHECK(lists.slot(0, 0) == c);
  CHECK(lists.slot(0, 1) == a);
  // Kinds outside 6 to 10: not in the jump table, nothing moves and the status keeps the kind.
  g.setObjectListContext(0);
  for (int kind : {0, 5, 11, 36}) {
    const auto reply = g.moveObjectBetweenListsForTest(0, kind);
    CHECK(reply.status == kind);
    CHECK(lists.count(0) == 2);
    CHECK(lists.count(1) == 0);
  }
  CHECK(g.characterHost().unsupported().count("MoveObjectBetweenLists") == 0);
}

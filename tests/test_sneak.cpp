#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "game/sneak.h"
#include "game/ui_objects.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kUp = 0x4, kDown = 0x8, kValidate = 0x10, kBack = 0x20, kClose = 0x2000;

// Sneak environment: scenario commands are logged in order.
struct FakeHost : Sneak::Host {
  using Vec3 = Sneak::Vec3;
  std::vector<std::string> log;
  int total = 9;                 // the inventory list
  int destinations = 3;          // the slider destination list
  int list = 0;                  // `g_pCurrentObjectList`
  bool sliderOk = true;
  Vec3 player = {1.f, 2.f, 3.f};
  Reply useReply = {0, 2};       // a consumable object
  int transition = -1;
  uint32_t mask = 0x203f;
  int recordStatus = 0;          // the status returned by `LoadActiveObjectRecord`
  std::vector<int> zoneSlots;    // the second argument of each `AddZoneToScene`
  void setObjectListContext(int l) override {
    list = l;
    log.push_back("ctx " + std::to_string(l));
  }
  Reply objectListCount() override {
    log.push_back("count");
    return {total, 0};
  }
  Reply loadActiveObjectRecord(int i) override {
    log.push_back("load " + std::to_string(i));
    return {i, recordStatus};
  }
  int countVisibleObjects() override { return destinations; }
  Reply useObjectFromList(int i) override {
    log.push_back("use " + std::to_string(i));
    return useReply;
  }
  void addZoneToScene(int zone, int slot) override {
    log.push_back("zone " + std::to_string(zone));
    zoneSlots.push_back(slot);
  }
  void attachObjectToPlayer(int record) override { log.push_back("attach " + std::to_string(record)); }
  bool playerPosition(Vec3& out) override {
    out = player;
    return true;
  }
  bool destinationPosition(int rank, Vec3& out) override {
    out = {static_cast<float>(rank), 0.f, 0.f};
    return rank < destinations;
  }
  bool callSliderToPosition(const Vec3& target) override {
    log.push_back("slider " + std::to_string(static_cast<int>(target[0])));
    return sliderOk;
  }
  int sceneAreaTransitionId() override { return transition; }
  void setSceneAreaTransitionId(int id) override { transition = id; }
  void clearActiveObjectSlot() override { log.push_back("clear"); }
  void seatPlayerInSlider() override { log.push_back("seat"); }
  void message(int line) override { log.push_back("message " + std::to_string(line)); }
  std::string sceneName = "Anekbah";  // base name of the active scene decor
  int backgroundImage = 0x301;        // image id of `Images\\<name>.bmp` (0: file missing)
  std::string activeSceneBaseName() override { return sceneName; }
  int loadSceneBackgroundImage(const std::string& name) override {
    log.push_back("background " + name);
    return backgroundImage;
  }
  void freeSceneBackgroundImage(int image) override { log.push_back("free " + std::to_string(image)); }
  void setInputButtonMask(uint32_t m) override { mask = m; }
  uint32_t inputButtonMask() const override { return mask; }
};

struct Rig {
  ui::System system;
  FakeHost host;
  Sneak sneak{system, host};
  ui::Instance inst;
  Rig(int mode = 0) {
    system.setHost(&host);
    inst.screen = mode == 0 ? 9 : 7;
    sneak.initialize(inst, mode);
  }
  // One frame: new keys, the class update, release at state 3.
  void press(uint32_t keys) {
    inst.keys = keys;
    if (inst.state == 2) system.updateInstance(inst);
    if (inst.state == 3) sneak.release(inst);
    inst.keys = 0;
  }
  void clear() { host.log.clear(); }
  int classAddress() { return static_cast<int>(system.cls(inst.cls).address); }
  int focus() { return system.cls(inst.cls).current; }
  int tabBarIndex() { return system.widget(system.widgetAt(0x004de210)).index; }
  int listIndex() { return system.widget(system.widgetAt(0x004de6f0)).index; }
};

std::vector<std::string> L(std::initializer_list<const char*> items) {
  std::vector<std::string> v;
  for (const char* s : items) v.emplace_back(s);
  return v;
}

}  // namespace

TEST_CASE("UI: tables read from the executable") {
  ui::System system;
  CHECK(ui::kClassDefCount == 52);
  CHECK(ui::kWidgetDefCount == 64);
  CHECK(ui::kElementDefCount == 210);
  // Shoot screen pages (0x22 then 0x21): one widget each, the shared radar element (0x004C4388) last.
  for (const auto& [address, count] : {std::pair{0x004c4618u, 6}, std::pair{0x004c4578u, 8}}) {
    const int cls = system.classAt(address);
    REQUIRE(cls >= 0);
    REQUIRE(system.cls(cls).widgets.size() == 1);
    const ui::Widget& w = system.widget(system.cls(cls).widgets[0]);
    REQUIRE(static_cast<int>(w.elements.size()) == count);
    CHECK(system.element(w.elements.back()).address == 0x004c4388u);
  }
  const int tabBar = system.widgetAt(0x004de210);
  REQUIRE(tabBar >= 0);
  CHECK(system.widget(tabBar).count == 8);
  const int inventory = system.classAt(0x004dee50);
  REQUIRE(inventory >= 0);
  CHECK(system.cls(inventory).widgets.size() == 5);
  CHECK(system.cls(inventory).parent == -1);
  CHECK(system.cls(system.classAt(0x004deeb8)).parent == inventory);  // the action page returns to the inventory
  CHECK(system.cls(inventory).f48 == 0x20000030);
}

TEST_CASE("Sneak: opening loads the inventory list, focus on the list") {
  Rig r;
  CHECK(r.host.log == L({"ctx 0", "count", "load 0"}));
  CHECK(r.classAddress() == 0x004dee50);
  CHECK(r.focus() == 3);
  CHECK(r.tabBarIndex() == 2);
  CHECK(r.inst.state == 2);
  CHECK(r.sneak.tab() == 0);
}

TEST_CASE("Sneak: list, eight steps down then validating the last row") {
  Rig r;
  r.clear();
  for (int i = 1; i <= 8; ++i) {
    r.press(kDown);
    CHECK(r.host.log.back() == "load " + std::to_string(i));
  }
  CHECK(r.listIndex() == 8);
  r.press(kDown);  // at the bottom of the list: nothing
  CHECK(r.host.log.size() == 8);
  r.press(kValidate);  // the object action page: activation reloads the record
  CHECK(r.host.log.back() == "load 8");
  CHECK(r.classAddress() == 0x004deeb8);
  CHECK(r.focus() == 2);
}

TEST_CASE("Sneak: a consumable object is used and the screen stays open") {
  Rig r;
  for (int i = 0; i < 8; ++i) r.press(kDown);
  r.press(kValidate);
  r.clear();
  r.press(kValidate);  // "Use"
  CHECK(r.host.log == L({"load 8", "zone 20", "use 8", "count", "load 8", "ctx 0", "count", "load 8"}));
  CHECK(r.classAddress() == 0x004dee50);  // back to the inventory
  CHECK(r.inst.state == 2);
}

// `LoadObjectIntoScene` (0x42b420): the event gets the active object slot (event 4 / 0x14 scripts read the object through
// `GetInventorySlotItem`), -1 at status 3.
TEST_CASE("Sneak: the use event gets the active object slot") {
  Rig r;
  for (int i = 0; i < 8; ++i) r.press(kDown);
  r.press(kValidate);
  r.press(kValidate);
  CHECK(r.host.zoneSlots == std::vector<int>{8});
  Rig r3;
  for (int i = 0; i < 8; ++i) r3.press(kDown);
  r3.press(kValidate);
  r3.host.recordStatus = 3;
  r3.press(kValidate);
  CHECK(r3.host.zoneSlots == std::vector<int>{-1});
}

TEST_CASE("Sneak: an object to place closes the screen and goes to the player's hand") {
  Rig r;
  r.host.useReply = {42, 1};
  for (int i = 0; i < 8; ++i) r.press(kDown);
  r.press(kValidate);
  r.clear();
  r.press(kValidate);
  CHECK(r.host.log == L({"load 8", "zone 20", "use 8", "attach 42", "count", "load 8", "clear"}));
  CHECK(r.inst.state == 3);
}

TEST_CASE("Sneak: tabs, from the list to the bar then up and down") {
  Rig r;
  r.clear();
  r.press(kLeft);  // focus leaves the list: the ring buttons (the action widget is disabled)
  CHECK(r.focus() == 1);
  r.press(kLeft);  // the tab bar
  CHECK(r.focus() == 0);
  r.press(kUp);  // tab 1: slider call, `LoadActiveObjectRecord(0)` without a list command
  CHECK(r.classAddress() == 0x004dede8);
  CHECK(r.host.log == L({"load 0"}));
  r.clear();
  r.press(kUp);  // tab 0: identity
  CHECK(r.classAddress() == 0x004ded80);
  CHECK(r.host.log.empty());
  r.press(kDown);  // the slider
  CHECK(r.classAddress() == 0x004dede8);
  CHECK(r.host.log == L({"load 0"}));
  r.clear();
  r.press(kDown);  // the inventory: list 0 is reloaded
  CHECK(r.classAddress() == 0x004dee50);
  CHECK(r.host.log == L({"ctx 0", "count", "load 0"}));
  CHECK(r.tabBarIndex() == 2);
}

TEST_CASE("Sneak: the close key releases the screen") {
  Rig r;
  r.clear();
  r.press(kClose);
  CHECK(r.inst.state == 3);
  CHECK(r.host.log == L({"clear"}));
}

TEST_CASE("Sneak: the back key closes the inventory but returns from the action page") {
  Rig r;
  for (int i = 0; i < 8; ++i) r.press(kDown);
  r.press(kValidate);
  REQUIRE(r.classAddress() == 0x004deeb8);
  r.press(kBack);
  CHECK(r.classAddress() == 0x004dee50);
  CHECK(r.inst.state == 2);
  r.press(kBack);
  CHECK(r.inst.state == 3);
}

TEST_CASE("Sneak: the slider tab calls the slider to the player") {
  Rig r;
  r.press(kLeft);
  r.press(kLeft);
  r.press(kUp);  // the "Slider call" tab: the tab bar keeps focus
  REQUIRE(r.classAddress() == 0x004dede8);
  r.clear();
  r.press(kRight);  // focus moves to the buttons
  CHECK(r.focus() == 1);
  r.press(kValidate);  // "Call slider": the slider comes to the player, the screen closes
  CHECK(r.host.log == L({"slider 1", "clear"}));
  CHECK(r.inst.state == 3);
}

TEST_CASE("Sneak: a refused slider call shows a message and keeps the screen") {
  Rig r;
  r.host.sliderOk = false;
  r.press(kLeft);
  r.press(kLeft);
  r.press(kUp);
  r.press(kRight);
  r.clear();
  r.press(kValidate);
  CHECK(r.host.log == L({"slider 1", "message 42"}));
  CHECK(r.inst.state == 2);
}

TEST_CASE("Sneak: a slider list destination starts the call and remembers the choice") {
  Rig r;
  r.press(kLeft);
  r.press(kLeft);
  r.press(kUp);
  r.press(kRight);  // the buttons
  r.press(kDown);   // the destination list takes focus (first row)
  REQUIRE(r.focus() == 2);
  CHECK(r.sneak.tab() == 4);
  r.press(kDown);
  r.press(kDown);  // the third destination
  r.clear();
  r.press(kValidate);
  CHECK(r.host.transition == 2);  // `g_nSceneAreaTransitionId`
  CHECK(r.host.log == L({"slider 1", "clear"}));  // in Sneak mode, the slider comes to the player
  CHECK(r.inst.state == 3);
}

TEST_CASE("Sneak: the slider screen skips the disabled button when wrapping") {
  Rig r(1);  // screen 7: "Call slider" is disabled, "List" and "Camera" are enabled
  CHECK(r.classAddress() == 0x004dede8);
  CHECK(r.focus() == 1);
  const int buttons = r.system.widgetAt(0x004dea08);
  CHECK(r.system.widget(buttons).index == 1);
  r.press(kRight);
  CHECK(r.system.widget(buttons).index == 2);
  r.press(kRight);  // the tab bar is disabled: selection wraps and skips the first button
  CHECK(r.system.widget(buttons).index == 1);
  CHECK(r.focus() == 1);
}

// Slider map: the background image page (class 0x004df190), reached by the third inventory ring button
// (`EnterSceneBackgroundScreen`). Tests follow `LoadSceneBackgroundImage` (0x49d9e0) and `FreeSceneBackgroundImage` (0x49db80).
namespace {
void openBackgroundPage(Rig& r) {
  for (uint32_t k : {kRight, kRight, kDown, kDown, kValidate}) r.press(k);  // focus to the ring, third button, validate
}
int surface(Rig& r) { return r.system.element(r.system.elementAt(0x004dec78)).listIndex; }
int city(Rig& r) { return r.system.element(r.system.elementAt(0x004decc0)).listIndex; }
}  // namespace

TEST_CASE("Sneak map: the image is the active scene's, the city comes from the table") {
  for (const auto& [name, zone] : std::vector<std::pair<std::string, int>>{{"Anekbah", 0}, {"qalisar", 1}, {"JAUNPUR", 2}, {"Lahoreh", 3}, {"ABar06", -1}}) {
    Rig r;
    r.host.sceneName = name;
    r.clear();
    openBackgroundPage(r);
    INFO(name);
    CHECK(r.classAddress() == 0x004df190);
    CHECK(r.host.log.back() == "background " + name);
    CHECK(surface(r) == 0x301);
    CHECK(city(r) == zone);  // a name outside the table: -1 (the map draws nothing)
  }
}

TEST_CASE("Sneak map: without an image the page returns to the inventory") {
  Rig r;
  r.host.backgroundImage = 0;  // `Images\\<name>.bmp` missing
  r.clear();
  openBackgroundPage(r);
  CHECK(r.classAddress() == 0x004dee50);
  CHECK(surface(r) == 0);
  CHECK(city(r) == 0);  // the city keeps its value (0 at start)
  CHECK(r.inst.state == 2);
}

TEST_CASE("Sneak map: without an active scene the page returns to the inventory without loading a file") {
  Rig r;
  r.host.sceneName.clear();
  r.clear();
  openBackgroundPage(r);
  CHECK(r.classAddress() == 0x004dee50);
  for (const std::string& entry : r.host.log) CHECK(entry.rfind("background", 0) != 0);
}

TEST_CASE("Sneak map: leaving frees the image") {
  Rig r;
  openBackgroundPage(r);
  REQUIRE(r.classAddress() == 0x004df190);
  r.clear();
  r.press(kBack);  // back to the parent page
  CHECK(r.classAddress() == 0x004dee50);  // the inventory reopens (its list reloads)
  CHECK(r.host.log == L({"free 769", "ctx 0", "count", "load 0"}));
  CHECK(surface(r) == 0);  // `DAT_004decb4 = 0`
}

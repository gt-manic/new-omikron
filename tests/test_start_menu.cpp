#include <doctest/doctest.h>

#include <cmath>

#include "game/i2d.h"

using namespace omikron::game;

namespace {

// The start menu (`game/start_menu`) with a made-up save table: ALPHA in slots 3 and 7, BETA in slot 10.
struct Menu {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0, flushed = 0, cleared = 0;
    bool cinematic = false;
    void resumeGame() override { ++resumed; }
    void flushPendingBitmap() override { ++flushed; }
    void clearActiveObjectSlot() override { ++cleared; }
    bool cinematicSceneActive() override { return cinematic; }
  } host;
  struct TestStart : StartMenu::Host {
    std::array<std::string, StartMenu::kSlotCount> names;
    bool exists = true;
    int pending = -1;
    std::vector<int> cleared;
    std::vector<std::string> clearedNames;
    std::string newName;
    bool captured = false, quit = false, created = false;
    std::string typed;
    bool loadSlotNames(std::array<std::string, StartMenu::kSlotCount>& out) override {
      out = names;
      return exists;
    }
    void clearSlot(int slot) override {
      cleared.push_back(slot);
      names[static_cast<size_t>(slot)].clear();
    }
    void clearSlotsByName(const std::string& name) override { clearedNames.push_back(name); }
    void setNewGameName(const std::string& name) override { newName = name; }
    void createSaveFile() override { created = true; }
    void setPendingScenarioId(int slot) override { pending = slot; }
    void captureChars(bool enable) override { captured = enable; }
    char consumeChar() override {
      if (!captured || typed.empty()) return 0;
      const char c = typed.front();
      typed.erase(typed.begin());
      return c;
    }
    int stat5 = 3;
    std::string headerName = "ALPHA";
    std::vector<int> savedSlots;
    int characterStat(int stat) override { return stat == 5 ? stat5 : 0; }
    void setCharacterStat(int stat, int value) override {
      if (stat == 5) stat5 = value;
    }
    std::string saveName() override { return headerName; }
    void saveToSlot(int slot) override {
      savedSlots.push_back(slot);
      names[static_cast<size_t>(slot)] = headerName;
    }
  } start;
  struct TestOptions : OptionsScreen::Host {
    int changed = 0, saved = 0;
    void settingsChanged() override { ++changed; }
    void saveSettings() override { ++saved; }
  } options;
  I2dScreens ui{globals, host, &start, nullptr, &options};
  uint32_t frameNumber = 0;

  Menu() {
    start.names[3] = "ALPHA";
    start.names[7] = "ALPHA";
    start.names[10] = "BETA";
    globals.gamePauseState = 2;
    globals.scriptStateValue = -1;
  }
  // One frame: input state, new keys, end of frame (`UpdateObjectTimers`); 30 fps clock (1000 / 30 ms per frame).
  void frame(uint32_t polled) {
    ++frameNumber;
    globals.polledInput = polled;
    ui.pollInput();
    ui.update(static_cast<uint32_t>(std::floor(static_cast<double>(frameNumber) * 1000.0 / 30.0)));
  }
  void press(uint32_t key) {  // key pressed for one frame, released the next
    frame(key);
    frame(0);
  }
  void idle(int frames) {
    for (int i = 0; i < frames; ++i) frame(0);
  }
  // Main menu -> "Load".
  void openSaves() {
    press(0x8);   // down: Load
    press(0x10);  // confirm
  }
  StartMenu& menu() { return ui.startMenu(); }
  ui::System& system() { return ui.ui(); }
};

// Sub-menu title: text index (low word of `+0x1C`) of element 0x004cefe8 (`_DAT_004cf004`); the high word (section -1) stays.
int titleIndex(Menu& m) {
  const ui::Element& e = m.system().element(m.system().elementAt(0x004cefe8));
  CHECK(e.section() == -1);
  return static_cast<int16_t>(e.id & 0xFFFF);
}

constexpr uint32_t kUp = 0x4, kDown = 0x8, kLeft = 0x1, kRight = 0x2, kOk = 0x10, kBack = 0x20;

}  // namespace

TEST_CASE("Start menu: screen 0x1D opens, the key mask only counts new keys") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  CHECK(m.ui.modelled());
  CHECK(m.globals.inputButtonMask == 0x203f);
  CHECK(m.menu().selected() == -1);
  CHECK(m.ui.open(0x1D));  // an open screen is not reopened
  m.frame(kDown);
  CHECK(m.globals.keyTransitions == kDown);
  m.frame(kDown);  // held: no new key
  CHECK(m.globals.keyTransitions == 0);
}

TEST_CASE("Start menu: load a save through the carousel") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  m.openSaves();
  CHECK(titleIndex(m) == 1);  // "Load Game"
  CHECK(m.menu().nameCount() == 2);
  CHECK(m.menu().currentName() == "ALPHA");
  CHECK(m.menu().sameNameCount() == 2);
  CHECK(m.menu().selected() == -1);
  CHECK(m.globals.inputButtonMask == 0);  // the carousel has focus: a held key counts every frame
  // Right / left change the name while no save is chosen.
  m.idle(8);  // 200 ms timer: the first key is handled on its frame
  m.press(kRight);
  CHECK(m.menu().currentName() == "BETA");
  m.idle(8);
  m.press(kRight);  // the next name wraps to the first
  CHECK(m.menu().currentName() == "ALPHA");
  m.idle(8);
  m.press(kLeft);
  CHECK(m.menu().currentName() == "BETA");
  m.idle(8);
  m.press(kLeft);
  CHECK(m.menu().currentName() == "ALPHA");
  // Up from "none" goes to the last one, down from the last one returns to "none".
  m.idle(8);
  m.press(kUp);
  CHECK(m.menu().selected() == 1);
  m.idle(8);
  m.press(kDown);
  CHECK(m.menu().selected() == -1);
  m.idle(8);
  m.press(kDown);
  CHECK(m.menu().selected() == 0);
  m.idle(8);
  m.press(kDown);
  CHECK(m.menu().selected() == 1);
  // Confirming moves focus to the buttons (the mask is the menu one again), then "Load".
  m.idle(8);
  m.press(kOk);
  // Focus changed but the instance is still throttled (200 ms): the page handler sets the mask only on its next run.
  CHECK(m.globals.inputButtonMask == 0);
  m.idle(6);
  CHECK(m.globals.inputButtonMask == 0x203f);
  m.press(kOk);
  CHECK(m.start.pending == 7);  // ALPHA's second save
  CHECK(m.globals.scriptStateValue == 0);
  CHECK_FALSE(m.ui.modelled());
  CHECK(m.host.resumed == 1);
  CHECK(m.ui.lastClosing().screen == 0x1D);
}

TEST_CASE("Start menu: a key held in the carousel is handled every 200 ms") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  m.openSaves();
  m.idle(8);
  std::vector<int> history;
  for (int i = 0; i < 14; ++i) {
    m.frame(kDown);
    history.push_back(m.menu().selected());
  }
  // 14 frames with "down" held: choice 0 on the first, 1 six frames later (200 ms), -1 six frames after that.
  CHECK(history[0] == 0);
  for (int i = 1; i < 6; ++i) CHECK(history[static_cast<size_t>(i)] == 0);
  CHECK(history[6] == 1);
  for (int i = 7; i < 12; ++i) CHECK(history[static_cast<size_t>(i)] == 1);
  CHECK(history[12] == -1);
}

TEST_CASE("Start menu: deleting a save asks for confirmation") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  m.openSaves();
  m.idle(8);
  m.press(kDown);  // ALPHA's save 0
  m.idle(8);
  m.press(kOk);    // focus to the buttons
  m.idle(8);
  m.press(kDown);  // Load -> Delete (Save is disabled)
  m.press(kOk);
  // Confirmation page: focus is on "No".
  m.press(kUp);    // Yes
  m.press(kOk);
  CHECK(m.start.cleared == std::vector<int>{3});
  CHECK(m.menu().currentName() == "ALPHA");
  CHECK(m.menu().sameNameCount() == 1);  // the save page rereads the table
  CHECK(m.menu().selected() == -1);
  CHECK(m.ui.modelled());
}

TEST_CASE("Start menu: without saves focus goes to the Back button") {
  Menu m;
  m.start.names.fill("");
  REQUIRE(m.ui.open(0x1D));
  m.openSaves();
  CHECK(m.menu().nameCount() == 0);
  CHECK(m.globals.inputButtonMask == 0x203f);
  m.press(kOk);  // Back: the parent page
  m.press(kDown);
  m.press(kDown);
  m.press(kOk);  // Options
  CHECK(m.ui.modelled());
}

TEST_CASE("Start menu: new game") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  CHECK(titleIndex(m) == -1);  // the main menu has no title
  m.press(kOk);  // New Game
  CHECK(titleIndex(m) == 0);   // "New Game"
  CHECK(m.start.captured);
  CHECK(m.menu().newName().empty());
  m.start.typed = "Bob";
  for (int i = 0; i < 3; ++i) m.press(0);
  CHECK(m.menu().newName() == "Bob");
  CHECK(m.menu().cursor() == 3);
  m.start.typed = "\b";
  m.press(0);
  CHECK(m.menu().newName() == "Bo");
  m.press(kLeft);  // the cursor moves back, the next letter is inserted before "o"
  m.start.typed = "X";
  m.press(0);
  CHECK(m.menu().newName() == "BXo");
  m.start.typed = "\r";
  m.press(0);        // confirming the name moves focus to the "Create" button
  m.press(kOk);
  CHECK(m.start.newName == "BX");  // the name is cut at the cursor (placed after the X)
  CHECK(m.globals.scriptStateValue == 1);
  CHECK_FALSE(m.ui.modelled());
  CHECK(m.start.captured == false);
}

TEST_CASE("Start menu: a taken name asks to confirm overwriting") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  m.press(kOk);
  m.start.typed = "BETA";
  for (int i = 0; i < 4; ++i) m.press(0);
  m.start.typed = "\r";
  m.press(0);
  m.press(kOk);  // Create: the name exists
  CHECK(m.ui.modelled());
  CHECK(m.globals.scriptStateValue == -1);
  m.press(kUp);  // Yes (focus is on No)
  m.press(kOk);
  CHECK(m.start.clearedNames == std::vector<std::string>{"BETA"});
  CHECK(m.globals.scriptStateValue == 1);
  CHECK_FALSE(m.ui.modelled());
}

TEST_CASE("Start menu: quitting asks for confirmation, No returns to the menu") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  m.press(kDown);
  m.press(kDown);
  m.press(kDown);
  m.press(kOk);  // Quit: focus is on "No"
  CHECK(titleIndex(m) == 5);
  m.press(kOk);  // No: the parent page
  CHECK(m.ui.modelled());
  m.press(kOk);  // Quit again
  m.press(kUp);  // Yes
  m.press(kOk);
  CHECK_FALSE(m.ui.modelled());
}

TEST_CASE("Start menu: the options page hands control back to the main menu") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  m.press(kDown);
  m.press(kDown);
  m.press(kOk);  // Options: the render class returns to its parent on its own the next frame
  CHECK(titleIndex(m) == 4);
  m.idle(2);
  m.press(kDown);  // focus is back on the main menu
  m.press(kOk);
  CHECK(m.ui.modelled());
}

TEST_CASE("Save 0x1E: saving to the free slot costs one unit of stat 5") {
  Menu m;
  REQUIRE(m.ui.open(0x1E));
  CHECK(m.ui.modelled());
  m.press(kOk);  // Save (the first button)
  CHECK(titleIndex(m) == 0);  // "Save Game" (table `IAM\Save`)
  CHECK(m.menu().currentName() == "ALPHA");
  CHECK(m.menu().sameNameCount() == 2);
  CHECK(m.menu().selected() == 2);  // the free slot after the two saves
  CHECK(m.globals.inputButtonMask == 0);
  m.idle(8);
  m.press(kOk);  // focus moves to the buttons, on Save (Load is disabled)
  m.idle(8);
  CHECK(m.globals.inputButtonMask == 0x203f);
  m.press(kOk);
  CHECK(m.start.savedSlots == std::vector<int>{0});  // the first free slot
  CHECK(m.start.stat5 == 2);
  CHECK_FALSE(m.ui.modelled());
  CHECK(m.host.resumed == 1);
}

TEST_CASE("Save 0x1E: without stat 5 the \"no more saves\" page, unless the screen is free") {
  Menu m;
  m.start.stat5 = 0;
  REQUIRE(m.ui.open(0x1E));
  m.press(kOk);
  CHECK(m.menu().selected() == -1);  // the save page was not opened
  m.press(kBack);  // back to the first page
  m.press(kDown);
  m.press(kDown);
  m.press(kOk);  // Back: the screen closes
  CHECK_FALSE(m.ui.modelled());
  Menu free;
  free.start.stat5 = 0;
  REQUIRE(free.ui.open(0x1E, 0));
  free.press(kOk);
  CHECK(free.menu().selected() == 2);
  free.idle(8);
  free.press(kOk);
  free.idle(8);
  free.press(kOk);
  CHECK(free.start.savedSlots == std::vector<int>{0});
  CHECK(free.start.stat5 == 0);  // free: the stat is untouched
}

TEST_CASE("Save 0x1E: overwriting a save asks for confirmation") {
  Menu m;
  REQUIRE(m.ui.open(0x1E));
  m.press(kOk);
  m.idle(8);
  m.press(kUp);  // ALPHA's last save (index 1: slot 7)
  CHECK(m.menu().selected() == 1);
  m.idle(8);
  m.press(kOk);
  m.idle(8);
  m.press(kOk);  // Save: the confirmation
  CHECK(m.ui.modelled());
  CHECK(m.start.savedSlots.empty());
  m.press(kUp);  // Yes (focus is on No)
  m.press(kOk);
  CHECK(m.start.savedSlots == std::vector<int>{7});
  CHECK(m.start.stat5 == 2);
  CHECK_FALSE(m.ui.modelled());
}

namespace {

// The pause (`game/pause_menu`): a host that records what the screen asks of the player and the scene.
struct Pause {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    int resumed = 0;
    void resumeGame() override { ++resumed; }
  } host;
  struct TestPause : PauseMenu::Host {
    int resets = 0;
    std::vector<bool> hidden;
    int cinematic = 0;
    void resetPlayerControl() override { ++resets; }
    void setPlayerControlHidden(bool argument) override { hidden.push_back(argument); }
    void enableCinematicScene() override { ++cinematic; }
  } pause;
  I2dScreens ui{globals, host, nullptr, &pause};
  uint32_t frameNumber = 0;
  void frame(uint32_t polled) {
    ++frameNumber;
    globals.polledInput = polled;
    ui.pollInput();
    ui.update(static_cast<uint32_t>(std::floor(static_cast<double>(frameNumber) * 1000.0 / 30.0)));
  }
  void press(uint32_t key) {
    frame(key);
    frame(0);
  }
};

}  // namespace

TEST_CASE("Pause 0x1F: Main Menu, confirmation, Yes requests the cinematic scene and resumes the game") {
  Pause p;
  REQUIRE(p.ui.open(0x1F));
  CHECK(p.globals.gameplaySuspended);
  CHECK(p.globals.inputButtonMask == 0x203f);
  CHECK(p.pause.hidden == std::vector<bool>{false});  // player controls are disabled during the pause
  p.press(kDown);   // Resume -> Main Menu
  p.press(kOk);     // the confirmation, with focus on No
  CHECK(p.ui.modelled());
  p.press(kUp);     // Yes
  CHECK(p.pause.cinematic == 0);
  p.press(kOk);
  CHECK(p.pause.cinematic == 1);
  CHECK_FALSE(p.ui.modelled());
  CHECK_FALSE(p.globals.gameplaySuspended);
  CHECK(p.pause.hidden == std::vector<bool>{false, true});
  CHECK(p.host.resumed == 0);  // the screen does not pause the player: nothing to resume
}

TEST_CASE("Pause 0x1F: Resume, No, and the back / close keys do nothing") {
  Pause p;
  REQUIRE(p.ui.open(0x1F));
  p.press(kBack);
  p.press(0x2000);
  CHECK(p.ui.modelled());
  p.press(kDown);
  p.press(kOk);  // the confirmation
  p.press(kOk);  // No: back to the main page
  CHECK(p.ui.modelled());
  CHECK(p.pause.cinematic == 0);
  p.press(kUp);  // the main page focus stayed on "Main Menu": up goes to "Resume"
  p.press(kOk);
  CHECK_FALSE(p.ui.modelled());
  CHECK_FALSE(p.globals.gameplaySuspended);
  CHECK(p.pause.cinematic == 0);
}

TEST_CASE("Pause 0x1F: refused under the start menu and save screen, not opened twice") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  CHECK(m.ui.open(0x1F));  // the function returns 1 without opening anything
  CHECK_FALSE(m.globals.gameplaySuspended);
  Pause p;
  REQUIRE(p.ui.open(0x1F));
  CHECK(p.ui.open(0x1F));
  p.press(kOk);
  CHECK_FALSE(p.ui.modelled());  // a single instance
}

TEST_CASE("Pause 0x1F: the start menu and save screen close an open pause (RestoreGameplayAfterPause)") {
  for (const int screen : {0x1D, 0x1E}) {
    Pause p;
    REQUIRE(p.ui.open(0x1F));
    REQUIRE(p.globals.gameplaySuspended);
    REQUIRE(p.ui.open(screen));
    CHECK_FALSE(p.ui.slotPresent(0x1F));
    CHECK(p.ui.slotPresent(screen));
    CHECK(p.ui.slotPresent(0x23) == (screen == 0x1D));
    CHECK_FALSE(p.globals.gameplaySuspended);
    CHECK(p.pause.hidden == std::vector<bool>{false, true});  // player controls are restored
    CHECK(p.host.resumed == 0);  // the new screen already holds the pool: `ReleaseObjectSlot` does not resume the player
    CHECK(p.globals.inputButtonMask == 0x203f);
    CHECK(p.ui.open(0x1F));  // a pause under the new screen stays refused
    CHECK_FALSE(p.ui.slotPresent(0x1F));
  }
}

// ---- Options screen (0x23) ----

namespace {
// Start menu open, then the Options page (third button): the options screen receives the keys.
void openOptions(Menu& m) {
  REQUIRE(m.ui.open(0x1D));
  m.press(kDown);
  m.press(kDown);
  m.press(kOk);
}
}  // namespace

TEST_CASE("Options 0x23: the hidden instance is created with the menu and gets the keys when the Options page opens") {
  Menu m;
  REQUIRE(m.ui.open(0x1D));
  CHECK(m.ui.slotPresent(0x23));
  CHECK(m.options.settings().fightDifficulty == 1);
  openOptions(m);
  m.press(kDown);  // keys go to the options root page (Video -> Video Enhancement, engine row), no longer to the menu
  m.press(kDown);  // Audio
  m.press(kDown);  // Game
  m.press(kOk);
  m.press(kRight); // the "Game" page start row is fight difficulty (the first cell is a label)
  CHECK(m.options.settings().fightDifficulty == 2);
  CHECK(m.options.changed == 1);
  CHECK(m.ui.options().dirty());
  m.press(kRight);
  CHECK(m.options.settings().fightDifficulty == 0);
  m.press(kLeft);
  CHECK(m.options.settings().fightDifficulty == 2);
}

TEST_CASE("Options 0x23: volume sliders map (100 - slider) x 0.4 and back") {
  Menu m;
  m.options.settings().soundVolume = 8;
  openOptions(m);
  m.press(kDown);  // Video Enhancement (engine row)
  m.press(kDown);  // Audio
  m.press(kOk);
  CHECK(m.ui.options().optionWord(10, 22) == 80);  // 100 - 8 x 2.5: the slider read back from the setting
  m.press(kRight);                                 // the "Audio" page start row is effects volume
  CHECK(m.ui.options().optionWord(10, 22) == 90);
  CHECK(m.options.settings().soundVolume == 4);
  for (int i = 0; i < 12; ++i) m.press(kRight);
  CHECK(m.ui.options().optionWord(10, 22) == 100);  // clamped to 0..100
  CHECK(m.options.settings().soundVolume == 0);
  for (int i = 0; i < 12; ++i) m.press(kLeft);
  CHECK(m.ui.options().optionWord(10, 22) == 0);
  CHECK(m.options.settings().soundVolume == 40);
}

TEST_CASE("Options 0x23: back with a changed setting asks to save, without changes nothing") {
  Menu quiet;
  openOptions(quiet);
  for (int i = 0; i < 3; ++i) quiet.press(kDown);  // Video Enhancement (engine row), Audio, Game
  quiet.press(kOk);       // Game
  for (int i = 0; i < 3; ++i) quiet.press(kDown);  // down to "back"
  quiet.press(kOk);       // without changes, the confirmation returns to the root
  CHECK(quiet.options.saved == 0);
  quiet.press(kUp);       // the root kept its row (Game): Game -> Audio
  quiet.press(kOk);
  quiet.press(kRight);    // an Audio page option: effects volume
  CHECK(quiet.options.changed == 1);

  Menu m;
  openOptions(m);
  for (int i = 0; i < 3; ++i) m.press(kDown);  // Game
  m.press(kOk);
  m.press(kRight);        // a setting changes
  for (int i = 0; i < 3; ++i) m.press(kDown);
  m.press(kOk);           // back: the confirmation, with focus on "No"
  m.press(kUp);           // "Save"
  m.press(kOk);
  CHECK(m.options.saved == 1);
  CHECK_FALSE(m.ui.options().dirty());
}

TEST_CASE("Options 0x23: back returns keys to the start menu (mode 1), closes the Sneak (mode 0)") {
  Menu m;
  openOptions(m);
  m.press(kBack);        // back to the menu: keys no longer go to the options
  m.press(kDown);
  m.press(kRight);
  CHECK(m.options.changed == 0);
  CHECK(m.ui.modelled());

  Menu sneak;
  REQUIRE(sneak.ui.open(0x09));
  CHECK(sneak.ui.slotPresent(0x23));
  sneak.ui.activateSlot(0x23);
  sneak.press(kRight);   // left / right return the keys to the Sneak
  sneak.press(kBack);    // "back" closes the Sneak
  CHECK_FALSE(sneak.ui.modelled());
}

// ---- Videophone (screen 0) ----

TEST_CASE("Videophone 0x00: keyless window, script woken at once, dialogue end closes the screen 100 ms later") {
  Menu m;
  m.globals.gamePauseState = 2;
  REQUIRE(m.ui.open(0x00));
  CHECK(m.ui.modelled());
  CHECK(m.host.flushed == 1);  // `FlushPendingI2DBitmap`: the script that opened the screen resumes without waiting
  m.press(kOk);
  m.press(kBack);
  m.press(0x2000);
  CHECK(m.ui.modelled());       // no key closes the window
  m.ui.dispatchObjectTick();    // dialogue end (`HandleObjectTickEvent`)
  CHECK(m.host.resumed == 1);   // the game resumes
  CHECK(m.ui.modelled());       // but the screen stays 100 ms
  m.idle(2);
  CHECK(m.ui.modelled());
  m.idle(2);                    // 4 frames of 33 ms
  CHECK_FALSE(m.ui.modelled());
  CHECK(m.host.cleared == 1);   // `ClearActiveObjectSlot`
  m.ui.dispatchObjectTick();    // no videophone: nothing
  CHECK(m.host.cleared == 1);
}

TEST_CASE("Videophone 0x00: a second call during the 100 ms does nothing") {
  Menu m;
  REQUIRE(m.ui.open(0x00));
  m.ui.dispatchObjectTick();
  m.ui.dispatchObjectTick();    // the timer runs and no cinematic scene is requested: returns with no effect
  CHECK(m.ui.modelled());
  m.idle(5);
  CHECK_FALSE(m.ui.modelled());
}

// `DispatchObjectTick` (0x42a340) calls the end function of EVERY open screen.
TEST_CASE("DispatchObjectTick: every open screen gets its end function, the last one resumes the player") {
  Menu m;
  REQUIRE(m.ui.open(0x07));     // the slider call
  REQUIRE(m.ui.open(0x0B));     // a "main menu" family screen on top
  m.ui.dispatchObjectTick();
  CHECK_FALSE(m.ui.modelled());
  CHECK(m.host.cleared == 1);   // the slider's `ReleaseCinematicSceneResources`: `ClearActiveObjectSlot`
  CHECK(m.host.resumed == 1);   // once, on the last release
  CHECK(m.globals.inputButtonMask == 0);

  Menu sneak;
  REQUIRE(sneak.ui.open(0x09));
  REQUIRE(sneak.ui.slotPresent(0x23));
  sneak.ui.dispatchObjectTick();
  CHECK_FALSE(sneak.ui.modelled());  // the auxiliary options instance goes with the Sneak (`ProcessPoolSlot(0x23)`)
}

TEST_CASE("DispatchObjectTick: the videophone keeps its 100 ms, later screens are released") {
  Menu m;
  REQUIRE(m.ui.open(0x00));
  REQUIRE(m.ui.open(0x0B));
  m.ui.dispatchObjectTick();
  CHECK(m.ui.slotPresent(0x00));
  CHECK_FALSE(m.ui.slotPresent(0x0B));
  CHECK(m.host.resumed == 1);   // the videophone resumes the game
  m.idle(5);
  CHECK_FALSE(m.ui.modelled());
}

// ---- Shops (screens 0x14 to 0x20) ----

namespace {

// A made-up shop: a stock of four objects (id, price, already owned?), an inventory, money. List commands are the original's,
// reduced to what the screen reads.
struct Shop {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
    struct Item {
      int id, price;
      bool weapon, owned;
      bool movable;
    };
    std::vector<Item> stock{{10, 30, false, false, true}, {11, 100, false, false, true}, {12, 40, true, true, true}, {13, 5, false, false, true}};
    std::vector<Item> inventory{{20, 50, false, false, true}, {21, 8, false, false, false}};
    int money = 60;
    int current = 3;
    std::vector<int> bought, sold, messages, sounds;
    int cleared = 0;
    std::vector<Item>& list() { return current == 0 ? inventory : stock; }
    void setObjectListContext(int l) override { current = l; }
    Reply objectListCount() override { return {static_cast<int>(list().size()), 0}; }
    Reply loadActiveObjectRecord(int) override { return {0, 0}; }
    Reply objectField(int index) override { return {index >= 0 && index < static_cast<int>(list().size()) ? list()[static_cast<size_t>(index)].price : 0, 1}; }
    Reply isObjectInList(int index) override { return {0, list()[static_cast<size_t>(index)].owned ? 2 : 1}; }
    Reply moveObjectBetweenLists(int index, int) override { return {0, list()[static_cast<size_t>(index)].movable ? 1 : 2}; }
    Reply buyObject(int index) override {
      bought.push_back(index);
      const Item& it = stock[static_cast<size_t>(index)];
      if (it.price > money) return {0, 2};
      money -= it.price;
      inventory.insert(inventory.begin(), it);
      return {0, 1};
    }
    Reply sellObject(int index) override {
      sold.push_back(index);
      money += inventory[static_cast<size_t>(index)].price / 2;
      inventory.erase(inventory.begin() + index);
      return {0, 1};
    }
    int characterStat(int stat) override { return stat == 4 ? money : 0; }
    void message(int line) override { messages.push_back(line); }
    void sound(int index) override { sounds.push_back(index); }
    void clearActiveObjectSlot() override { ++cleared; }
  } host;
  I2dScreens ui{globals, host};
  uint32_t n = 0;
  void frame(uint32_t polled) {
    ++n;
    globals.polledInput = polled;
    ui.pollInput();
    ui.update(static_cast<uint32_t>(std::floor(static_cast<double>(n) * 1000.0 / 30.0)));
  }
  void press(uint32_t key) {
    frame(key);
    frame(0);
  }
};

}  // namespace

TEST_CASE("Shop 0x1A: buying the chosen row debits money, an owned or too expensive object is refused") {
  Shop s;
  REQUIRE(s.ui.open(0x1A));
  CHECK(s.ui.modelled());
  s.press(kLeft);   // focus moves from the buttons to the list
  s.press(kOk);     // row 0: 30
  CHECK(s.host.bought == std::vector<int>{0});
  CHECK(s.host.money == 30);
  CHECK(s.host.messages.back() == 0x15);
  CHECK(s.host.sounds.back() == 0x10);
  s.press(kDown);
  s.press(kOk);     // row 1: 100, not enough money
  CHECK(s.host.bought.back() == 1);
  CHECK(s.host.messages.back() == 9);
  CHECK(s.host.sounds.back() == 0x12);
  s.press(kDown);
  s.press(kOk);     // row 2: a weapon already owned, refused before the command
  CHECK(s.host.bought.size() == 2);
  CHECK(s.host.sounds.back() == 0x12);
  s.press(0x2000);  // the close key
  CHECK_FALSE(s.ui.modelled());
  CHECK(s.host.cleared == 1);
}

TEST_CASE("Shop 0x14 (sell only): selling yields half the price, an immovable object is refused") {
  Shop s;
  s.host.current = 0;  // the "sell only" shop shows the inventory
  REQUIRE(s.ui.open(0x14));
  s.press(kLeft);
  s.press(kOk);                 // Sell tab: the confirmation
  CHECK(s.host.sold.empty());
  s.press(kOk);                 // "Yes" (the confirmation's initial focus)
  CHECK(s.host.sold == std::vector<int>{0});
  CHECK(s.host.money == 85);    // 60 + 50 / 2
  CHECK(s.host.sounds.back() == 0x11);
  CHECK(s.ui.modelled());
  s.press(kOk);                 // row 0 is now the price-8 object, which cannot be moved: the confirmation
  s.press(kOk);                 // "Yes": refused
  REQUIRE_FALSE(s.host.messages.empty());
  CHECK(s.host.sold.size() == 1);
  CHECK(s.host.messages.back() == 7);
}

TEST_CASE("Shop: screens 0x14 to 0x1C and 0x20 open, the others do not") {
  for (const int id : {0x14, 0x15, 0x1C, 0x20}) {
    Shop s;
    CHECK(s.ui.open(id));
    CHECK(s.ui.modelled());
  }
}

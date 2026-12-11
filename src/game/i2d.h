#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "game/character_host.h"
#include "game/combination_locks.h"
#include "game/highscore_screen.h"
#include "game/multiplan_screen.h"
#include "game/options_screen.h"
#include "game/pause_menu.h"
#include "game/shop_screen.h"
#include "game/sneak.h"
#include "game/start_menu.h"
#include "game/terminal_screen.h"
#include "game/ui_objects.h"
#include "game/ui_timers.h"

namespace omikron::game {

// I2D screens (`LoadI2DBitmap` 0x429bb0, table 0x4cb640): the game's interface, minus rendering. The original's UI object
// system is only kept where it drives the SIMULATION: which keys lead to which choice, the value returned to the script
// (`g_nGlobalScriptStateValue`) and the frame the screen closes on (hence when `ResumeGame` gives the player back). An
// unmodelled screen (`open` returns false) is closed by the caller.
//
// Each frame, `UpdateInputButtonTransitions` (NEW keys, filtered by `g_dwInputButtonMask`, 0x203f in menus), then
// `UpdateObjectTimers` at the end of `RenderGameFrame`: elapsed time advances the close timer (slot 5, armed by
// `InvokeTimerCallback(5, ms, instance)`); when it expires the instance goes to state 3 and is released, and the last one
// released calls `ResumeGame`. The other timers (blinking cursor, arrows) are display only.
//
// Modelled screens:
// - "main menu" class (0x4e4108, `game/terminal_screen`): 0x05 Term and 0x12 Arch (a detail page, frozen 500 ms), 0x0B Fsim
//   (state = choice + 1 for the first three, 4500 ms), 0x13 Morg (five choices, 2000 ms), 0x0F / 0x10 / 0x11 Surv (2000 ms;
//   state 1 for the first choice of 0x0F and 0x11). Timers 5 (close) and 6 (wait) freeze `UpdateObjectInstance` while running.
// - Multipla 0x02 (`game/multiplan_screen`, the safe) and combination locks 0x0C Gandhar, 0x0D Den, 0x0E Xachen
//   (`game/combination_locks`), which return 1 when the combination is found.
// - Lift 0x04 (class 0x4e50e8, list 0x4e5058): seven floors in a three-column grid (`HandleLiftFloorGridInput`, 0x4b00d0);
//   validating returns the floor and releases the instance that frame (no timer). Both classes have flags 0x20000030: "back"
//   (0x20) and "close" (0x2000) release without a choice (value unchanged, -1 when a script opened the screen).
// - Sneak 0x09 / slider 0x07 (`game/sneak`) and start menu 0x1D (`game/start_menu`), on the UI object system
//   (`game/ui_objects`). Opening a screen clears the frame's new keys and makes it the only active instance, the only one
//   receiving keys; a "throttled" instance (the save carousel) handles them once per 200 ms (timer 7).
class I2dScreens {
 public:
  // The key mask is `CharacterGlobals`'.
  struct Host : Sneak::Host {
    // `ResumeGame(g_pPlayerPerso)`: the last instance was released while paused.
    virtual void resumeGame() {}
    // `FlushPendingI2DBitmap` (0x42b560): `SetScenarioVariable` of the context waiting on the screen (the videophone fires it on open).
    virtual void flushPendingBitmap() {}
    // `I2D\sounds`: `LoadSceneSoundBuffers` / `FreeSceneSoundBuffers` of an instance's 12 sounds (screen table), `PlaySoundByIndex`.
    virtual void loadUiSounds(const int32_t (&/*sounds*/)[12]) {}
    virtual void freeUiSounds(const int32_t (&/*sounds*/)[12]) {}
    virtual void playUiSound(int32_t /*id*/) {}
    // `g_dwCinematicSceneActive`
    virtual bool cinematicSceneActive() { return false; }
    void setInputButtonMask(uint32_t mask) override {
      if (globals != nullptr) globals->inputButtonMask = mask;
    }
    uint32_t inputButtonMask() const override { return globals != nullptr ? globals->inputButtonMask : 0; }
    CharacterGlobals* globals = nullptr;
  };

  I2dScreens(CharacterGlobals& globals, Host& host, StartMenu::Host* startHost = nullptr, PauseMenu::Host* pauseHost = nullptr, OptionsScreen::Host* optionsHost = nullptr);

  // `LoadI2DBitmap(id)`: true if the screen is modelled; the caller pauses the player (`GameCharacterHost::pauseForScreen`).
  // `arg`: third argument (-1 from `ShowTagI2DBitmap`); the save screen reads there whether saving costs a save item.
  bool open(int screenId, int arg = -1, int mode = -1);
  // `UpdateInputButtonTransitions`, at the start of each frame on `globals.polledInput`.
  void pollInput();
  // `UpdateObjectTimers(&g_dwKeyTransitionFlags)` at the end of the frame, `nowMs` = `GetElapsedTime()`.
  void update(uint32_t nowMs);

  // Open instances in pool order, for `game/ui_draw`.
  template <class F>
  void forEachInstance(F&& f) const {
    for (const Instance& i : instances_) f(static_cast<const ui::Instance&>(i));
  }

  // A modelled screen is open (the test harness must not close it).
  bool modelled() const { return !instances_.empty(); }
  // Open shoot screen (0x21 or 0x22; 0: none).
  int shootScreen() const {
    for (const Instance& i : instances_)
      if (i.shoot) return i.screen;
    return 0;
  }
  // Last close; the frame is unknown here, the counter identifies it.
  struct Closing {
    int screen = -1;
    int state = -1;       // `g_nGlobalScriptStateValue` at close
    int slot = -1;        // `g_nGlobalI2DBitmapSlot` at close: tag context slot to wake
    uint32_t count = 0;   // closes since start
  };
  const Closing& lastClosing() const { return closing_; }

  // Display timers 1 to 4 (blink, pulses, angle read by elements).
  const ui::UiTimers& timers() const { return timers_; }
  // Timers 5 (close) and 6 (wait) running (+0x0C bit 0).
  bool closeTimerArmed() const { return closeTimer_.armed; }
  bool freezeTimerArmed() const { return freezeTimer_.armed; }
  // Timer 0 (`InvokeTimerCallback(0, -1, text)` = `InitializeObjectEntry`, 0x42b660): a 5000 ms message screen titles show
  // instead of their text; `message()` is `DAT_006a4ca0` (127 bytes max). Advances in `update` while an instance exists and
  // survives screens closing.
  void showMessage(const std::string& text);
  bool messageArmed() const { return message_.armed; }
  const std::string& message() const { return message_.text; }

  ui::System& ui() { return ui_; }
  Sneak& sneak() { return *sneak_; }
  StartMenu& startMenu() { return *startMenu_; }
  PauseMenu& pauseMenu() { return *pauseMenu_; }
  OptionsScreen& options() { return *options_; }
  ShopScreen& shop() { return *shop_; }
  // `ActivatePoolSlot(id)`: only screen `id`'s instance gets keys; `ProcessPoolSlot(id)`: its release, deferred to the end of the frame.
  void activateSlot(int screenId);
  void processSlot(int screenId) { processRequests_.push_back(screenId); }
  // `ProcessPoolSlot(id)` from outside the screens (start menu wait in `RenderGameFrame`): runs the end function now. False
  // without an instance.
  bool processSlotNow(int screenId);
  // `DispatchObjectTick` (0x42a340, from `HandleObjectTickEvent`: end of dialogue, fight, death..., and return to menu): calls
  // each instance's end function (`release`; shoot screen scenes are freed by the caller); the videophone
  // (`ReleaseCinematicSceneResources`, mode 2) resumes the game and closes 100 ms later.
  void dispatchObjectTick();
  bool slotPresent(int screenId) const;
  // `FindPoolSlotById(id)` then `+0x1C`: `Runtime.exe` address of the current class of `screenId`'s instance, 0 without one.
  uint32_t slotClassAddress(int screenId);
  // Start menu (0x1D) "Load" pressed without its keys: closes with value 0 (the caller sets the save via `SetPendingScenarioId`).
  // False without a menu open.
  bool closeStartMenu();
  // Pause (0x1F) "Resume" without its keys, from any page: closes as `ResumeGameFromPauseMenu`. False without a pause open.
  bool resumePause();

  // `g_wMenuSelectionIndex`
  int selection() const { return terminal_->selection(); }
  TerminalScreen& terminal() { return *terminal_; }
  CombinationLocks& locks() { return *locks_; }
  MultiplanScreen& multiplan() { return *multiplan_; }
  // Active instance's "default value" (`instance + 4`): the high-score page (for tests).
  int activeMode() const;
  // `Runtime.exe` address of the active instance's current class, 0 without one: the screen's page (for tests).
  uint32_t activeClassAddress();
  // Timers 5 (close) and 6 (wait) running: `UpdateObjectInstance` does nothing.
  bool frozen() const { return closeTimer_.armed || freezeTimer_.armed; }
  // Highlighted lift floor (`DAT_004e505a`, index of list 0x4e5058): kept between visits, nothing in the class resets it.
  int liftSelection() const { return ui_.widget(liftList_).index; }

 private:
  // Pool slot. From `ui::Instance`: `screen`, `mode` (`instance + 4`, the screen table's "default value", which picks the
  // `HandleMenuEntryAction` action or the Sneak start page) and `state` (2 active, 3 being released).
  struct Instance : ui::Instance {
    Instance() { state = 2; }
    bool lift = false;    // class 0x4e50e8
    bool sneak = false;   // a Sneak page (`game/sneak`)
    bool shop = false;        // `game/shop_screen`
    bool terminal = false;    // "main menu" family (`game/terminal_screen`)
    bool lock = false;        // `game/combination_locks`
    bool multiplan = false;   // `game/multiplan_screen`
    bool highScore = false;   // `game/highscore_screen`
    bool shoot = false;       // 0x21 mech, 0x22 human: drawn by `GameSession::drawShootScreen`, released by `DispatchObjectTick`
    bool closesOnOtherScreen = false;  // table flag 0x100000: `LoadI2DBitmap` of ANOTHER screen releases it
    bool videophone = false;  // screen 0, Sneak mode 2
    bool options = false;    // `game/options_screen`
    bool pauseMenu = false;  // `game/pause_menu`
    bool startMenu = false;  // start menu or save screen page (`game/start_menu`)
    bool helper = false;  // screen 0x23 loaded by the Sneak or start menu, inactive and hidden until `ActivatePoolSlot(0x23)`
  };
  struct Timer {      // slots 5 and 6 (0x4c3f68, 0x4c3f90)
    bool armed = false;
    uint32_t elapsed = 0;
    uint32_t limit = 0;
    int target = -1;
  };

  void pushInstance(Instance instance);  // `CopySceneSoundData`: loads the instance's sounds
  void eraseInstance(size_t index);      // release sound, then `FreeSceneSoundBuffers`
  void playEventSound(const ui::Instance& inst);  // `PlayObjectEventSound`
  // `HandleLiftFloorGridInput` (0x4b00d0), handler of widget 0x4e5058; validating releases the instance. 1 if the selection moved.
  int liftInput(ui::Instance& instance, int widgetIndex);
  void arm(uint32_t milliseconds, int instanceIndex);
  void armTimer(Timer& timer, uint32_t milliseconds, int instanceIndex);  // `ArmSlotWithValue` (0x42b6a0)
  void release(size_t index);

  bool openSneak(int screenId, int mode);
  bool openStartMenu(int screenId, int arg);
  bool openTerminal(int screenId);
  bool openLock(int screenId);
  bool openMultiplan();
  bool openHighScore(int arg, int mode);
  bool openShoot(int screenId);
  bool openScreen(int screenId, int arg, int mode);  // `LoadI2DBitmap` without closing 0x100000-flag screens
  bool openPause();
  bool openVideophone();
  bool openShop(int screenId, int mode);
  void videophoneTeardown(size_t index);
  bool cinematicPaused_ = false;  // `g_dwCinematicGamePaused` (0x670bf0)
  void addOptionsInstance();  // `LoadI2DBitmap(0x23)`: the hidden options instance

  CharacterGlobals& globals_;
  Host& host_;
  ui::System ui_;
  std::unique_ptr<Sneak> sneak_;
  StartMenu::Host defaultStartHost_;
  PauseMenu::Host defaultPauseHost_;
  // Options host: the screen pool is `I2dScreens`', settings and saving come from the given host.
  class OptionsBridge : public OptionsScreen::Host {
   public:
    OptionsBridge(I2dScreens& owner, OptionsScreen::Host* inner) : owner_(owner), inner_(inner) {}
    GameSettings& settings() override { return inner_ != nullptr ? inner_->settings() : defaultSettings; }
    EngineSettings& engineSettings() override { return inner_ != nullptr ? inner_->engineSettings() : defaultEngineSettings; }
    void settingsChanged() override {
      if (inner_ != nullptr) inner_->settingsChanged();
    }
    void saveSettings() override {
      if (inner_ != nullptr) inner_->saveSettings();
    }
    void testVoiceVolume() override {
      if (inner_ != nullptr) inner_->testVoiceVolume();
    }
    void setSound3dMode(bool enabled) override {
      if (inner_ != nullptr) inner_->setSound3dMode(enabled);
    }
    std::vector<DisplayMode> displayModes() override { return inner_ != nullptr ? inner_->displayModes() : std::vector<DisplayMode>{}; }
    void applyDisplayMode(int width, int height) override {
      if (inner_ != nullptr) inner_->applyDisplayMode(width, height);
    }
    void applyFullscreen(bool fullscreen) override {
      if (inner_ != nullptr) inner_->applyFullscreen(fullscreen);
    }
    std::string graphicsDeviceName() override { return inner_ != nullptr ? inner_->graphicsDeviceName() : std::string(); }
    bool msaaSupported(int samples) override { return inner_ == nullptr || inner_->msaaSupported(samples); }
    bool firstPressedButton(int deviceMask, uint32_t& code) override { return inner_ != nullptr && inner_->firstPressedButton(deviceMask, code); }
    void applyInputBindings(int family) override {
      if (inner_ != nullptr) inner_->applyInputBindings(family);
    }
    bool slotPresent(int screen) override { return owner_.slotPresent(screen); }
    void activateSlot(int screen) override { owner_.activateSlot(screen); }
    void processSlot(int screen) override { owner_.processSlot(screen); }

   private:
    I2dScreens& owner_;
    OptionsScreen::Host* inner_;
  };
  OptionsBridge optionsBridge_;
  std::unique_ptr<OptionsScreen> options_;
  std::unique_ptr<ShopScreen> shop_;
  std::vector<int> processRequests_;
  std::unique_ptr<PauseMenu> pauseMenu_;
  std::unique_ptr<TerminalScreen> terminal_;
  std::unique_ptr<CombinationLocks> locks_;
  std::unique_ptr<MultiplanScreen> multiplan_;
  std::unique_ptr<HighScoreScreen> highScore_;
  std::unique_ptr<StartMenu> startMenu_;
  std::vector<Instance> instances_;
  ui::UiTimers timers_;  // slots 1 to 4
  Timer closeTimer_;    // slot 5: closes the instance on expiry (`FUN_0042b7e0`)
  Timer freezeTimer_;   // slot 6: stops on expiry (`ToggleTimerBlinkState`)
  struct Throttle {     // slot 7 (0x4c3fb8): 200 ms between key handling of a throttled instance
    bool running = false;
    uint32_t elapsed = 0;
  } throttle_;
  int liftCls_ = -1;            // class 0x4e50e8
  int liftList_ = -1;           // floor list 0x4e5058 (`DAT_004e505a`: its index)
  uint32_t lastTick_ = 0;       // `g_dwLastTimerTickTime`
  struct Message {
    bool armed = false;         // `GetTimerSlot(0)->+0xc & 1`
    uint32_t elapsed = 0;       // +0x04
    std::string text;           // `DAT_006a4ca0`
  } message_;
  static constexpr uint32_t kMessageMs = 5000;  // slot 0 period (+0x08 = 0x1388)
  Closing closing_;
};

}  // namespace omikron::game

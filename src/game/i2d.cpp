#include "game/i2d.h"

#include <utility>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kKeyLeft = 0x1, kKeyRight = 0x2, kKeyUp = 0x4, kKeyDown = 0x8, kKeyValidate = 0x10;
constexpr int kScreenLift = 0x04, kScreenSneak = 0x09, kScreenSlider = 0x07, kScreenStartMenu = 0x1D, kScreenSave = 0x1E, kScreenPause = 0x1F, kScreenOptions = 0x23, kScreenVideophone = 0x00;
constexpr uint32_t kClsVideophone = 0x004df128, kWTabBar = 0x004de210, kWList = 0x004de6f0, kElVideophoneHidden = 0x004de1a8;
constexpr uint32_t kVideophoneCloseMs = 100;  // `InvokeTimerCallback(5, 100, instance)` in `ReleaseCinematicSceneResources`
constexpr uint32_t kThrottleMs = 200;  // `ArmTimerSlot(&DAT_004c3fb8, 200, -1)` in `UpdateObjectTimers`
constexpr uint32_t kMenuButtonMask = 0x203f;  // `SetInputButtonMask(1)`: `EnterMainMenuScreen`

}  // namespace

// The new instance loads its 12 sounds (`LoadI2DBitmap` -> `CopySceneSoundData` -> `LoadSceneSoundBuffers`, 0x482f30).
void I2dScreens::pushInstance(Instance instance) {
  ORIG_ADDR(0x00429950);  // CopySceneSoundData
  if (const ui::ScreenAsset* a = ui::screenAsset(instance.screen)) host_.loadUiSounds(a->sounds);
  instances_.push_back(std::move(instance));
}

// `ReleaseObjectSlot` (0x42a150): `PlayObjectSoundSlot6` (release sound), then `FreeSceneSoundBuffers`.
void I2dScreens::eraseInstance(size_t index) {
  ORIG_ADDR(0x00483190);  // FreeSceneSoundBuffers
  if (const ui::ScreenAsset* a = ui::screenAsset(instances_[index].screen)) {
    host_.playUiSound(a->sounds[5]);
    host_.freeUiSounds(a->sounds);
  }
  instances_.erase(instances_.begin() + static_cast<std::ptrdiff_t>(index));
}

// The instance's new keys (+0x6C) pick the sound: 0x10 (validate) the first, else 0x20 (back) the second, else 0x2000 the
// fourth, else a direction (0xF) the third. Instance flag 0x2000 (+0x70, `Instance::silent`) mutes them: the Sneak and
// Multiplan object previews set it (`ShowSelectedObjectPreview`, `ShowScenarObjectPreview`) and clear it on exit.
void I2dScreens::playEventSound(const ui::Instance& inst) {
  ORIG_ADDR(0x00482fe0);  // PlayObjectEventSound
  if (inst.silent) return;  // `GetInstanceRenderFlags(instance, 0x20002000)`
  const ui::ScreenAsset* a = ui::screenAsset(inst.screen);
  if (!a) return;
  const uint32_t keys = inst.keys;
  if (keys & 0x10)
    host_.playUiSound(a->sounds[0]);
  else if (keys & 0x20)
    host_.playUiSound(a->sounds[1]);
  else if (keys & 0x2000)
    host_.playUiSound(a->sounds[3]);
  else if (keys & 0xF)
    host_.playUiSound(a->sounds[2]);
}

bool I2dScreens::closeStartMenu() {
  for (Instance& inst : instances_) {
    if (inst.screen != 0x1D || inst.state == 3) continue;
    globals_.scriptStateValue = 0;
    inst.state = 3;
    return true;
  }
  return false;
}

bool I2dScreens::resumePause() {
  for (Instance& inst : instances_) {
    if (inst.screen != 0x1F || inst.state == 3) continue;
    inst.state = 3;
    return true;
  }
  return false;
}

I2dScreens::I2dScreens(CharacterGlobals& globals, Host& host, StartMenu::Host* startHost, PauseMenu::Host* pauseHost, OptionsScreen::Host* optionsHost)
    : globals_(globals), host_(host), optionsBridge_(*this, optionsHost) {
  host_.globals = &globals;
  ui_.setHost(&host_);
  sneak_ = std::make_unique<Sneak>(ui_, host_);
  startMenu_ = std::make_unique<StartMenu>(ui_, startHost != nullptr ? *startHost : defaultStartHost_, globals.scriptStateValue);
  pauseMenu_ = std::make_unique<PauseMenu>(ui_, pauseHost != nullptr ? *pauseHost : defaultPauseHost_, globals.gameplaySuspended);
  options_ = std::make_unique<OptionsScreen>(ui_, optionsBridge_);
  shop_ = std::make_unique<ShopScreen>(ui_, host_);
  terminal_ = std::make_unique<TerminalScreen>(ui_, globals.scriptStateValue);
  locks_ = std::make_unique<CombinationLocks>(ui_, globals.scriptStateValue);
  multiplan_ = std::make_unique<MultiplanScreen>(ui_, host_);
  highScore_ = std::make_unique<HighScoreScreen>(ui_, host_);
  liftCls_ = ui_.classAt(0x004e50e8);
  liftList_ = ui_.widgetAt(0x004e5058);
  ui_.bind(0x004b00d0, [this](ui::Instance& inst, int w) { return liftInput(inst, w); });  // floor list handler (+0x04)
  // `InvokeTimerCallback(slot, ms, instance)`: the instance is identified by its pool index.
  ui_.setTimerHook([this](int slot, int milliseconds, ui::Instance& inst) {
    const int index = static_cast<int>(&static_cast<Instance&>(inst) - instances_.data());
    armTimer(slot == 5 ? closeTimer_ : freezeTimer_, static_cast<uint32_t>(milliseconds), index);
  });
  // `ActivateObjectInstance`: `g_dwObjectUpdateFlags &= ~1`, timer 5's running flag drops when an instance activates.
  ui_.setActivationHook([this](ui::Instance& inst) {
    closeTimer_.armed = false;
    timers_.armAll();  // also arms display timers 1 to 4
    if (const ui::ScreenAsset* a = ui::screenAsset(inst.screen)) host_.playUiSound(a->sounds[4]);  // `PlayObjectSoundSlot5`
  });
  ui_.setEventSoundHook([this](ui::Instance& inst) { playEventSound(inst); });
  ui_.setSoundHook([this](int32_t id) { host_.playUiSound(id); });
  startMenu_->activateOptions = [this] { activateSlot(kScreenOptions); };
  sneak_->activateOptions = [this] { activateSlot(kScreenOptions); };
  // `EnterSneakOptionsTab` / `LeaveSneakOptionsTab`: `SetInstanceRenderFlags(LookupPooledObjectById(0x23), 0x40000001, hidden)`
  sneak_->setOptionsHidden = [this](bool hidden) {
    for (Instance& instance : instances_) {
      if (instance.screen == kScreenOptions) instance.hidden = hidden;
    }
  };
}

// With `FindPoolSlotById` (0x4293d0): screen `screenId`'s instance becomes the only active one (the frame's new keys are
// cleared); nothing without an instance.
void I2dScreens::activateSlot(int screenId) {
  ORIG_ADDR(0x00429b40);  // ActivatePoolSlot
  for (const Instance& target : instances_) {
    if (target.screen != screenId) continue;
    for (Instance& other : instances_) other.active = false;
    globals_.keyTransitions = 0;
    for (Instance& again : instances_) {
      if (again.screen == screenId) {
        again.active = true;
        again.hidden = false;  // `ppvVar1[0x1d] &= ~1`
      }
    }
    return;
  }
}

uint32_t I2dScreens::activeClassAddress() {
  for (const Instance& i : instances_) {
    if (i.active && i.cls >= 0) return ui_.cls(i.cls).address;
  }
  return 0;
}

// The found slot's end function (+0x14) runs immediately.
bool I2dScreens::processSlotNow(int screenId) {
  ORIG_ADDR(0x00429f10);  // ProcessPoolSlot
  for (size_t i = 0; i < instances_.size(); ++i) {
    if (instances_[i].screen == screenId && !instances_[i].helper) {
      release(i);
      return true;
    }
  }
  return false;
}

uint32_t I2dScreens::slotClassAddress(int screenId) {
  for (const Instance& i : instances_) {
    if (i.screen == screenId) return i.cls >= 0 ? ui_.cls(i.cls).address : 0;
  }
  return 0;
}

bool I2dScreens::slotPresent(int screenId) const {
  for (const Instance& i : instances_) {
    if (i.screen == screenId) return true;
  }
  return false;
}

// `LoadI2DBitmap(0x23)` (0x429bb0): the options instance the Sneak (mode 0) and start menu (mode 1) load on open, hidden
// and never active until `ActivatePoolSlot(0x23)`. Its mode comes from the screens present (`ConfigureOptionsScreenSlide`).
void I2dScreens::addOptionsInstance() {
  Instance options;
  options.screen = kScreenOptions;
  options.state = 1;
  options.helper = true;
  options.options = true;
  options.active = false;
  pushInstance(options);
  options_->initialize(instances_.back());
}

// `LoadI2DBitmap` (0x429bb0) for screen 0x1F (pause). The main loop only calls it when the game is not suspended; it
// refuses when a pause or a 0x400-flag screen (start menu, save screen) is open. It does not pause the player (flag 0x40000).
bool I2dScreens::openPause() {
  for (const Instance& other : instances_) {
    if (other.screen == kScreenPause || other.startMenu) return true;
  }
  Instance pause;
  pause.screen = kScreenPause;
  pause.state = 1;
  pause.pauseMenu = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(pause);
  globals_.inputButtonMask = kMenuButtonMask;
  pauseMenu_->initialize(instances_.back(), static_cast<int>(instances_.size()));  // `CountActiveObjects`: pool entries, the pause included
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for screen 0x1D (start menu). An open screen is not reopened. Like the Sneak, it loads
// screen 0x23 (options) in a never-active helper instance; its own instance alone gets keys.
bool I2dScreens::openStartMenu(int screenId, int arg) {
  for (const Instance& other : instances_) {
    if (other.screen == screenId) return true;
  }
  Instance menu;
  menu.screen = screenId;
  menu.state = 1;
  menu.startMenu = true;
  menu.mode = -1;  // the screen table's "default value"
  menu.arg = arg;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(menu);
  // A 0x400-flag screen (only 0x1D and 0x1E carry 0x20000400 in table 0x4cb640) closes the pause: the new slot is
  // already taken, so `ReleaseObjectSlot` does not resume the player; the pause's end function (`RestoreGameplayAfterPause`,
  // 0x4adeb0) runs and the game resumes before the new screen initializes.
  for (size_t i = 0; i + 1 < instances_.size(); ++i) {
    if (instances_[i].pauseMenu) {
      release(i);
      break;
    }
  }
  const size_t index = instances_.size() - 1;
  globals_.inputButtonMask = kMenuButtonMask;
  startMenu_->initialize(instances_[index]);
  if (screenId == kScreenStartMenu) addOptionsInstance();  // the save screen has no helper instance
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for screens 0x09 (Sneak) and 0x07 (slider). The Sneak (mode 0) loads screen 0x23 in
// `InitializeSneakDeviceScreen`, a hidden second instance never active; the slider (mode 1) does not. The Sneak instance
// alone gets keys (`ActivatePoolSlot`).
bool I2dScreens::openSneak(int screenId, int mode) {
  Instance sneak;
  sneak.screen = screenId;
  sneak.state = 1;
  sneak.sneak = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;  // the new instance becomes the only active one, new keys cleared
  pushInstance(sneak);
  const size_t index = instances_.size() - 1;
  globals_.inputButtonMask = kMenuButtonMask;
  sneak_->initialize(instances_[index], mode);
  if (mode == 0) {  // `InitializeSneakDeviceScreen` loads options then hides them (`SetInstanceRenderFlags(…, 0x40000001, 1)`)
    addOptionsInstance();
    instances_.back().hidden = true;
  }
  return true;
}

// `InitializeSneakDeviceScreen` (0x49b400), mode 2 (videophone, screen 0). A window without keys (class 0x4df128 has flag
// 8): the Sneak tab bar is disabled and hidden, the game is marked "paused by cinematic", and `FlushPendingI2DBitmap`
// wakes the opening script at once (which goes on to the dialogue).
bool I2dScreens::openVideophone() {
  for (const Instance& other : instances_) {
    if (other.screen == kScreenVideophone) return true;
  }
  Instance phone;
  phone.screen = kScreenVideophone;
  phone.mode = 2;
  phone.state = 1;
  phone.videophone = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(phone);
  Instance& inst = instances_.back();
  const int tabBar = ui_.widgetAt(kWTabBar);
  ui_.setObjectSecondaryFlags(tabBar, 0x20000004, true);
  ui_.setObjectSecondaryFlags(tabBar, 0x40000001, true);
  ui_.setObjectRenderFlags(ui_.elementAt(kElVideophoneHidden), 0x40000001, false);
  inst.cls = ui_.classAt(kClsVideophone);
  ui_.cls(inst.cls).current = 1;
  cinematicPaused_ = true;
  host_.flushPendingBitmap();
  ui_.distributeListY(ui_.widgetAt(kWList), 0x5F, 0x1E);  // `DistributeObjectListField2(list, 0x5f, 0x1e)`, all three modes
  ui_.applyObjectFlagsToList(ui_.widgetAt(kWList), 0x40000008, false);
  globals_.inputButtonMask = kMenuButtonMask;
  ui_.activate(inst);
  return true;
}

// Mode 2. Without a shoot screen (0x22): the first call resumes the game (`ResumeGame`) and arms a 100 ms close (timer 5);
// while the timer runs with no cinematic scene requested, nothing; then the game is active, `ClearActiveObjectSlot` is
// sent and the instance released.
void I2dScreens::videophoneTeardown(size_t index) {
  ORIG_ADDR(0x0049b610);  // ReleaseCinematicSceneResources
  if (!slotPresent(0x22)) {
    if (cinematicPaused_) {
      cinematicPaused_ = false;
      if (globals_.gamePauseState != 0) host_.resumeGame();
      arm(kVideophoneCloseMs, static_cast<int>(index));
      return;
    }
    if (closeTimer_.armed && !host_.cinematicSceneActive()) return;
    globals_.gameActive = true;
  }
  host_.clearActiveObjectSlot();
  release(index);
}

// Each pool instance gets its end function (screen table 0x4cb640 field 7, copied to instance +0x14), in pool order:
// `ReleaseObjectSlot` (lift, Fsim, locks, Surv, archives, morgue, high scores, save), `SetGlobalScriptStateFromMenuFlags`
// (terminal), `DestroyActiveObjectSlot` / `DestroyScenarObjectSlot` (shops, Multipla), `ReleaseCinematicSceneResources`
// (Sneak, slider, videophone), `TeardownStartMenuScreen`, `RestoreGameplayAfterPause`, `ReleaseDisplayModeResources`
// (options), `ReleaseShoot*Screen`: all in `release`, except the videophone. Returning to the menu thus closes every
// screen: the last release resumes the player and wakes the waiting script. The videophone survives the first call (its
// close timer arms): it is skipped and the next ones visited.
void I2dScreens::dispatchObjectTick() {
  ORIG_ADDR(0x0042a340);  // DispatchObjectTick
  size_t kept = 0;  // visited instances that stay open (videophone); releasing others does not move them
  while (kept < instances_.size()) {
    const size_t before = instances_.size();
    if (instances_[kept].videophone) {
      if (instances_[kept].state != 0) videophoneTeardown(kept);
    } else {
      release(kept);  // Sneak / start menu also take the 0x23 helper (`ProcessPoolSlot(0x23)`)
    }
    if (instances_.size() == before) ++kept;
  }
}

// `LoadI2DBitmap` (0x429bb0) for shoot screens 0x21 and 0x22, then the instance part of `InitializeShootMecaScreen`
// (0x42e3a0) / `InitializeShootHumanScreen` (0x42e4a0): class 0x4C4578 / 0x4C4618, `ActivateObjectInstance`. As for the
// lift: no reload, the new instance is the only active one, new keys cleared, key mask 0x203f. The class has flag 8: no
// key handling. The rest (radar, scenes, log) is in `GameSession`.
bool I2dScreens::openShoot(int screenId) {
  for (const Instance& other : instances_) {
    if (other.screen == screenId) return true;
  }
  Instance instance;
  instance.screen = screenId;
  instance.state = 1;
  instance.shoot = true;
  instance.cls = ui_.classAt(screenId == 0x21 ? 0x004c4578 : 0x004c4618);
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(instance);
  ui_.activate(instances_.back());
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for shops (screens 0x14 to 0x1C and 0x20). The screen table default value (0 to 8 for 0x14 to
// 0x1C, 9 for 0x20) is the shop mode.
bool I2dScreens::openShop(int screenId, int mode) {
  for (const Instance& other : instances_) {
    if (other.screen == screenId) return true;
  }
  Instance shop;
  shop.screen = screenId;
  shop.mode = mode;
  shop.state = 1;
  shop.shop = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(shop);
  globals_.inputButtonMask = kMenuButtonMask;
  shop_->initialize(instances_.back());
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for the "main menu" family (Term 0x05, Fsim 0x0B, Surv 0x0F to 0x11, Arch 0x12, Morg 0x13).
// No reload; the new instance is the only active one, new keys cleared; `TerminalScreen::initialize` picks the page, arms
// the timers and activates the instance (`ActivateObjectInstance`, 0x42a050, which calls the class entry
// `EnterMainMenuScreen`, setting `SetInputButtonMask(1)`). The morgue keeps the selection of the last visit.
bool I2dScreens::openTerminal(int screenId) {
  for (const Instance& other : instances_) {
    if (other.screen == screenId) return true;
  }
  Instance menu;
  menu.screen = screenId;
  menu.state = 1;
  menu.terminal = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(menu);
  terminal_->initialize(instances_.back(), screenId);
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for combination locks (Gandhar 0x0C, Den 0x0D, Xachen 0x0E). As for the main menu.
bool I2dScreens::openLock(int screenId) {
  for (const Instance& other : instances_) {
    if (other.screen == screenId) return true;
  }
  Instance lock;
  lock.screen = screenId;
  lock.state = 1;
  lock.lock = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(lock);
  locks_->initialize(instances_.back(), screenId);
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for screen 0x02 (Multipla). No reload; the new instance is the only active one, new keys cleared.
bool I2dScreens::openMultiplan() {
  for (const Instance& other : instances_) {
    if (other.screen == 0x02) return true;
  }
  Instance multiplan;
  multiplan.screen = 0x02;
  multiplan.mode = -1;
  multiplan.state = 1;
  multiplan.multiplan = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(multiplan);
  multiplan_->initialize(instances_.back());
  return true;
}

// `LoadI2DBitmap` (0x429bb0) for screen 0x24 (high scores). `mode` is the second argument (row 0x24 has default value -1,
// so it becomes the instance page), `arg` the third. The row's instance flag 0x100000 closes it when another screen loads.
bool I2dScreens::openHighScore(int arg, int mode) {
  for (const Instance& other : instances_) {
    if (other.screen == 0x24) return true;
  }
  Instance score;
  score.screen = 0x24;
  score.mode = mode;
  score.arg = arg;
  score.state = 1;
  score.highScore = true;
  score.closesOnOtherScreen = true;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(score);
  highScore_->initialize(instances_.back(), arg, [this] {
    if (globals_.gamePauseState != 0) host_.resumeGame();  // `ResumeGame(g_pPlayerPerso)` if paused
  });
  return true;
}

int I2dScreens::activeMode() const {
  for (const Instance& i : instances_) {
    if (i.active) return i.mode;
  }
  return -1;
}

// `LoadI2DBitmap` (0x429bb0): when a screen loads, every other instance with flag 0x100000 (high scores) is released at
// once (`ProcessPoolSlot`).
bool I2dScreens::open(int screenId, int arg, int mode) {
  const size_t before = instances_.size();
  const bool opened = openScreen(screenId, arg, mode);
  if (opened && instances_.size() > before) {
    for (size_t i = instances_.size(); i-- > 0;) {
      if (i < instances_.size() && instances_[i].closesOnOtherScreen && instances_[i].screen != screenId) release(i);
    }
  }
  return opened;
}

bool I2dScreens::openScreen(int screenId, int arg, int mode) {
  if (screenId == kScreenVideophone) return openVideophone();
  if ((screenId >= 0x14 && screenId <= 0x1C) || screenId == 0x20) return openShop(screenId, screenId == 0x20 ? 9 : screenId - 0x14);
  if (screenId == kScreenSneak) return openSneak(screenId, 0);
  if (screenId == kScreenSlider) return openSneak(screenId, 1);
  if (screenId == kScreenStartMenu || screenId == kScreenSave) return openStartMenu(screenId, arg);
  if (screenId == kScreenPause) return openPause();
  if (TerminalScreen::modeOf(screenId) >= 0) return openTerminal(screenId);
  if (CombinationLocks::handles(screenId)) return openLock(screenId);
  if (screenId == 0x02) return openMultiplan();
  if (screenId == 0x24) return openHighScore(arg, mode);
  if (screenId == 0x21 || screenId == 0x22) return openShoot(screenId);
  if (screenId != kScreenLift) return false;
  // `InitializeLiftScreen` (0x4b00b0): class 0x4e50e8 and `ActivateObjectInstance`, nothing else (no selection reset, no
  // class entry). No reload; the new instance is the only active one, new keys cleared.
  for (const Instance& other : instances_) {
    if (other.screen == screenId) return true;
  }
  Instance instance;
  instance.screen = screenId;
  instance.state = 1;
  instance.lift = true;
  instance.cls = liftCls_;
  for (Instance& other : instances_) other.active = false;
  globals_.keyTransitions = 0;
  pushInstance(instance);
  ui_.activate(instances_.back());  // state 2, key mask 0x203f, timer 5 drops
  return true;
}

// New keys: those in the current state the masked previous state lacked. Without a screen the mask is 0, so any held key
// counts every frame.
void I2dScreens::pollInput() {
  ORIG_ADDR(0x0041f700);  // UpdateInputButtonTransitions
  CharacterGlobals& g = globals_;
  g.keyTransitions = ((g.prevPolledInput & g.inputButtonMask) ^ g.polledInput) & g.polledInput;
  g.prevPolledInput = g.polledInput;
}

// Key priority: up, down, left, right. Indices 0 to 5 are two rows of three, 6 sits alone below: "up" from the first row
// -> 6, from 6 -> 4; "down" from the first row -> +3, from the second -> 6, from 6 -> 1; left / right wrap within the row
// and do nothing on 6. Validation is checked the same frame, even after a move: the returned floor is `index - 1` (6 for
// index 0) and the instance goes to state 3.
int I2dScreens::liftInput(ui::Instance& instance, int widgetIndex) {
  ORIG_ADDR(0x004b00d0);  // HandleLiftFloorGridInput
  ui::Widget& list = ui_.widget(widgetIndex);  // list 0x4e5058, current index at +2
  const uint32_t keys = instance.keys;
  const int old = list.index;
  int s = old;
  if ((keys & kKeyUp) != 0) {
    if (s < 3) s = 6;
    else if (s == 6) s = 4;
    else s -= 3;
  } else if ((keys & kKeyDown) != 0) {
    if (s < 3) s += 3;
    else s = s != 6 ? 6 : 1;
  } else if ((keys & kKeyLeft) != 0) {
    if (s != 6) s = s % 3 == 0 ? s + 2 : s - 1;
  } else if ((keys & kKeyRight) != 0) {
    if (s != 6) s = s % 3 != 2 ? s + 1 : s - 2;
  }
  list.index = s;
  if ((keys & kKeyValidate) != 0) {
    globals_.scriptStateValue = s == 0 ? 6 : s - 1;
    instance.state = 3;
  }
  return old != s ? 1 : 0;
}

void I2dScreens::armTimer(Timer& timer, uint32_t milliseconds, int instanceIndex) {  // `ArmSlotWithValue` (0x42b6a0)
  timer.armed = true;
  timer.elapsed = 0;
  timer.limit = milliseconds;
  timer.target = instanceIndex;
}

void I2dScreens::arm(uint32_t milliseconds, int instanceIndex) { armTimer(closeTimer_, milliseconds, instanceIndex); }  // slot 5

// The last instance released clears the key mask and transitions and, if paused, resumes the player (`ResumeGame`, which
// writes the waiting script's variable).
void I2dScreens::release(size_t index) {
  ORIG_ADDR(0x0042a150);  // ReleaseObjectSlot
  if (instances_[index].startMenu) {
    // `TeardownStartMenuScreen` (0x479f30): `ProcessPoolSlot(0x23)` frees the options helper first, then `ReleaseObjectSlot`.
    for (size_t i = instances_.size(); i-- > 0;) {
      if (instances_[i].helper) {
        eraseInstance(i);
        if (i < index) --index;
      }
    }
  }
  const bool wasPause = instances_[index].pauseMenu;
  if (instances_[index].terminal) terminal_->release(instances_[index]);  // `SetGlobalScriptStateFromMenuFlags`
  if (instances_[index].shop) host_.clearActiveObjectSlot();  // `DestroyActiveObjectSlot` (0x4ae7e0)
  if (instances_[index].multiplan) host_.clearActiveObjectSlot();  // `DestroyScenarObjectSlot` (0x4b02d0), same release
  if (instances_[index].sneak) {
    // `ReleaseCinematicSceneResources` (0x49b610): frees the 0x23 helper first (`ProcessPoolSlot(0x23)`), then
    // `ClearActiveObjectSlot`, then `ReleaseObjectSlot`.
    for (size_t i = instances_.size(); i-- > 0;) {
      if (instances_[i].helper) {
        eraseInstance(i);
        if (i < index) --index;
      }
    }
    sneak_->release(instances_[index]);
  }
  closing_.screen = instances_[index].screen;
  closing_.state = globals_.scriptStateValue;
  closing_.slot = globals_.i2dBitmapSlot;
  ++closing_.count;
  const bool wasActive = instances_[index].active;
  eraseInstance(index);
  if (wasActive && !instances_.empty()) {  // `ReleaseObjectSlot` gives activity back to the previous instance
    for (size_t i = instances_.size(); i-- > 0;) {
      if (!instances_[i].helper) {
        instances_[i].active = true;
        break;
      }
    }
  }
  if (!instances_.empty()) {
    if (wasPause) pauseMenu_->release();  // `RestoreGameplayAfterPause`, after `ReleaseObjectSlot`
    return;
  }
  globals_.inputButtonMask = 0;
  globals_.keyTransitions = 0;
  if (globals_.gamePauseState != 0) host_.resumeGame();
  ++globals_.inputFlushes;  // `FlushInputBuffers`, end of `ReleaseObjectSlot` with no instance left
  if (wasPause) pauseMenu_->release();
}

// Timer slot 0 of `InvokeTimerCallback` (timer table 0x4c3ea0, period 0x1388).
void I2dScreens::showMessage(const std::string& text) {
  ORIG_ADDR(0x0042b660);  // InitializeObjectEntry
  message_.elapsed = 0;
  message_.armed = true;
  message_.text = text.substr(0, 0x7F);  // `strncpy(&DAT_006a4ca0, text, 0x7f)`
}

// Without an instance it does nothing (the time counter keeps its last value, so a screen's first step counts all the
// time since). Otherwise elapsed time advances the armed timers in slot order (5: target instance to state 3; 6: stops;
// 7: carousel throttle); then each active instance gets the new keys (+0x6c) and its class handles them
// (`UpdateObjectInstance`, which does NOTHING while timer 5 or 6 runs: `g_dwObjectUpdateFlags` and `DAT_004c3f9c` are
// their running flags); a state-3 instance is released.
void I2dScreens::update(uint32_t nowMs) {
  ORIG_ADDR(0x00429f40);  // UpdateObjectTimers
  if (instances_.empty()) return;
  int64_t elapsed = static_cast<int64_t>(nowMs) - static_cast<int64_t>(lastTick_);
  if (elapsed < 0) elapsed = 0;
  lastTick_ = nowMs;
  if (message_.armed) {  // slot 0: `TickTimerCallback` then `ToggleTimerBlinkState` (running flag drops on expiry)
    message_.elapsed += static_cast<uint32_t>(elapsed);
    if (kMessageMs <= message_.elapsed) message_.armed = false;
  }
  timers_.tick(static_cast<int32_t>(elapsed));  // slots 1 to 4 (blink, pulses, angle) advance before 5 to 7
  if (closeTimer_.armed) {
    closeTimer_.elapsed += static_cast<uint32_t>(elapsed);
    if (closeTimer_.limit <= closeTimer_.elapsed) {
      closeTimer_.armed = false;  // `FUN_0042b7e0`: timer stops, target instance to state 3
      if (closeTimer_.target >= 0 && closeTimer_.target < static_cast<int>(instances_.size())) instances_[static_cast<size_t>(closeTimer_.target)].state = 3;
    }
  }
  if (freezeTimer_.armed) {  // `TickTimerCallback` then `ToggleTimerBlinkState`: running flag drops on expiry
    freezeTimer_.elapsed += static_cast<uint32_t>(elapsed);
    if (freezeTimer_.limit <= freezeTimer_.elapsed) freezeTimer_.armed = false;
  }
  if (throttle_.running) {  // same: timer 7 stops after 200 ms
    throttle_.elapsed += static_cast<uint32_t>(elapsed);
    if (kThrottleMs <= throttle_.elapsed) throttle_.running = false;
  }
  for (size_t i = 0; i < instances_.size();) {
    Instance& instance = instances_[i];
    if (instance.state == 2 && (instance.sneak || instance.startMenu || instance.pauseMenu || instance.options || instance.videophone || instance.shop || instance.terminal || instance.lock || instance.multiplan || instance.highScore || instance.lift)) {
      // A throttled instance (save carousel) skips the frame while timer 7 runs; otherwise a new key arms it for 200 ms.
      if (instance.throttled) {
        if (throttle_.running) {
          ++i;
          continue;
        }
        if (globals_.keyTransitions != 0) throttle_ = {true, 0};
      }
      // Only the active instance gets the new keys (+0x6C); its class handles them unless a freeze timer runs.
      if (instance.active && !instance.noKeys) {
        instance.keys = globals_.keyTransitions;
        if (!frozen()) ui_.updateInstance(instance);
      }
    }
    if (instance.state == 3 && instance.videophone) {
      const size_t before = instances_.size();
      videophoneTeardown(i);  // every frame while in state 3
      if (instances_.size() == before) ++i;
      continue;
    }
    if (instance.state == 3) {
      release(i);
      continue;
    }
    ++i;
  }
  // `ProcessPoolSlot(id)` requested during the frame (e.g. the Sneak closed by the options screen).
  const std::vector<int> requests = std::exchange(processRequests_, {});
  for (const int screen : requests) {
    for (size_t i = 0; i < instances_.size(); ++i) {
      if (instances_[i].screen == screen && !instances_[i].helper) {
        release(i);
        break;
      }
    }
  }
}

}  // namespace omikron::game

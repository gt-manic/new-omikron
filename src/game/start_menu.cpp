#include "game/start_menu.h"

#include <algorithm>
#include <vector>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// Addresses of the original's static structures (see tools/gen_ui_tables.py).
constexpr uint32_t kClsMain = 0x004cf218, kClsNewGame = 0x004cf280, kClsSaves = 0x004cf2e8, kClsDelete = 0x004cf350, kClsOverwrite = 0x004cf3b8, kClsOptions = 0x004cf420, kClsQuit = 0x004cf488;
constexpr uint32_t kWMainButtons = 0x004ce820, kWNameInput = 0x004ce890, kWNewGameButtons = 0x004ce948, kWCarousel = 0x004cec08, kWSaveButtons = 0x004cea98, kWPreview = 0x004ceb50,
                   kWDeleteButtons = 0x004ced30, kWOverwriteButtons = 0x004cede8, kWQuitButtons = 0x004cef10;
constexpr uint32_t kElCreate = 0x004ce8b0, kElLoad = 0x004ce968, kElSave = 0x004ce9b0, kElDelete = 0x004ce9f8, kElBack = 0x004cea40, kElOverwriteYes = 0x004ced50, kElOverwriteNo = 0x004ced98,
                   kElArrows = 0x004ceb70, kElNoSaves = 0x004cec28, kElTitle = 0x004cefe8;

// Addresses of the original functions the tables point to.
enum Fn : uint32_t {
  kEnterMain = 0x00479f60, kLeaveMain = 0x00479fb0, kEnterNewGame = 0x0047a050, kLeaveNewGame = 0x0047a1e0, kNewGameHandler = 0x0047a230, kCreateNewSave = 0x0047a2b0, kReturnToParent = 0x0047a370,
  kNameInput = 0x0047a390, kEnterSaves = 0x0047a6d0, kLeaveSaves = 0x0047ab30, kSavesNavigation = 0x0047aba0, kLoadSave = 0x0047ac90, kAskDelete = 0x0047ae90, kSavesListInput = 0x0047aec0,
  kEnterDelete = 0x0047b710, kLeaveDelete = 0x0047b790, kEraseSave = 0x0047b800, kEnterOverwrite = 0x0047b850, kLeaveOverwrite = 0x0047b900, kOverwriteYes = 0x0047ba30,
  kSaveButton = 0x004ae060, kSaveToSlot = 0x0047adb0,
  kEnterAdviceList = 0x004ae120, kAdviceRow = 0x004ae220, kReturnToAdviceList = 0x004ae260, kEnterAdviceChosen = 0x004ae3a0, kPayAdvice = 0x004ae480,
  kEnterOptions = 0x0047bb40, kLeaveOptions = 0x0047bb90, kEnterQuit = 0x0047bbb0, kLeaveQuit = 0x0047bbf0, kConfirmQuit = 0x0047bc10,
};

constexpr uint32_t kDisabled = 0x20000004;  // disabled (element or widget)
constexpr uint32_t kHidden = 0x40000001;
constexpr int kNameLimit = 0x14;            // `HandleSaveNameTextInput`: 20 characters at most
constexpr int kScreenStartMenu = 0x1D, kScreenSave = 0x1E;
constexpr uint32_t kClsSaveTop = 0x004e2ed8, kClsNoSaves = 0x004e2fb0, kWSaveTop = 0x004e2950, kWAdviceList = 0x004e2af0, kWAdviceButtons = 0x004e2c18;
// Hints: list 0x004e3018, chosen hint 0x004e3080; hint text panel 0x004e2b10, "This advice will cost you:" 0x004e2c38, rings line
// 0x004e2cf0 (`FormatAdviceRingsText`), text under the list 0x004e2ca8.
constexpr uint32_t kClsAdviceList = 0x004e3018, kClsAdviceChosen = 0x004e3080, kElAdvicePanel = 0x004e2b10, kElAdviceCost = 0x004e2c38, kElAdviceRings = 0x004e2cf0, kElAdviceCancelText = 0x004e2ca8;
constexpr uint32_t kTextShown = 0x40000080;  // render flag the hint pages set and clear on the panel
// `_DAT_004cf004`: text index (+0x1C) of the title element 0x004cefe8, written by each page.
constexpr int kTitleNewGame = 0, kTitleLoadGame = 1, kTitleSaveGame = 0, kTitleOptions = 4, kTitleQuit = 5;
constexpr int kStatSaves = 5;  // `FetchCharacterStatValue(5)`

std::string clip(const std::string& s) { return s.substr(0, 0x20); }  // `strncmp(..., 0x20)`: the first 32 characters

}  // namespace

StartMenu::StartMenu(ui::System& system, Host& host, int& scriptStateValue) : system_(system), host_(host), scriptState_(scriptStateValue) { bindHandlers(); }

int StartMenu::currentWidget(int clsIndex) const {  // GetObjectAnimationClassEntry (0x428f30)
  const ui::Class& c = const_cast<ui::System&>(system_).cls(clsIndex);
  if (c.current < 0 || c.widgets.empty()) return -1;
  return c.widgets[static_cast<size_t>(c.current)];
}

// ---- Save table ----

// The 256 `IAM\GAMES` names; empty table without a file.
bool StartMenu::loadSlots() {
  ORIG_ADDR(0x00408a10);  // LoadGameSlotsTable
  const bool ok = host_.loadSlotNames(slots_);
  for (std::string& n : slots_) n = clip(n);
  host_.loadSlotDetails(details_);
  return ok;
}

// Context of `FormatSaveSlotListText` / `FormatUiListEntryText`: `g_nAnimationClassId` = `selected_`, `INT_00657968` = `sameCount_`,
// `DAT_00657970` = `currentName_`, `INT_0069bda0` = `typed_`.
SlotListView StartMenu::slotListView(int screen, bool overwritePage, int32_t unitsPerHour, std::function<std::string(int)> textLine) const {
  SlotListView v;
  v.screen = screen;
  v.overwritePage = overwritePage;
  v.selected = selected_;
  v.sameCount = sameCount_;
  v.currentName = currentName_;
  v.typedName = typed_;
  v.unitsPerHour = unitsPerHour;
  v.textLine = std::move(textLine);
  v.nthSlot = [this](const std::string& name, int n) -> const SaveSlotDetails* {
    const int slot = nthSlotByName(name, n);
    return slot >= 0 ? &details_[static_cast<size_t>(slot)] : nullptr;
  };
  return v;
}

// Non-empty names, once each.
int StartMenu::countUniqueNames() const {
  ORIG_ADDR(0x00408b50);  // CountUniqueNames
  std::vector<std::string> seen;
  for (const std::string& n : slots_) {
    if (!n.empty() && std::find(seen.begin(), seen.end(), n) == seen.end()) seen.push_back(n);
  }
  return static_cast<int>(seen.size());
}

// Name of rank `rank` among the unique names, in slot order.
std::string StartMenu::uniqueName(int rank) const {
  ORIG_ADDR(0x00408bf0);  // FindUniqueName
  std::vector<std::string> seen;
  for (const std::string& n : slots_) {
    if (!n.empty() && std::find(seen.begin(), seen.end(), n) == seen.end()) seen.push_back(n);
  }
  return rank >= 0 && rank < static_cast<int>(seen.size()) ? seen[static_cast<size_t>(rank)] : std::string();
}

// Slots whose name (32 characters) is `name`.
int StartMenu::countName(const std::string& name) const {
  ORIG_ADDR(0x00408ce0);  // CountDuplicateSaveSlotNames
  int count = 0;
  const std::string key = clip(name);
  for (const std::string& n : slots_) count += n == key ? 1 : 0;
  return count;
}

// Slot of the `n`-th `name` (-1: none; the original then returns a null pointer).
int StartMenu::nthSlotByName(const std::string& name, int n) const {
  ORIG_ADDR(0x00408d20);  // FindNthSaveSlotByName
  int found = 0;
  const std::string key = clip(name);
  for (int i = 0; i < kSlotCount; ++i) {
    if (slots_[static_cast<size_t>(i)] != key) continue;
    if (found == n) return i;
    ++found;
  }
  return -1;
}

int StartMenu::usedSlots() const {  // sum of each unique name's duplicates (`CountDuplicateSaveSlots`, 0x479fd0)
  int total = 0;
  const int unique = countUniqueNames();
  for (int i = 0; i < unique; ++i) total += countName(uniqueName(i));
  return total;
}

// Name `rank` becomes the current name (`DAT_00657970`): `INT_00657968` (saves with it), `INT_00657964` (last index) and `DAT_00657960`.
void StartMenu::selectName(int rank) {
  currentName_ = uniqueName(rank);
  sameCount_ = countName(currentName_);
  maxIndex_ = sameCount_ - 1;
  window_ = sameCount_ + 1;
}

// Page title: the 16-bit write `_DAT_004cf004 = n` (UpdateSaveSlotAvailability 0x47a1ae, UpdateSaveGameScreen 0x47a8ce / 0x47aad0,
// EnterStartMenuOptionsPage 0x47bb53, EnterQuitConfirmPage 0x47bbcf) changes the text index of element 0x004cefe8, which the New
// game, Saves, Options and Quit pages share through widget 0x004cf038; the section stays.
void StartMenu::setTitle(int16_t textIndex) { system_.element(elTitle_).setTextIndex(textIndex); }

// ---- Callbacks ----

void StartMenu::bindHandlers() {
  clsMain_ = cls(kClsMain);
  clsNewGame_ = cls(kClsNewGame);
  clsSaves_ = cls(kClsSaves);
  clsDelete_ = cls(kClsDelete);
  clsOverwrite_ = cls(kClsOverwrite);
  clsOptions_ = cls(kClsOptions);
  clsQuit_ = cls(kClsQuit);
  clsSaveTop_ = cls(kClsSaveTop);
  clsNoSaves_ = cls(kClsNoSaves);
  clsAdviceList_ = cls(kClsAdviceList);
  clsAdviceChosen_ = cls(kClsAdviceChosen);
  elAdvicePanel_ = element(kElAdvicePanel);
  elAdviceCost_ = element(kElAdviceCost);
  elAdviceRings_ = element(kElAdviceRings);
  elAdviceCancelText_ = element(kElAdviceCancelText);
  wSaveTop_ = widget(kWSaveTop);
  wAdviceList_ = widget(kWAdviceList);
  wAdviceButtons_ = widget(kWAdviceButtons);
  wMainButtons_ = widget(kWMainButtons);
  wNameInput_ = widget(kWNameInput);
  wNewGameButtons_ = widget(kWNewGameButtons);
  wCarousel_ = widget(kWCarousel);
  wSaveButtons_ = widget(kWSaveButtons);
  wPreview_ = widget(kWPreview);
  wDeleteButtons_ = widget(kWDeleteButtons);
  wOverwriteButtons_ = widget(kWOverwriteButtons);
  wQuitButtons_ = widget(kWQuitButtons);
  elCreate_ = element(kElCreate);
  elLoad_ = element(kElLoad);
  elSave_ = element(kElSave);
  elDeleteButton_ = element(kElDelete);
  elBack_ = element(kElBack);
  elOverwriteNo_ = element(kElOverwriteNo);
  elArrows_ = element(kElArrows);
  elNoSaves_ = element(kElNoSaves);
  elTitle_ = element(kElTitle);

  ui::System& u = system_;
  // Page slides (`StartDirectionalSlide`, 15 frames, flags 0x40010000): entries arrive at the origin (direction 0), exits leave
  // right (3) or left (4). None writes anything but the page position (`Class::x/y`, see `ui::System::stepPage`).
  constexpr float kSlideFrames = 15.0f;
  constexpr uint32_t kSlideFlags = 0x40010000u;
  const auto slide = [this](int cls, int direction, float frames) { system_.startDirectionalSlide(cls, direction, frames, kSlideFlags); };
  u.bind(kEnterMain, [this, slide](ui::Instance&, int c) {
    enterMainPage();
    slide(c, 0, kSlideFrames);  // EnterStartMenuMainPage
    return 0;
  });
  u.bind(kLeaveMain, [slide](ui::Instance&, int c) {  // LeaveStartMenuMainPage (0x479fb0)
    slide(c, 4, kSlideFrames);
    return 0;
  });
  u.bind(kEnterNewGame, [this, slide](ui::Instance& i, int c) {
    enterNewGamePage(i, c);
    slide(c, 0, kSlideFrames);  // end of UpdateSaveSlotAvailability (0x47a050)
    return 0;
  });
  u.bind(kLeaveNewGame, [this, slide](ui::Instance& i, int c) {
    leaveNewGamePage();
    if (i.nextCls == clsMain_) slide(c, 3, kSlideFrames);  // LeaveNewGamePage (0x47a1e0): depends on the next page
    else if (i.nextCls == clsOverwrite_) slide(c, 4, kSlideFrames);
    return 0;
  });
  u.bind(kNewGameHandler, [this](ui::Instance& i, int c) { return newGameHandler(i, c); });
  u.bind(kCreateNewSave, [this](ui::Instance& i, int) { return createNewSave(i); });
  u.bind(kReturnToParent, [this](ui::Instance& i, int) { return returnToParent(i); });
  u.bind(kNameInput, [this](ui::Instance& i, int) { return nameInput(i); });
  u.bind(kEnterSaves, [this, slide](ui::Instance& i, int c) {
    enterSavesPage(i, c);
    // End of UpdateSaveGameScreen (0x47a6d0; the decompiler mistakes the duration for a counter, the machine code gives it):
    // 15 frames in the menu, zero duration on the save screen, nothing elsewhere.
    if (i.screen == kScreenStartMenu) slide(c, 0, kSlideFrames);
    else if (i.screen == kScreenSave) slide(c, 0, 0.0f);
    return 0;
  });
  u.bind(kLeaveSaves, [this, slide](ui::Instance& i, int c) {
    leaveSavesPage(i);
    if (i.screen == kScreenStartMenu) {  // DispatchSlidingObjectSlide (0x47ab30)
      if (i.nextCls == clsMain_) slide(c, 3, kSlideFrames);
      else if (i.nextCls == clsDelete_) slide(c, 4, kSlideFrames);
    }
    return 0;
  });
  u.bind(kSavesNavigation, [this](ui::Instance& i, int c) { return savesNavigation(i, c); });
  u.bind(kSavesListInput, [this](ui::Instance& i, int w) { return savesListInput(i, w); });
  u.bind(kLoadSave, [this](ui::Instance& i, int) { return loadSelectedSave(i); });
  u.bind(kAskDelete, [this](ui::Instance& i, int) { return askDelete(i); });
  u.bind(kEnterDelete, [this, slide](ui::Instance& i, int c) {
    enterDeletePage(i, c);
    // EnterDeleteConfirmPage (0x47b710): 15 frames in the menu, zero duration on the save screen, nothing elsewhere.
    if (i.screen == kScreenStartMenu) slide(c, 0, kSlideFrames);
    else if (i.screen == kScreenSave) slide(c, 0, 0.0f);
    return 0;
  });
  u.bind(kLeaveDelete, [slide](ui::Instance& i, int c) {  // LeaveDeleteConfirmPage (0x47b790)
    if (i.screen == kScreenStartMenu) slide(c, 3, kSlideFrames);
    return 0;
  });
  u.bind(kEraseSave, [this](ui::Instance& i, int e) { return eraseSelectedSave(i, e); });
  u.bind(kEnterOverwrite, [this, slide](ui::Instance& i, int c) {
    enterOverwritePage(i, c);
    if (i.screen == kScreenStartMenu) slide(c, 0, kSlideFrames);  // EnterOverwriteConfirmPage (0x47b850): like delete
    else if (i.screen == kScreenSave) slide(c, 0, 0.0f);
    return 0;
  });
  u.bind(kLeaveOverwrite, [slide](ui::Instance& i, int c) {  // LeaveOverwriteConfirmPage (0x47b900)
    if (i.screen == kScreenStartMenu) slide(c, 3, kSlideFrames);
    return 0;
  });
  u.bind(kOverwriteYes, [this](ui::Instance& i, int e) { return overwriteConfirmed(i, e); });
  u.bind(kEnterOptions, [this](ui::Instance&, int cls) {
    enterOptionsPage(cls);
    return 0;
  });
  u.bind(kLeaveOptions, [this](ui::Instance&, int cls) {
    ORIG_ADDR(0x0047bb90);  // LeaveStartMenuOptionsPage: the page leaves right in 15 frames
    system_.startDirectionalSlide(cls, 3, 15.0f, 0x40010000u);
    return 0;
  });
  u.bind(kEnterQuit, [this, slide](ui::Instance&, int c) {
    enterQuitPage();
    slide(c, 0, kSlideFrames);  // EnterQuitConfirmPage (0x47bbb0)
    return 0;
  });
  u.bind(kLeaveQuit, [slide](ui::Instance&, int c) {  // LeaveQuitConfirmPage (0x47bbf0)
    slide(c, 3, kSlideFrames);
    return 0;
  });
  u.bind(kConfirmQuit, [this](ui::Instance& i, int) { return confirmQuit(i); });
  u.bind(kSaveButton, [this](ui::Instance& i, int) { return saveButton(i); });
  u.bind(kSaveToSlot, [this](ui::Instance& i, int) { return saveToSelected(i); });
  u.bind(kEnterAdviceList, [this](ui::Instance&, int c) {
    enterAdviceListPage(c);
    return 0;
  });
  u.bind(kEnterAdviceChosen, [this](ui::Instance&, int c) {
    enterAdviceChosenPage(c);
    return 0;
  });
  u.bind(kAdviceRow, [this](ui::Instance& i, int) { return adviceRowActivated(i); });
  u.bind(kReturnToAdviceList, [this](ui::Instance& i, int) { return returnToAdviceList(i); });
  u.bind(kPayAdvice, [this](ui::Instance& i, int) { return payAdvice(i); });
}

// Waiting for a CD drive, the `F1AVNT.CTL` animation file, the cloud surface, the seven pages' entry slides, list positions and
// color are display; the rest is flags on the page buttons, the carousel selection (none) and activating the instance (entering
// the main page). The screen 0x23 instance (`LoadI2DBitmap(0x23)`) is an auxiliary one, never active, created by `I2dScreens`.
void StartMenu::initialize(ui::Instance& inst) {
  ORIG_ADDR(0x00479d10);  // InitializeStartMenuScreen
  ui::System& u = system_;
  screen_ = inst.screen;
  if (inst.screen == kScreenSave) {
    // `InitializeSaveGameScreen` (0x4adfb0): the first page is the three-button one, on Save; three lists lose their render flag
    // 0x200 (display).
    inst.cls = clsSaveTop_;
    u.widget(wSaveTop_).index = 0;
    u.applyObjectFlagsToList(wAdviceList_, 0x40000200, false);
    u.applyObjectFlagsToList(wAdviceButtons_, 0x40000200, false);
    u.applyObjectFlagsToList(wSaveTop_, 0x40000200, false);
    u.element(u.elementAt(0x004e2e68)).layer = 6;  // `DAT_004e2e73 = 6`: layer of the page's image quad (0 in the table)
    u.activate(inst);
    return;
  }
  inst.cls = clsMain_;
  u.applyObjectFlagsToList(wMainButtons_, 0x40000200, false);
  u.applyObjectFlagsToList(wMainButtons_, 0x80000010, true);
  u.applyObjectFlagsToList(wNewGameButtons_, 0x40000200, false);
  u.applyObjectFlagsToList(wSaveButtons_, 0x40000200, false);
  u.applyObjectFlagsToList(wQuitButtons_, 0x40000200, false);
  // Layout (`SetObjectListField0` / `Field6` / `DistributeObjectListField2` / `SetObjectListColor`): the four menu buttons are
  // centered (x = 0, height 40) and spaced 120 + 80 n; Create / Cancel and the confirmations' Yes / No differ in y from the table.
  u.setListHeight(wMainButtons_, 0x28);
  u.setListX(wMainButtons_, 0);
  u.distributeListY(wMainButtons_, 0x78, 0x50);
  u.distributeListY(wNewGameButtons_, 0x104, 0x3C);
  u.setListColor(wPreview_, 0xAA, 0xAA, 0xAA);
  u.distributeListY(wDeleteButtons_, 200, 0x50);
  u.distributeListY(wOverwriteButtons_, 200, 0x50);
  u.distributeListY(wQuitButtons_, 0x104, 0x3C);
  selected_ = -1;
  // The seven zero-duration slides: the main page at the origin, the six others off screen to the right; they arrive only on entry.
  for (const uint32_t address : {kClsMain, kClsNewGame, kClsSaves, kClsOptions, kClsQuit, kClsDelete, kClsOverwrite}) {
    if (const int c = u.classAt(address); c >= 0) u.startDirectionalSlide(c, address == kClsMain ? 0 : 3, 0.0f, 0x40010000u);
  }
  inst.bothPages = true;  // `SetInstanceRenderFlags(instance, 0x48000000, 1)`: the previous page is drawn too during a slide
  u.activate(inst);
}

// The four buttons become enabled and visible again (the slide is display).
void StartMenu::enterMainPage() {
  ORIG_ADDR(0x00479f60);  // EnterStartMenuMainPage
  system_.setObjectSecondaryFlags(wMainButtons_, kDisabled, false);
  system_.setObjectSecondaryFlags(wMainButtons_, kHidden, false);
}

// Entering the New game page: keyboard capture starts, the name is empty. When all 256 slots are taken ("No more saves
// available") the name field and Create are disabled and the focus goes to Back (index 1); otherwise the focus is on the name
// field and the buttons do not wrap (flag 0x80000).
void StartMenu::enterNewGamePage(ui::Instance&, int clsIndex) {
  ORIG_ADDR(0x0047a050);  // UpdateSaveSlotAvailability
  ui::System& u = system_;
  host_.captureChars(true);
  typed_.clear();
  cursor_ = 0;
  int used = 0;
  if (loadSlots()) used = usedSlots();
  ui::Class& c = u.cls(clsIndex);
  if (used == kSlotCount) {
    u.widget(wNewGameButtons_).index = 1;
    c.current = 1;
    u.setObjectSecondaryFlags(wNameInput_, kDisabled, true);
    u.setObjectSecondaryFlags(wNewGameButtons_, 0x20080000, false);
    u.setObjectRenderFlags(elCreate_, kDisabled, true);
  } else {
    u.widget(wNewGameButtons_).index = 0;
    c.current = 0;
    u.setObjectSecondaryFlags(wNameInput_, kDisabled, false);
    u.setObjectSecondaryFlags(wNewGameButtons_, 0x20080000, true);
    u.setObjectRenderFlags(elCreate_, kDisabled, false);
  }
  u.setObjectRenderFlags(elNoSaves_, kHidden, used != kSlotCount);
  setTitle(kTitleNewGame);
}

// Keyboard capture stops (the slide is display).
void StartMenu::leaveNewGamePage() {
  ORIG_ADDR(0x0047a1e0);  // LeaveNewGamePage
  host_.captureChars(false);
}

// New game page handler: down from the name field goes to the buttons; up from Create (when the field is enabled) goes back to it.
int StartMenu::newGameHandler(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0047a230);  // CheckObjectActionAllowed
  ui::System& u = system_;
  const int w = currentWidget(clsIndex);
  if (w == wNameInput_) {
    if ((inst.keys & 8) != 0) {
      u.cls(clsIndex).current = 1;
      return 1;
    }
  } else if (w == wNewGameButtons_) {
    if (u.getObjectSecondaryFlags(wNameInput_, kDisabled) == 0 && u.selectedElement(wNewGameButtons_) == elCreate_ && (inst.keys & 4) != 0) {
      u.cls(clsIndex).current = 0;
      return 1;
    }
  }
  return 0;
}

// The typed name (cut at the cursor) becomes the save name; the save file is created if missing; a name already taken opens the
// overwrite confirmation; otherwise the screen closes with value 1 (new game).
int StartMenu::createNewSave(ui::Instance& inst) {
  ORIG_ADDR(0x0047a2b0);  // CreateNewSaveGame
  if (cursor_ == 0) return 1;
  if (cursor_ < kNameLimit) typed_.resize(static_cast<size_t>(cursor_));
  host_.setNewGameName(typed_);
  int result;
  if (!loadSlots()) {
    host_.createSaveFile();
    result = 0;
  } else if (countName(typed_) == 0) {
    result = findFreeSlot();
  } else {
    system_.switchClass(inst, clsOverwrite_);
    result = -1;
  }
  if (result != -1) {
    inst.state = 3;
    scriptState_ = 1;
  }
  return 1;
}

int StartMenu::returnToParent(ui::Instance& inst) {
  ORIG_ADDR(0x0047a370);  // ReturnSaveMenuToParentClass
  const int parent = system_.cls(inst.cls).parent;
  if (parent >= 0) system_.switchClass(inst, parent);
  return 1;
}

// Name input (21 bytes, 20 characters at most): a typed character is inserted at the cursor, backspace erases the previous one,
// left / right move the cursor, validating a non-empty name moves the focus to the buttons on Create.
int StartMenu::nameInput(ui::Instance& inst) {
  ORIG_ADDR(0x0047a390);  // HandleSaveNameTextInput
  ui::System& u = system_;
  const char c = host_.consumeChar();
  if (c == 0) {
    if ((inst.keys & 1) == 0) {
      if ((inst.keys & 2) == 0) return 0;
      if (cursor_ >= static_cast<int>(typed_.size())) return 0;  // the character under the cursor is the terminating zero
      ++cursor_;
    } else {
      if (cursor_ == 0) return 0;
      --cursor_;
    }
    return 1;
  }
  switch (c) {
    case '\b':
      if (cursor_ == 0) return 0;
      if (cursor_ <= static_cast<int>(typed_.size())) typed_.erase(static_cast<size_t>(cursor_ - 1), 1);
      --cursor_;
      return 1;
    case '\t':
    case '\x1b':
      return 0;
    case '\r':
      if (typed_.empty()) return 0;
      u.widget(wNewGameButtons_).index = 0;
      u.cls(inst.cls).current = 1;
      return 1;
    default:
      if (static_cast<int>(typed_.size()) >= kNameLimit) return 0;
      typed_.insert(static_cast<size_t>(std::min<int>(cursor_, static_cast<int>(typed_.size()))), 1, c);
      ++cursor_;
      return 1;
  }
}

// Entering the save page: the table is reread. Without saves the carousel and Load / Delete are disabled and the focus goes to Back
// (index 3); otherwise the first name is current, the carousel has focus and no save is chosen. Save is hidden, the main menu
// disabled, the parent page is the menu.
void StartMenu::enterSavesPage(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0047a6d0);  // UpdateSaveGameScreen
  ui::System& u = system_;
  uniqueCount_ = 0;
  sameCount_ = 0;
  u.setObjectRenderFlags(elNoSaves_, kHidden, true);
  if (loadSlots()) uniqueCount_ = countUniqueNames();
  ui::Class& c = u.cls(clsIndex);
  if (inst.screen == kScreenStartMenu) {
    if (uniqueCount_ == 0) {
      c.current = 1;
      u.widget(wSaveButtons_).index = 3;
      u.setObjectSecondaryFlags(wCarousel_, kDisabled, true);
      u.setObjectRenderFlags(elLoad_, kDisabled, true);
      u.setObjectRenderFlags(elDeleteButton_, kDisabled, true);
    } else {
      u.widget(wCarousel_).total = 0;
      selectName(0);
      lowBound_ = -1;
      c.current = 0;
      u.widget(wSaveButtons_).index = 0;
      u.setObjectSecondaryFlags(wCarousel_, kDisabled, false);
      u.setObjectRenderFlags(elLoad_, kDisabled, false);
      u.setObjectRenderFlags(elDeleteButton_, kDisabled, false);
      selected_ = -1;
    }
    u.setObjectRenderFlags(elSave_, kDisabled, true);
    u.setObjectRenderFlags(elSave_, kHidden, true);
    u.setObjectRenderFlags(elLoad_, kHidden, false);
    u.setObjectSecondaryFlags(wMainButtons_, kDisabled, true);
    u.setObjectSecondaryFlags(wMainButtons_, kHidden, false);
    c.parent = clsMain_;
    c.f4c = u.cls(clsMain_).f4c;
    u.element(elBack_).child = clsMain_;
    // The three buttons stack right of the preview (y = 266, 326, 386); Delete and Back keep their texts.
    u.element(elLoad_).y = 0x10A;
    u.element(elDeleteButton_).y = 0x146;
    u.element(elBack_).y = 0x182;
    u.element(elDeleteButton_).id = 2;
    u.element(elBack_).id = 9;
    setTitle(kTitleLoadGame);
  } else if (inst.screen == kScreenSave) {
    // Screen 0x1E: the current name is that of the last saves, the carousel stops at "none" (low bound 0), the last index is the
    // free slot after this name's saves (unless all 256 slots are taken) and is chosen at once; Load is disabled and hidden, Save
    // enabled, the main menu disabled.
    currentName_ = clip(host_.saveName());
    if (uniqueCount_ != 0) sameCount_ = countName(currentName_);
    lowBound_ = 0;
    if (usedSlots() == kSlotCount) {
      maxIndex_ = sameCount_ - 1;
      u.setObjectRenderFlags(elNoSaves_, kHidden, false);
    } else {
      maxIndex_ = sameCount_;
    }
    selected_ = maxIndex_;
    window_ = maxIndex_ + 2;
    c.current = 0;
    u.setObjectRenderFlags(elSave_, kDisabled, false);
    u.setObjectRenderFlags(elSave_, kHidden, false);
    u.setObjectRenderFlags(elLoad_, kDisabled, true);
    u.setObjectRenderFlags(elLoad_, kHidden, true);
    u.setObjectRenderFlags(elDeleteButton_, kDisabled, false);
    u.setObjectSecondaryFlags(wCarousel_, kDisabled, false);
    u.setObjectSecondaryFlags(wMainButtons_, kDisabled, true);
    u.setObjectSecondaryFlags(wMainButtons_, kHidden, true);
    c.parent = clsSaveTop_;
    c.f4c = u.cls(clsSaveTop_).f4c;
    u.element(elBack_).child = clsSaveTop_;
    u.element(elSave_).y = 0x10A;  // Save takes Load's place; Delete and Back show texts 11 and 3 of the `Save` table
    u.element(elDeleteButton_).y = 0x146;
    u.element(elBack_).y = 0x182;
    u.element(elDeleteButton_).id = 0xB;
    u.element(elBack_).id = 3;
    setTitle(kTitleSaveGame);
  }
  u.applyObjectFlagsToList(wPreview_, kHidden, true);
}

// Leaving the save page: the instance is no longer throttled and only new key presses count (the slide is display).
void StartMenu::leaveSavesPage(ui::Instance& inst) {
  ORIG_ADDR(0x0047ab30);  // DispatchSlidingObjectSlide
  inst.throttled = false;
  system_.setInputButtons(true);
}

// Save page handler: while the carousel has focus the instance is throttled and the key mask is zero (a held key counts every
// frame, processed every 200 ms); left / right change the focused widget (nothing without a carousel choice), and returning to the
// carousel puts the button cursor back on Load.
int StartMenu::savesNavigation(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0047aba0);  // HandleSaveSlotScreenNavigation
  const int w = currentWidget(clsIndex);
  const bool carousel = w == wCarousel_;
  inst.throttled = carousel;
  system_.setInputButtons(!carousel);
  if (selected_ == -1) return 0;
  if (!system_.moveMenuPageHorizontal(inst, clsIndex)) return 0;
  if (currentWidget(clsIndex) == wCarousel_) {
    if (inst.screen == kScreenStartMenu) system_.widget(wSaveButtons_).index = 0;
    else if (inst.screen == 0x1E) system_.widget(wSaveButtons_).index = 1;
  }
  return 1;
}

// Carousel handler. With no save chosen (start menu) left / right change the player name (the widget counter is the name index);
// up / down pick a save of that name (down after the last returns to "none", up from "none" goes to the last); validating a save
// moves the focus to the buttons. The scroll arrows are display flags.
int StartMenu::savesListInput(ui::Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x0047aec0);  // HandleSaveSlotListInput
  ui::System& u = system_;
  ui::Widget& w = u.widget(widgetIndex);
  u.setObjectRenderFlags(elArrows_, 0x40100000, !(maxIndex_ + 1 < 9 || selected_ < 4));
  u.setObjectRenderFlags(elArrows_, 0x40200000, !(maxIndex_ + 1 < 9 || maxIndex_ - 4 <= selected_));
  if (inst.screen == kScreenStartMenu && selected_ == -1 && uniqueCount_ != 0) {
    if ((inst.keys & 1) != 0) {
      --w.total;
      if (w.total < 0) w.total = uniqueCount_ - 1;
      selectName(w.total);
    } else if ((inst.keys & 2) != 0) {
      ++w.total;
      if (uniqueCount_ <= w.total) w.total = 0;
      selectName(w.total);
    }
  }
  int next;
  if ((inst.keys & 4) != 0) {
    next = maxIndex_;
    if (lowBound_ < selected_) next = selected_ - 1;
  } else if ((inst.keys & 8) != 0) {
    next = lowBound_;
    if (selected_ < maxIndex_) next = selected_ + 1;
  } else {
    if ((inst.keys & 0x10) != 0 && selected_ != -1) {
      u.cls(inst.cls).current = 1;
      if (inst.screen == kScreenStartMenu) u.widget(wSaveButtons_).index = 0;
      else if (inst.screen == 0x1E) u.widget(wSaveButtons_).index = 1;
      return 1;
    }
    return 0;
  }
  selected_ = next;
  u.applyObjectFlagsToList(wPreview_, kHidden, !(next > -1 && next < sameCount_));  // the save preview (`LoadSaveSlotPreview`) is display
  return 1;
}

// Load button: the chosen save's slot will be loaded (`SetPendingScenarioId`), the screen closes with value 0.
int StartMenu::loadSelectedSave(ui::Instance& inst) {
  ORIG_ADDR(0x0047ac90);  // FindScenarioSaveSlotByName
  const int slot = nthSlotByName(currentName_, selected_);
  if (slot >= 0 && !slots_[static_cast<size_t>(slot)].empty()) {
    host_.setPendingScenarioId(slot);
    scriptState_ = 0;
    inst.state = 3;
  }
  return 1;
}

// Delete button: the confirmation, if a save is chosen.
int StartMenu::askDelete(ui::Instance& inst) {
  ORIG_ADDR(0x0047ae90);  // RefreshLoadSlotAnimationClass
  if (selected_ > -1 && selected_ < sameCount_) system_.switchClass(inst, clsDelete_);
  return 0;
}

// The focus is on No (index 1); the page takes its parent's render flags.
void StartMenu::enterDeletePage(ui::Instance&, int clsIndex) {
  ORIG_ADDR(0x0047b710);  // EnterDeleteConfirmPage
  ui::Class& c = system_.cls(clsIndex);
  system_.widget(wDeleteButtons_).index = 1;
  if (c.parent >= 0) c.f4c = system_.cls(c.parent).f4c;
}

// Delete Yes: the chosen slot is erased, the save page (the button's child class) rereads the table.
int StartMenu::eraseSelectedSave(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x0047b800);  // EraseActiveSaveSlot
  if (selected_ > -1) {
    const int slot = nthSlotByName(currentName_, selected_);
    if (slot >= 0) host_.clearSlot(slot);
  }
  const int child = system_.element(elementIndex).child;
  if (child >= 0) system_.switchClass(inst, child);
  return 1;
}

// Both buttons lead back to the New game page (which becomes the parent); the focus is on No (index 1).
void StartMenu::enterOverwritePage(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0047b850);  // EnterOverwriteConfirmPage
  ui::System& u = system_;
  ui::Class& c = u.cls(clsIndex);
  const int back = inst.screen == kScreenSave ? clsSaves_ : clsNewGame_;  // the save page on screen 0x1E
  c.parent = back;
  u.element(element(kElOverwriteYes)).child = back;
  u.element(elOverwriteNo_).child = back;
  u.widget(wOverwriteButtons_).index = 1;
  c.f4c = u.cls(back).f4c;
}

// Overwrite Yes: this name's saves are erased, the screen closes with value 1 (new game); the page still changes (the button's
// child class).
int StartMenu::overwriteConfirmed(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x0047ba30);  // ExecuteSaveGameSlotAction
  if (inst.screen == kScreenStartMenu) {
    host_.clearSlotsByName(typed_);
    inst.state = 3;
    scriptState_ = 1;
  } else if (inst.screen == kScreenSave && selected_ > -1) {  // save over the chosen save
    saveInto(inst, selected_ == sameCount_ ? findFreeSlot() : nthSlotByName(currentName_, selected_));
  }
  const int child = system_.element(elementIndex).child;
  if (child >= 0) system_.switchClass(inst, child);
  return 1;
}

int StartMenu::findFreeSlot() const {  // FindFreeSaveSlot (0x408aa0)
  for (int i = 0; i < kSlotCount; ++i) {
    if (slots_[static_cast<size_t>(i)].empty()) return i;
  }
  return -1;
}

// The active character's stat 5 drops by one when the screen has argument -1 (opened by a script) and it is not zero.
void StartMenu::spendSave(ui::Instance& inst) {
  if (inst.arg != -1) return;
  const int value = host_.characterStat(kStatSaves);
  if (value != 0) host_.setCharacterStat(kStatSaves, value - 1);
}

// Core of `SaveGameSlotByClassId` / `ExecuteSaveGameSlotAction` / `HandleSaveGameCommand` for screen 0x1E: cost, slot write, close.
void StartMenu::saveInto(ui::Instance& inst, int slot) {
  spendSave(inst);
  host_.saveToSlot(slot);
  inst.state = 3;
}

// Save button: an existing save asks for overwrite confirmation; the free slot (last index) or any other entry writes the slot.
int StartMenu::saveToSelected(ui::Instance& inst) {
  ORIG_ADDR(0x0047adb0);  // SaveGameSlotByClassId
  if (selected_ < sameCount_) {
    system_.switchClass(inst, clsOverwrite_);
    return 0;
  }
  if (selected_ != -1) saveInto(inst, selected_ == sameCount_ ? findFreeSlot() : nthSlotByName(currentName_, selected_));
  return 0;
}

// First-page Save button: when the screen costs a save (non-zero argument) and stat 5 is zero, the "no more saves" page; otherwise
// the save page.
int StartMenu::saveButton(ui::Instance& inst) {
  ORIG_ADDR(0x004ae060);  // HandleSaveButtonActivation
  if (inst.arg != 0 && host_.characterStat(kStatSaves) == 0) system_.switchClass(inst, clsNoSaves_);
  else system_.switchClass(inst, clsSaves_);
  return 1;
}

// The chosen hint row gives its object to the text panel (`_DAT_004e2b4c = GetSelectedListEntry(0x004e2af0)->+0x3c`, -1 without
// a hint); an empty list focuses widget 1.
void StartMenu::selectAdvicePanel(int c) {
  ui::System& u = system_;
  const int selected = u.widget(wAdviceList_).total == 0 ? -1 : u.selectedElement(wAdviceList_);
  u.element(elAdvicePanel_).listIndex = selected < 0 ? -1 : u.element(selected).listIndex;
  if (u.widget(wAdviceList_).total == 0) u.cls(c).current = 1;
}

// Reads the hint cost (`ExecuteScenarCommand(AddZoneAndGetVariable)`); the rings line shows text 6 ("Rings: n") at y 400; the hint
// text panel, its section 0 (title) at y 250, and the cost text are visible, text 0x004e2ca8 hidden; the list has five rows and
// shows object list 2 (hint log).
void StartMenu::enterAdviceListPage(int c) {
  ORIG_ADDR(0x004ae120);  // EnterAdviceListPage
  ui::System& u = system_;
  adviceCost_ = host_.addZoneAndGetVariable();
  u.element(elAdviceRings_).setTextIndex(6);
  u.setObjectRenderFlags(elAdvicePanel_, kTextShown, false);
  u.setObjectRenderFlags(elAdvicePanel_, kHidden, false);
  u.element(elAdvicePanel_).setSection(0);
  u.element(elAdvicePanel_).y = 0xfa;
  u.setObjectRenderFlags(elAdviceCost_, kHidden, false);
  u.setObjectRenderFlags(elAdviceRings_, kHidden, false);
  u.element(elAdviceRings_).y = 400;
  u.setObjectRenderFlags(elAdviceCancelText_, kHidden, true);
  u.widget(wAdviceList_).count = 5;
  u.applyObjectListSelectionRender(wAdviceList_, 0, 2);
  selectAdvicePanel(c);
}

// Not enough rings (stat 5 < cost): the rings line shows text 8 ("You don't have enough rings to do that!"); otherwise the chosen
// hint page.
int StartMenu::adviceRowActivated(ui::Instance& inst) {
  ORIG_ADDR(0x004ae220);  // HandleAdviceRowActivation
  if (host_.characterStat(kStatSaves) < adviceCost_) {
    system_.element(elAdviceRings_).setTextIndex(8);
    return 1;
  }
  system_.switchClass(inst, clsAdviceChosen_);
  return 1;
}

// Activating the text panel (after a purchase) returns to the list.
int StartMenu::returnToAdviceList(ui::Instance& inst) {
  ORIG_ADDR(0x004ae260);  // ReturnToAdviceListPage
  system_.switchClass(inst, clsAdviceList_);
  system_.applyObjectListSelectionRender(wAdviceList_, 0, 2);
  return 1;
}

// Pay / Cancel appear; the text panel is hidden (section 0, y 180); the rings line (text 6) moves to y 290; the focus goes to the
// buttons (widget 0), to the list when it is empty.
void StartMenu::enterAdviceChosenPage(int c) {
  ORIG_ADDR(0x004ae3a0);  // EnterAdviceChosenPage
  ui::System& u = system_;
  u.element(elAdviceRings_).setTextIndex(6);
  u.element(elAdvicePanel_).setSection(0);
  u.element(elAdvicePanel_).y = 0xb4;
  u.applyObjectFlagsToList(wAdviceButtons_, kHidden, false);
  u.setObjectRenderFlags(elAdvicePanel_, kTextShown, true);
  u.setObjectRenderFlags(elAdvicePanel_, kHidden, true);
  u.setObjectRenderFlags(elAdviceRings_, kHidden, false);
  u.element(elAdviceRings_).y = 0x122;
  u.widget(wAdviceList_).count = 5;
  u.cls(c).current = 0;
  u.applyObjectListSelectionRender(wAdviceList_, 0, 2);
  selectAdvicePanel(c);
}

// Pay button (`BuyObject` on list 2): if the rings suffice they are debited, the panel shows the hint's section 1 (its text), the
// buttons, rings line and cost text disappear, text 0x004e2ca8 appears and the focus moves to the panel (widget 1 of the current
// page). Otherwise nothing.
int StartMenu::payAdvice(ui::Instance& inst) {
  ORIG_ADDR(0x004ae480);  // ApplyAdviceCostPayment
  ui::System& u = system_;
  if (!host_.buyAdvice(adviceCost_)) return 1;
  u.element(elAdvicePanel_).setSection(1);
  u.applyObjectFlagsToList(wAdviceButtons_, kHidden, true);
  u.setObjectRenderFlags(elAdvicePanel_, kTextShown, true);
  u.setObjectRenderFlags(elAdvicePanel_, kHidden, false);
  u.setObjectRenderFlags(elAdviceRings_, kHidden, true);
  u.setObjectRenderFlags(elAdviceCost_, kHidden, true);
  u.setObjectRenderFlags(elAdviceCancelText_, kHidden, false);
  if (inst.cls >= 0) u.cls(inst.cls).current = 1;
  return 1;
}

// The options screen (0x23) takes the keys (`ActivatePoolSlot(0x23)`); the current page and the options root page slide to the
// origin in 15 frames; `DAT_004cf004 = 4` is the text index of the "Options" title.
void StartMenu::enterOptionsPage(int cls) {
  ORIG_ADDR(0x0047bb40);  // EnterStartMenuOptionsPage
  if (activateOptions) activateOptions();  // `ActivatePoolSlot(0x23)`
  setTitle(kTitleOptions);
  system_.startDirectionalSlide(cls, 0, 15.0f, 0x40010000u);
  if (const int root = system_.classAt(0x004dd438); root >= 0) system_.startDirectionalSlide(root, 0, 15.0f, 0x40010000u);
}

// The focus is on No (index 1).
void StartMenu::enterQuitPage() {
  ORIG_ADDR(0x0047bbb0);  // EnterQuitConfirmPage
  system_.widget(wQuitButtons_).index = 1;
  setTitle(kTitleQuit);
}

int StartMenu::confirmQuit(ui::Instance& inst) {
  ORIG_ADDR(0x0047bc10);  // ConfirmQuitGame
  inst.state = 3;
  host_.quit();
  return 0;
}

}  // namespace omikron::game

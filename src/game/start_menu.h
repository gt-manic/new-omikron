#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "game/save_slot_text.h"
#include "game/ui_objects.h"

namespace omikron::game {

// Start menu (I2D screen `0x1D` "OMK START MENU", task `InitializeStartMenuScreen`, 0x479d10), without display or clouds. Four buttons
// (new game, load, options, quit). Load opens the save list: a carousel of player names (left / right), then that name's saves
// (up / down), then Load / Delete / Back. New game asks for a name (keyboard input). Delete, overwrite and quit confirmations are
// two-button pages. The original drives everything through the `game/ui_objects` tables; this module ports the callbacks (page
// enter / leave, handlers, activations) and the screen's own state (typed name, carousel, chosen save).
// Result for the script (`g_nGlobalScriptStateValue`): 0 when a save is loaded (`g_nPendingScenarioId` gets its slot), 1 for a new game.
// The same pages serve the save screen `0x1E` (task `InitializeSaveGameScreen`, 0x4adfb0): a three-button page (Save, Advice, Back),
// then the save page, where the carousel only shows the current name's saves (that of the last saves, `g_dwSaveHeaderDefaults`) and,
// after the last one, a free slot; saving over an existing one asks for confirmation.
// A save costs one unit of the active character's stat 5 when a script opened the screen (argument -1); without it the "no more
// saves" page shows. Advice opens the hint log (object list 2, five rows); a hint costs rings (`IAM\GLOBAL` +0x48): the chosen
// hint's page offers to pay, then shows its text.
class StartMenu {
 public:
  static constexpr int kSlotCount = 256;

  // What the menu asks of the rest of the game.
  class Host {
   public:
    virtual ~Host() = default;
    // `LoadGameSlotsTable` (0x408a10): names (32 characters at most) of the 256 `IAM\GAMES` slots, empty for a free slot; false
    // without a file (the table is then empty).
    virtual bool loadSlotNames(std::array<std::string, kSlotCount>& names) {
      for (std::string& n : names) n.clear();
      return false;
    }
    // Rest of `LoadGameSlotsTable`: date, time and label of each slot (0x48-byte entry, see `SaveSlotDetails`); nothing without a file.
    virtual void loadSlotDetails(std::array<SaveSlotDetails, kSlotCount>& details) {
      for (SaveSlotDetails& d : details) d = {};
    }
    // `ClearSaveSlot` (0x4090a0) and `ClearSaveSlotsByName` (0x409100): deletes a slot, or all slots of a name.
    virtual void clearSlot(int /*slot*/) {}
    virtual void clearSlotsByName(const std::string& /*name*/) {}
    // `GetSaveHeaderDefaults`: the name offered to saves (the new game's); `WriteSaveGameData`: the file is created if missing.
    virtual void setNewGameName(const std::string& /*name*/) {}
    virtual void createSaveFile() {}
    // `SetPendingScenarioId`: the save the game loads when the screen closes.
    virtual void setPendingScenarioId(int /*slot*/) {}
    // `EnableKeyboardCharCapture` / `DisableKeyboardCharCapture` and `ConsumeCapturedKeyboardChar`: character typed since the last
    // frame (0: none).
    virtual void captureChars(bool /*enable*/) {}
    virtual char consumeChar() { return 0; }
    // `PostQuitMessage` (confirmed Quit) and `ActivatePoolSlot(0x23)` (Options: the options screen takes the keys).
    virtual void quit() {}
    // Save screen: `FetchCharacterStatValue` / `SetCharacterStat` of the active character, `g_dwSaveHeaderDefaults` (offered name),
    // `SaveCurrentGameToSlot` (0x408ef0, writes the slot; `DAT_009103c8` is cleared afterwards).
    virtual int characterStat(int /*stat*/) { return 0; }
    virtual void setCharacterStat(int /*stat*/, int /*value*/) {}
    virtual std::string saveName() { return {}; }
    virtual void saveToSlot(int /*slot*/) {}
    // Save-screen hints: `ExecuteScenarCommand(AddZoneAndGetVariable)` (the area's event script 0x19, then the hint cost variable,
    // `IAM\GLOBAL` +0x48) and `ExecuteScenarCommand(BuyObject, {cost})` on list 2 (hint log): true if the active character's rings
    // (stat 5) suffice, which are then debited.
    virtual int addZoneAndGetVariable() { return 0; }
    virtual bool buyAdvice(int /*cost*/) { return false; }
  };

  // `scriptStateValue` : `g_nGlobalScriptStateValue`.
  StartMenu(ui::System& system, Host& host, int& scriptStateValue);

  // `InitializeStartMenuScreen` (0x479d10, screen 0x1D) or `InitializeSaveGameScreen` (0x4adfb0, screen 0x1E): the first page is the
  // instance's class, which is entered.
  void initialize(ui::Instance& inst);

  // `DAT_006a17c0`: cost of a hint (the text "This advice will cost you: n", `FormatAdviceCostText`).
  int adviceCost() const { return adviceCost_; }
  // `ActivatePoolSlot(0x23)`: Options hands the keys to the options screen (set by `I2dScreens`).
  std::function<void()> activateOptions;

  // Screen state, for tests and the test bench.
  int selected() const { return selected_; }            // `g_nAnimationClassId`: save chosen in the carousel (-1: none)
  int sameNameCount() const { return sameCount_; }      // `INT_00657968`: saves with the current name
  int nameCount() const { return uniqueCount_; }        // `INT_0065796c`: distinct names
  const std::string& currentName() const { return currentName_; }  // `DAT_00657970`
  const std::string& newName() const { return typed_; }            // `INT_0069bda0`: typed name
  int cursor() const { return cursor_; }                           // `INT_00657994`
  int window() const { return window_; }                           // `DAT_00657960`: list entry count (its scrolling)
  int maxIndex() const { return maxIndex_; }                       // `INT_00657964`: last entry
  // `UpdateSaveSlotPreview` (0x47be70): slot whose thumbnail is shown (the current name's chosen save), -1: none.
  int previewSlot() const { return selected_ >= 0 && selected_ < sameCount_ ? nthSlotByName(currentName_, selected_) : -1; }

  // What the save list text provider (`FormatSaveSlotListText`, 0x47bc30) reads: screen, page, chosen index, counters, current name,
  // typed name and slot table. `textLine`: lines of the screen's string table; `unitsPerHour`: `g_dwGameTimeUnitsPerHour`.
  SlotListView slotListView(int screen, bool overwritePage, int32_t unitsPerHour, std::function<std::string(int)> textLine) const;

 private:
  void bindHandlers();
  int cls(uint32_t address) const { return system_.classAt(address); }
  int widget(uint32_t address) const { return system_.widgetAt(address); }
  int element(uint32_t address) const { return system_.elementAt(address); }
  int currentWidget(int cls) const;  // `GetObjectAnimationClassEntry` (0x428f30): focused widget (-1: none)

  // Slot table (`DAT_0069bdc0`) and its queries.
  bool loadSlots();                                // `LoadGameSlotsTable`
  int countUniqueNames() const;                    // `CountUniqueNames` (0x408b50)
  std::string uniqueName(int rank) const;          // name from `FindUniqueName` (0x408bf0)
  int countName(const std::string& name) const;    // `CountDuplicateSaveSlotNames` (0x408ce0)
  int nthSlotByName(const std::string& name, int n) const;  // `FindNthSaveSlotByName` (0x408d20) (-1: none)
  int usedSlots() const;                           // sum of each unique name's duplicates: the occupied slots
  void selectName(int rank);                       // name `rank` becomes the current name (`DAT_00657970`), with its counters

  // Callbacks (see start_menu.cpp).
  void enterMainPage();
  void enterNewGamePage(ui::Instance& inst, int cls);
  void leaveNewGamePage();
  int newGameHandler(ui::Instance& inst, int cls);
  int createNewSave(ui::Instance& inst);
  int returnToParent(ui::Instance& inst);
  int nameInput(ui::Instance& inst);
  void enterSavesPage(ui::Instance& inst, int cls);
  void leaveSavesPage(ui::Instance& inst);
  int savesNavigation(ui::Instance& inst, int cls);
  int savesListInput(ui::Instance& inst, int widget);
  int loadSelectedSave(ui::Instance& inst);
  int askDelete(ui::Instance& inst);
  void enterDeletePage(ui::Instance& inst, int cls);
  int eraseSelectedSave(ui::Instance& inst, int element);
  void enterOverwritePage(ui::Instance& inst, int cls);
  int overwriteConfirmed(ui::Instance& inst, int element);
  void enterOptionsPage(int cls);
  void enterQuitPage();
  void setTitle(int16_t textIndex);
  int confirmQuit(ui::Instance& inst);
  int saveButton(ui::Instance& inst);
  int saveToSelected(ui::Instance& inst);
  // Hint pages (see start_menu.cpp).
  void enterAdviceListPage(int cls);
  void enterAdviceChosenPage(int cls);
  int adviceRowActivated(ui::Instance& inst);
  int returnToAdviceList(ui::Instance& inst);
  int payAdvice(ui::Instance& inst);
  void selectAdvicePanel(int cls);  // `_DAT_004e2b4c`: chosen row's object in the text panel; the empty page focuses widget 1
  int findFreeSlot() const;                 // `FindFreeSaveSlot` (0x408aa0) (-1: none)
  void spendSave(ui::Instance& inst);       // stat 5 drops by one when the screen has argument -1
  void saveInto(ui::Instance& inst, int slot);

  ui::System& system_;
  Host& host_;
  int& scriptState_;
  // Screen indices in the tables (resolved once).
  int clsSaveTop_ = -1, clsNoSaves_ = -1, clsAdviceList_ = -1, clsAdviceChosen_ = -1;
  int elAdvicePanel_ = -1, elAdviceCost_ = -1, elAdviceRings_ = -1, elAdviceCancelText_ = -1;
  int wSaveTop_ = -1, wAdviceList_ = -1, wAdviceButtons_ = -1;
  int clsMain_ = -1, clsNewGame_ = -1, clsSaves_ = -1, clsOptions_ = -1, clsQuit_ = -1, clsDelete_ = -1, clsOverwrite_ = -1;
  int wMainButtons_ = -1, wNameInput_ = -1, wNewGameButtons_ = -1, wCarousel_ = -1, wSaveButtons_ = -1, wPreview_ = -1, wDeleteButtons_ = -1, wOverwriteButtons_ = -1, wQuitButtons_ = -1;
  int elCreate_ = -1, elLoad_ = -1, elSave_ = -1, elDeleteButton_ = -1, elBack_ = -1, elOverwriteNo_ = -1, elArrows_ = -1, elNoSaves_ = -1, elTitle_ = -1;

  int adviceCost_ = 0;  // `DAT_006a17c0`: hint cost in rings, read on entering the list
  std::array<std::string, kSlotCount> slots_;  // names of `DAT_0069bdc0`
  std::array<SaveSlotDetails, kSlotCount> details_;  // their dates, times and labels
  std::string typed_;                          // `INT_0069bda0`: typed name (21 characters at most)
  int cursor_ = 0;                             // `INT_00657994`
  int selected_ = -1;                          // `g_nAnimationClassId`
  int sameCount_ = 0;                          // `INT_00657968`
  int maxIndex_ = 0;                           // `INT_00657964`
  int window_ = 0;                             // `DAT_00657960`
  int lowBound_ = -1;                          // `DAT_00657990`
  int uniqueCount_ = 0;                        // `INT_0065796c`
  std::string currentName_;                    // `DAT_00657970`
  int screen_ = 0x1D;
};

}  // namespace omikron::game

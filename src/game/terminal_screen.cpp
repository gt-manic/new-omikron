#include "game/terminal_screen.h"

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kClsMain = 0x004e4108, kClsDetail = 0x004e4170, kWList = 0x004e3fe0, kElDetail = 0x004e4000;
enum Fn : uint32_t {
  kEnterMain = 0x004af2b0, kEnterDetail = 0x004af2d0, kLeaveDetail = 0x004af2f0, kMoveList = 0x004af300, kEntryAction = 0x004af410
};
constexpr uint32_t kKeyLeft = 0x1, kKeyRight = 0x2, kKeyUp = 0x4, kKeyDown = 0x8;
constexpr uint32_t kTerminalFreezeMs = 7000;  // `InvokeTimerCallback(6, 7000, instance)`: Term and Fsim
constexpr int kScreenTerm = 0x05, kScreenFsim = 0x0B, kScreenMorgue = 0x13;
constexpr int kSlotClose = 5, kSlotFreeze = 6;
// Main-page rows (`+0x1C` text index; `+0x3C` object index, for the archives' four rows and Term): elements `0x004e3c98` +
// 0x48 x rank (ranks 0-4, the 3 x 3 grid's first five cells) and `0x004e3f68` (last row, "quit").
constexpr uint32_t kRowElements[] = {0x004e3c98, 0x004e3ce0, 0x004e3d28, 0x004e3d70, 0x004e3db8, 0x004e3f68};

}  // namespace

TerminalScreen::TerminalScreen(ui::System& system, int& scriptStateValue) : system_(system), scriptState_(scriptStateValue) { bindHandlers(); }

// Screen table "default value" (row `+0x08`, copied to `instance + 4`).
int TerminalScreen::modeOf(int screenId) {
  switch (screenId) {
    case 0x05: return 0;  // Term
    case 0x0B: return 1;  // Fsim
    case 0x13: return 2;  // Morg
    case 0x12: return 3;  // Arch
    case 0x0F: return 4;  // Surv, error
    case 0x10: return 5;  // Surv, kit
    case 0x11: return 6;  // Surv, kit
    default: return -1;
  }
}

int TerminalScreen::selection() const { return system_.widget(wList_).index; }

void TerminalScreen::bindHandlers() {
  clsMain_ = system_.classAt(kClsMain);
  clsDetail_ = system_.classAt(kClsDetail);
  wList_ = system_.widgetAt(kWList);
  elDetail_ = system_.elementAt(kElDetail);
  ui::System& u = system_;
  u.bind(kEnterMain, [this](ui::Instance&, int) {
    ORIG_ADDR(0x004af2b0);  // EnterMainMenuScreen: hides the detail text `0x004e4000`
    system_.setObjectRenderFlags(elDetail_, 0x40000080, false);
    system_.setInputButtons(true);
    return 0;
  });
  u.bind(kEnterDetail, [this](ui::Instance&, int) {
    ORIG_ADDR(0x004af2d0);  // EnterMenuSubScreen: whole text shown (section `_DAT_004e401e` = -1)
    system_.setObjectRenderFlags(elDetail_, 0x40000080, true);
    system_.element(elDetail_).setSection(-1);
    return 0;
  });
  u.bind(kLeaveDetail, [this](ui::Instance&, int) {
    ORIG_ADDR(0x004af2f0);  // LeaveTerminalDetailPage
    system_.setInputButtons(true);
    return 0;
  });
  u.bind(kMoveList, [this](ui::Instance& i, int w) { return moveSelection(i, w); });
  u.bind(kEntryAction, [this](ui::Instance& i, int) { return entryAction(i); });
}

// Also covers `InitializeFightSimScreen` (0x4af130), `InitializeMorgueScreen` (0x4af190), `InitializeArchivesScreen`
// (0x4af200), `InitializeSurvKitScreen` (0x4af000) and `InitializeSurvErrorScreen` (0x4af280). All reset the selection, install
// the main page and activate the instance (`EnterMainMenuScreen`, mask 0x203f). Term clears its two flags; Term and Fsim arm
// timer 6 for 7000 ms first; the morgue restores its last selection (`DAT_0068a604`) AFTER activation.
void TerminalScreen::initialize(ui::Instance& inst, int screenId) {
  ORIG_ADDR(0x004af030);  // InitializeTerminalScreen
  inst.screen = screenId;
  inst.mode = modeOf(screenId);
  // Row text indices. Writes add to the state left by the previous screen; rows not listed keep their values.
  // Ranks 0-4 are the first five rows, 5 is row `0x004e3f68`.
  const auto text = [this](int row, uint32_t id) { system_.element(system_.elementAt(kRowElements[row])).id = id; };
  const auto object = [this](int row, int32_t index) { system_.element(system_.elementAt(kRowElements[row])).listIndex = index; };
  switch (screenId) {
    case kScreenTerm:  // 0x004af030
      for (int row = 0; row < 5; ++row) {
        object(row, row);
        text(row, 5 + static_cast<uint32_t>(row));
      }
      text(5, 10);
      break;
    case kScreenFsim:  // 0x004af130
      text(0, 0);
      text(1, 1);
      text(2, 2);
      text(5, 3);
      break;
    case kScreenMorgue:  // 0x004af190
      for (int row = 0; row < 5; ++row) text(row, static_cast<uint32_t>(row));
      text(5, 5);
      break;
    case 0x12:  // 0x004af200, archives
      for (int row = 0; row < 4; ++row) {
        object(row, 6 + row);
        text(row, static_cast<uint32_t>(row));
      }
      text(5, 4);
      break;
    case 0x0F:  // 0x004af280, Surv, error
      text(5, 0);
      break;
    default:  // 0x004af000, Surv, kit: none
      break;
  }
  if (screenId == kScreenTerm) {
    menuTaskInitialized_ = false;
    menuTaskFlag_ = false;
  }
  if (screenId == kScreenTerm || screenId == kScreenFsim) system_.invokeTimer(kSlotFreeze, kTerminalFreezeMs, inst);
  system_.cls(clsMain_).current = 0;  // `_DAT_004e4120`
  system_.widget(wList_).index = 0;   // `g_wMenuSelectionIndex`
  inst.cls = clsMain_;
  system_.activate(inst);
  if (screenId == kScreenMorgue) system_.widget(wList_).index = lastMorgueChoice_;
}

// Terminal release (`+0x1C` of its screen table row): computes the script value before `ReleaseObjectSlot`.
void TerminalScreen::release(const ui::Instance& inst) {
  ORIG_ADDR(0x004af0e0);  // SetGlobalScriptStateFromMenuFlags
  if (inst.screen != kScreenTerm) return;
  scriptState_ = menuTaskInitialized_ ? (menuTaskFlag_ ? 3 : 2) : (menuTaskFlag_ ? 1 : 0);
}

// Key priority: up, down, left, right. Indices 0-8 form three rows of three; 9 and 10 are two more rows, reached by "down"
// from the third row (9) then from 9 (10). Returns 1 if the selection moved, else examines validation.
int TerminalScreen::moveSelection(ui::Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x004af300);  // MoveMenuListSelection
  ui::Widget& w = system_.widget(widgetIndex);
  const uint32_t keys = inst.keys;
  const int old = w.index;
  int s = old;
  if ((keys & kKeyUp) != 0) {
    if (s == 10) s = 9;
    else if (s == 9) s = 7;
    else if (s / 3 != 0) s -= 3;
  } else if ((keys & kKeyDown) != 0) {
    if (s / 3 == 2) s = 9;
    else if (s == 9) s = 10;
    else if (s != 10) s += 3;
  } else if ((keys & kKeyLeft) != 0) {
    if (s <= 8) s = (s / 3) * 3 + (s + 2) % 3;
  } else if ((keys & kKeyRight) != 0) {
    if (s <= 8) s = (s / 3) * 3 + (s + 1) % 3;
  }
  w.index = s;
  system_.element(elDetail_).setSection(static_cast<int16_t>(s));  // `_DAT_004e401e`: the detail text section follows the row
  if (s != old) return 1;
  return system_.handleMenuElementActivation(inst, widgetIndex);
}

// The decompiler drops the `break`s; the jump table at 0x004af578 confirms them. Returns 1 when the page changes, 0 otherwise.
int TerminalScreen::entryAction(ui::Instance& inst) {
  ORIG_ADDR(0x004af410);  // HandleMenuEntryAction
  const int sel = selection();
  switch (inst.mode) {
    case 0:  // Term
      if (sel < 5) {
        system_.switchClass(inst, clsDetail_);
        system_.elementMaxWidth = 0;
        if (sel == 4) menuTaskFlag_ = true;
        if (sel == 3) menuTaskInitialized_ = true;
        return 1;
      }
      break;
    case 1:  // Fsim
      if (sel < 3) {
        system_.element(system_.selectedElement(wList_)).listIndex = 6;  // highlighted element `+0x3C`: help text index (display)
        system_.playSound(0x1A);  // `PlaySoundByIndex(0x1a)`: arc008
        scriptState_ = sel + 1;
        system_.invokeTimer(kSlotClose, 0x1194, inst);
        return 0;
      }
      break;
    case 2:  // Morg
      if (sel < 5) {
        scriptState_ = sel + 1;
        lastMorgueChoice_ = sel;
        system_.invokeTimer(kSlotClose, 2000, inst);
        return 0;
      }
      break;
    case 3:  // Arch
      if (sel < 4) {
        system_.switchClass(inst, clsDetail_);
        system_.elementMaxWidth = 0;
        if (sel == 2) scriptState_ = 1;
        return 1;
      }
      break;
    case 4:  // Surv, error: cases 4, 6 and 5 fall through in the original
      system_.invokeTimer(kSlotClose, 2000, inst);
      [[fallthrough]];
    case 6:  // Surv, kit
      if (sel == 0) scriptState_ = 1;
      system_.invokeTimer(kSlotClose, 2000, inst);
      [[fallthrough]];
    case 5:  // Surv, kit
      system_.invokeTimer(kSlotClose, 2000, inst);
      break;
    default:
      break;
  }
  return 0;
}

}  // namespace omikron::game

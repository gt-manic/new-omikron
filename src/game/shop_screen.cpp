#include "game/shop_screen.h"

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kClsMain = 0x004e3970, kClsSell = 0x004e3a40, kClsExamine = 0x004e39d8;
constexpr uint32_t kWTabs = 0x004e3370, kWList = 0x004e3640, kWListBar = 0x004e38e0;
constexpr uint32_t kElBuy = 0x004e3240, kElSell = 0x004e3288, kElExamine = 0x004e3900, kElShopTitle = 0x004e37b0;
// Text index of element 0x4e37b0 (`_DAT_004e37cc`, its +0x1C) per shop variant (`instance + 4`, 0 to 9).
constexpr uint32_t kShopTitleText[10] = {10, 0x12, 0xD, 0xF, 0xB, 0x11, 0xC, 0x10, 0xE, 0x13};
enum Fn : uint32_t { kBuyButton = 0x004aed00, kSellButton = 0x004aed30, kExamineButton = 0x004aed60, kRow = 0x004aeaa0, kSellYes = 0x004aec00, kBackToMain = 0x004aece0, kScreenInput = 0x004aee00, kListNavigation = 0x0042aff0 };
constexpr int kStatMoney = 4;
constexpr int kTabClose = 3;
// Message text lines and sounds (`GetTextLineByIndex` / `PlaySoundByIndex` indices).
constexpr int kMsgCannotSell = 7, kMsgCannotCarry = 8, kMsgNotEnoughMoney = 9, kMsgBought = 0x15;
constexpr int kSoundBought = 0x10, kSoundSold = 0x11, kSoundRefused = 0x12;

}  // namespace

ShopScreen::ShopScreen(ui::System& system, Sneak::Host& host) : system_(system), host_(host) { bindHandlers(); }

void ShopScreen::bindHandlers() {
  clsMain_ = cls(kClsMain);
  clsSell_ = cls(kClsSell);
  clsExamine_ = cls(kClsExamine);
  wTabs_ = widget(kWTabs);
  wList_ = widget(kWList);
  wListBar_ = widget(kWListBar);
  elBuy_ = element(kElBuy);
  elSell_ = element(kElSell);
  elExamine_ = element(kElExamine);
  ui::System& u = system_;
  u.bind(kListNavigation, [&u](ui::Instance& i, int w) { return u.handleObjectListNavigation(i, w); });
  u.bind(kRow, [this](ui::Instance& i, int e) { return rowActivation(i, e); });
  for (const uint32_t button : {kBuyButton, kSellButton, kExamineButton}) u.bind(button, [this](ui::Instance& i, int) { return tabButton(i); });
  u.bind(kSellYes, [this](ui::Instance& i, int) { return sellSelected(i); });
  u.bind(kBackToMain, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004aece0);  // ReturnToShopMainPage
    system_.switchClass(i, clsMain_);
    return 1;
  });
  u.bind(kScreenInput, [this](ui::Instance& i, int c) { return screenInput(i, c); });
}

// Focus on the buttons, row 0. The sell-only shop (value 0) hides and disables Buy, shows Sell (selected) and lists the inventory
// (list 0), rows greyed out if the object cannot be sold; the others hide Sell, show Buy and keep the current list (the stock set by
// the script), rows greyed out if the object is already carried.
void ShopScreen::initialize(ui::Instance& inst) {
  ORIG_ADDR(0x004ae540);  // InitializeShopScreen
  ui::System& u = system_;
  u.cls(clsMain_).current = 0;
  u.widget(wList_).index = 0;
  inst.cls = clsMain_;
  if (inst.mode >= 0 && inst.mode < 10) u.element(element(kElShopTitle)).id = kShopTitleText[inst.mode];
  int list;
  if (inst.mode == 0) {
    u.widget(wTabs_).index = 1;
    u.setObjectRenderFlags(elBuy_, 0x40000001, true);
    u.setObjectRenderFlags(elBuy_, 0x20000004, true);
    u.setObjectRenderFlags(elSell_, 0x40000001, false);
    u.setObjectRenderFlags(elSell_, 0x20000004, false);
    u.setObjectSecondaryFlags(wList_, 0x2000c000, true);
    u.setObjectSecondaryFlags(wList_, 0x20020000, false);
    list = 0;
  } else {
    u.widget(wTabs_).index = 0;
    u.setObjectRenderFlags(elSell_, 0x40000001, true);
    u.setObjectRenderFlags(elSell_, 0x20000004, true);
    u.setObjectRenderFlags(elBuy_, 0x40000001, false);
    u.setObjectRenderFlags(elBuy_, 0x20000004, false);
    u.setObjectSecondaryFlags(wList_, 0x2000c000, false);
    u.setObjectSecondaryFlags(wList_, 0x20020000, true);
    list = -1;
  }
  u.applyObjectListSelectionRender(wList_, 0, list);
  // The list and its bar take the active tab button's color (`SetObjectListColor` with bytes +8..+0xA of that element).
  // `FUN_004aed90` (the same recolor on move) is referenced by no table: dead code.
  const int activeTab = u.widget(wTabs_).elements[static_cast<size_t>(u.widget(wTabs_).index)];
  u.copyListColor(wList_, activeTab);
  u.copyListColor(wListBar_, activeTab);
  u.applyObjectFlagsToList(wList_, 0x40000010, true);
  u.applyObjectFlagsToList(wList_, 0x40000200, true);
  u.applyObjectFlagsToList(wList_, 0x40000008, true);
  u.applyObjectFlagsToList(wList_, 0x40300000, false);
  u.activate(inst);
}

// `IsObjectInSceneList` (0x42b3e0) and `CheckObjectTradable` (0x42b360). Status 2 of `IsObjectInList` means "already carried"; of
// `MoveObjectBetweenLists` (kind 10), "the object does not move".
bool ShopScreen::objectAvailable(int object) { return object != -1 && host_.isObjectInList(object).status != 2; }
bool ShopScreen::objectTradable(int object) { return object != -1 && host_.moveObjectBetweenLists(object, 10).status != 2; }

// Buy tab: buys the row's object (an object already carried is refused before the command; a refused command shows "not enough
// money" or "cannot carry" depending on the price). Sell tab: the confirmation page. Examine tab: the examine page.
int ShopScreen::rowActivation(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x004aeaa0);  // ActivateShopObjectRow
  ui::System& u = system_;
  const int side = u.widget(wTabs_).index;
  const int object = u.element(elementIndex).listIndex;
  if (side == 0) {
    if (object != -1) {
      if (!objectAvailable(object)) {
        host_.sound(kSoundRefused);
        return 0;
      }
      if (host_.buyObject(object).status == 2) {
        host_.message(host_.characterStat(kStatMoney) < host_.objectField(object).value ? kMsgNotEnoughMoney : kMsgCannotCarry);
        host_.sound(kSoundRefused);
        return 0;
      }
      u.applyObjectListSelectionRender(wList_, -1, -1);
      host_.message(kMsgBought);
      host_.sound(kSoundBought);
    }
  } else {
    if (side == 1) {
      u.switchClass(inst, clsSell_);
      return 1;
    }
    if (side == 2 && object != -1) {
      u.switchClass(inst, clsExamine_);
      u.element(elExamine_).listIndex = object;
      return 0;
    }
  }
  return 0;
}

// Same for Sell (0x4aed30) and Examine (0x4aed60). On the main page, validating a tab focuses the list when it is not empty.
int ShopScreen::tabButton(ui::Instance& inst) {
  ORIG_ADDR(0x004aed00);  // HandleShopBuyButton
  if (inst.cls == clsMain_ && system_.widget(wList_).total > 0) {
    system_.cls(clsMain_).current = 1;
    return 1;
  }
  return 0;
}

// Confirmation "Yes": the selected object sells if tradable and worth something; the list is redrawn and focus returns to the
// buttons when it is empty; otherwise the "cannot sell" message.
int ShopScreen::sellSelected(ui::Instance& inst) {
  ORIG_ADDR(0x004aec00);  // HandleSellSelectedObject
  ui::System& u = system_;
  const int selected = u.selectedElement(wList_);
  const int object = selected < 0 ? -1 : u.element(selected).listIndex;
  if (object != -1) {
    if (objectTradable(object) && host_.objectField(object).value > 0) {
      if (host_.sellObject(object).status == 1) {
        u.applyObjectListSelectionRender(wList_, -1, -1);
        if (u.widget(wList_).total == 0) u.cls(clsMain_).current = 0;
        host_.sound(kSoundSold);
      } else {
        host_.message(kMsgCannotSell);
      }
    } else {
      host_.message(kMsgCannotSell);
    }
  }
  u.switchClass(inst, clsMain_);
  return 0;
}

// Left / right switch zones (buttons / list), except from the Close button.
int ShopScreen::screenInput(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x004aee00);  // HandleShopScreenInput
  if (system_.cls(clsIndex).current == 0 && system_.widget(wTabs_).index == kTabClose) return 0;
  return system_.moveMenuPageHorizontal(inst, clsIndex) ? 1 : 0;
}

}  // namespace omikron::game

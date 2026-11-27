#pragma once

#include "game/sneak.h"
#include "game/ui_objects.h"

namespace omikron::game {

// Shops (I2D screens 0x14 to 0x1C and 0x20, task `InitializeShopScreen`, classes 0x4e3970 / 0x4e3a40 / 0x4e39d8), without drawing.
// Four buttons (Buy, Sell, Examine, Close) and a scrolling nine-row list: the shop stock (object list 3, set by the script when
// opening the screen) or, for the sell-only shop (screen 0x14, default value 0), the player's inventory (list 0). Buying a row:
// `BuyObject` (refused with status 2 and a reason message if the object is already carried or money is short); selling: the
// confirmation page 0x4e3a40 then `SellObject` (half price); examining: page 0x4e39d8. The close key (0x2000) and "back" close it.
class ShopScreen {
 public:
  ShopScreen(ui::System& system, Sneak::Host& host);

  // `InitializeShopScreen`: `inst.mode` is the screen table default value (0: sell only; 1 to 9: one shop per category).
  void initialize(ui::Instance& inst);

 private:
  void bindHandlers();
  int cls(uint32_t address) const { return system_.classAt(address); }
  int widget(uint32_t address) const { return system_.widgetAt(address); }
  int element(uint32_t address) const { return system_.elementAt(address); }

  int rowActivation(ui::Instance& inst, int elementIndex);  // `ActivateShopObjectRow`
  int tabButton(ui::Instance& inst);                        // `HandleShopBuyButton` / `...SellButton` / `...ExamineButton`
  int sellSelected(ui::Instance& inst);                     // `HandleSellSelectedObject`
  int screenInput(ui::Instance& inst, int clsIndex);        // `HandleShopScreenInput`
  bool objectAvailable(int object);                         // `IsObjectInSceneList` (0x42b3e0)
  bool objectTradable(int object);                          // `CheckObjectTradable` (0x42b360)

  ui::System& system_;
  Sneak::Host& host_;
  int clsMain_ = -1, clsSell_ = -1, clsExamine_ = -1, wTabs_ = -1, wList_ = -1, wListBar_ = -1;
  int elBuy_ = -1, elSell_ = -1, elExamine_ = -1;
};

}  // namespace omikron::game

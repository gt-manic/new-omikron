#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "game/ui_objects.h"

namespace omikron::game {

// The Sneak, the player's pocket assistant (I2D screens `0x09` and `0x07`, task `InitializeSneakDeviceScreen` 0x49b400), minus
// the drawing. Six pages (classes) under a tab bar: Identity, Slider call, Inventory (default), Memory (tips log), Options and
// Quit; under Inventory an object action page (use, combine, examine), under Memory a detail page. The tables live in
// `game/ui_objects`; this module ports their callbacks (page enter / leave, handlers, activations) and the screen state
// (`DAT_00670cb8`, `g_dwListEntryHighlightMode`...).
class Sneak {
 public:
  using Vec3 = std::array<float, 3>;

  // What the Sneak asks of the rest of the game, besides the list commands of `ui::Host`.
  class Host : public ui::Host {
   public:
    // `ExecuteScenarCommand(UseObjectFromList, index)`: status 1 (object goes to the player's hand, Sneak closes), 2 (consumed or refused).
    virtual Reply useObjectFromList(int /*index*/) { return {0, 2}; }
    // `ExecuteScenarCommand(BuyObject / SellObject, {index})`: status 1 (done), 2 (refused: already carried, list full or not
    // enough money), 3 (no current list).
    virtual Reply buyObject(int /*index*/) { return {0, 3}; }
    virtual Reply sellObject(int /*index*/) { return {0, 3}; }
    // `FetchCharacterStatValue(stat)`: active character stat (4: money).
    virtual int characterStat(int /*stat*/) { return 0; }
    // `ExecuteScenarCommand(AddZoneToScene, {zone, slot, ...})`: second half of `LoadObjectIntoScene` (the first is
    // `LoadActiveObjectRecord`). `slot` is the active object slot returned by `LoadActiveObjectRecord` (-1 on status 3); events
    // 4 (examine), 0x14 (use) and 0x19 take the object from their local variable 1 (`GetInventorySlotItem(slot)`).
    virtual void addZoneToScene(int /*zone*/, int /*slot*/) {}
    // `LoadObjectIntoScene` (0x42b420): loads list object `index` as the active object, then raises event `zone` with its slot.
    void loadObjectIntoScene(int index, int zone) {
      if (index == -1) return;
      const Reply r = loadActiveObjectRecord(index);
      addZoneToScene(zone, r.status == 3 ? -1 : r.value);
    }
    // `AttachObjectRecordToPersoRef(g_pPlayerPerso, record)`.
    virtual void attachObjectToPlayer(int /*record*/) {}
    // `CombineObjectPair(first, second)` 0x42b4d0 (`CombineObjects` on two list indices: true when combined); `second` -1:
    // `TryCombineObjects(first)` 0x42b520 (true: the object is the sacred bowl).
    virtual bool combineObjects(int /*first*/, int /*second*/) { return false; }
    // Player position (`g_pPlayerPerso->flPos*`); false without a player.
    virtual bool playerPosition(Vec3& /*out*/) { return false; }
    // `SwitchSceneArea(rank)` 0x40e630: position of destination `rank`; false if none.
    virtual bool destinationPosition(int /*rank*/, Vec3& /*out*/) { return false; }
    // Background image page (class 0x004df190, slider map): `LoadSceneBackgroundImage` 0x49d9e0 reads the base decor name of the
    // active scene ("Anekbah"; empty: no player or scene) and loads `Images\<name>.bmp` (`LoadImageFile`: image id, 0 if missing
    // or undecodable); `FreeSceneBackgroundImage` 0x49db80 frees it.
    virtual std::string activeSceneBaseName() { return {}; }
    virtual int loadSceneBackgroundImage(const std::string& /*baseName*/) { return 0; }
    virtual void freeSceneBackgroundImage(int /*image*/) {}
    // `CallSliderToPosition` 0x452570: true when the slider is on its way.
    virtual bool callSliderToPosition(const Vec3& /*target*/) { return false; }
    // `g_nSceneAreaTransitionId` (0x6a17cc).
    virtual int sceneAreaTransitionId() { return -1; }
    virtual void setSceneAreaTransitionId(int /*id*/) {}
    // `ExecuteScenarCommand(ClearActiveObjectSlot)`.
    virtual void clearActiveObjectSlot() {}
    // `StartCameraFollow(g_pCameraObject, g_pPlayerPerso)`: true if there is a camera object and a player.
    virtual bool startCameraFollow() { return false; }
    // `SeatPlayerInSlider(g_pPlayerPerso)` (0x468fa0).
    virtual void seatPlayerInSlider() {}
    // `EnableCinematicScene` (0x409090), on confirmed "Quit".
    virtual void enableCinematicScene() {}
    // `GetTextLineByIndex(..., line)` + `InvokeTimerCallback(0, -1, ...)`: on-screen message (0x23: cannot combine,
    // 0x2a: cannot call slider).
    virtual void message(int /*line*/) {}
    // Same for the string table of screen `screen` (the instance's; `IAM\HScore` for screen 0x24).
    virtual void screenMessage(int /*screen*/, int line) { message(line); }
    // `PlaySoundByIndex`.
    virtual void sound(int /*index*/) {}
    // `GetObjectTypeCode(object)` (0x42b330).
    virtual int objectTypeCode(int /*object*/) { return 0; }
  };

  Sneak(ui::System& system, Host& host);

  // `ActivatePoolSlot(0x23)`: the Options tab hands the keys to the options screen (set by `I2dScreens`).
  std::function<void()> activateOptions;
  std::function<void(bool hidden)> setOptionsHidden;  // hides screen 0x23's instance (+0x74 bit 0)

  // `InitializeSneakDeviceScreen` (0x49b400): initial page from category `mode` of the screen table (0: Sneak, Inventory;
  // 1: slider, Slider call). The instance gets its classes and is activated.
  void initialize(ui::Instance& inst, int mode);
  // Per-frame class update (state 3 included): `ui::System::updateInstance`.
  // `ReleaseCinematicSceneResources` (0x49b610): screen release (`ClearActiveObjectSlot` command).
  void release(ui::Instance& inst);

  // Screen state.
  int tab() const { return tab_; }
  bool highlightMode() const { return highlightMode_; }
  // `INT_00670be4` / `be8` / `bec`: list indices highlighted by the ongoing combination (-1: none).
  std::array<int, 3> highlightedObjects() const { return {combineBowl_, combineFirst_, combineSecond_}; }

 private:
  void bindHandlers();
  int cls(uint32_t address) const { return system_.classAt(address); }
  int widget(uint32_t address) const { return system_.widgetAt(address); }
  int element(uint32_t address) const { return system_.elementAt(address); }
  // `SetObjectListColor(list, tab color)`: page entries give rows and banner the tab button color (`+8..+0xA` of the element).
  void tintList(int widget, uint32_t tabElement) { system_.copyListColor(widget, element(tabElement)); }

  // Callbacks (see sneak.cpp).
  int confirmObject(ui::Instance& inst, int element);
  int useHighlightedObject(ui::Instance& inst);
  int useObjectById(ui::Instance& inst, int object);
  int combineStart(ui::Instance& inst, int object);
  int previewObject(ui::Instance& inst, int object);
  int sliderCallToPlayer(ui::Instance& inst);
  int sliderTabInput(ui::Instance& inst, int cls);
  void enterSliderTab(ui::Instance& inst, int cls);
  void enterSceneBackground(ui::Instance& inst);
  void enterInventory(ui::Instance& inst, int cls);
  void enterMemoryTab(ui::Instance& inst, int cls);
  void enterUseOnPage();
  void leaveUseOnPage();
  int identityTabInput(ui::Instance& inst, int cls);
  int identitySubTabInput(ui::Instance& inst, int widget);
  int highlightedListObject() const;  // list index of the highlighted object (-1: none)
  int currentWidget(int cls) const;   // `GetObjectAnimationClassEntry` (0x428f30): focused widget (-1: none)

  ui::System& system_;
  Host& host_;
  // Screen indices in the tables, resolved once.
  int clsInventory_ = -1, clsSlider_ = -1, clsIdentity_ = -1, clsMemory_ = -1, clsUseOn_ = -1, clsMemoryDetail_ = -1, clsPreview_ = -1, clsQuit_ = -1;
  int wTabBar_ = -1, wList_ = -1, wButtons_ = -1, wSliderButtons_ = -1, wIdentitySub_ = -1, wQuitButtons_ = -1, wTitleBars_ = -1;
  // `DAT_00670cb8`: list shown by the page (0 inventory, 2 tips log, 4 slider destinations).
  int tab_ = 0;
  // `g_dwListEntryHighlightMode` and the ongoing combination: `INT_00670be4` the sacred bowl when it is the starting object (the
  // combination is then between the next two picks), `INT_00670be8` the first object, `INT_00670bec` the second.
  bool highlightMode_ = false;
  int combineBowl_ = -1, combineFirst_ = -1, combineSecond_ = -1;
  int selectedTip_ = -1;  // `_DAT_004dead4`
};

}  // namespace omikron::game

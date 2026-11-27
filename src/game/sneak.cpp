#include "game/sneak.h"

#include "core/orig_addr.h"
#include "game/area_map.h"

namespace omikron::game {

namespace {

// Addresses of the original's static structures (see tools/gen_ui_tables.py).
constexpr uint32_t kClsIdentity = 0x004ded80, kClsSlider = 0x004dede8, kClsInventory = 0x004dee50, kClsMemory = 0x004def88, kClsQuit = 0x004df0c0, kClsUseOn = 0x004deeb8, kClsMemoryDetail = 0x004deff0,
                   kClsPreview = 0x004def20;
constexpr uint32_t kWTabBar = 0x004de210, kWSliderButtons = 0x004dea08, kWList = 0x004de6f0, kWRingButtons = 0x004de420, kWUseButtons = 0x004de318, kWQuit = 0x004deba0, kWIdentitySub = 0x004de900, kWTitleBars = 0x004dec58;
constexpr uint32_t kElCombineButton = 0x004de278, kElPreviewButton = 0x004de2c0, kElIdentityA = 0x004de810, kElIdentityB = 0x004de858, kElSliderCall = 0x004de920, kElSliderList = 0x004de968,
                   kElSliderCamera = 0x004de9b0, kElMemoryText = 0x004dea98, kElPreviewObject = 0x004de710;
// Tab bar buttons (their color, `+8`, is the one pages give their lists; `g_abOptionsScreenColor` 0x4de0d8 is the Options
// button's) and the page title.
constexpr uint32_t kElTabIdentity = 0x004ddfb0, kElTabSlider = 0x004ddff8, kElTabInventory = 0x004de040, kElTabMemory = 0x004de088, kElTabOptions = 0x004de0d0, kElTabQuit = 0x004de118, kElPageTitle = 0x004dec08;

// Addresses of the original functions named by the tables.
enum Fn : uint32_t {
  kEnterIdentity = 0x0049c100, kIdentityTabInput = 0x0049c1d0, kIdentitySubTabInput = 0x0049c160,
  kEnterSliderTab = 0x0049d170, kSliderExit = 0x0049d320, kSliderTabInput = 0x0049d4d0,
  kEnterInventory = 0x0049b710, kLeaveInventory = 0x0049b800, kMovePageHorizontal = 0x0042a710,
  kEnterMemory = 0x0049d750, kLeaveMemory = 0x0049d860, kMemoryTabInput = 0x0049d8b0,
  kEnterOptions = 0x0049d8f0, kLeaveOptions = 0x0049d940, kOptionsTabInput = 0x0049d960,
  kEnterQuit = 0x0049d980, kEnterUseOn = 0x0049b810, kLeaveUseOn = 0x0049b8a0,
  kEnterMemoryDetail = 0x0049d870, kLeaveMemoryDetail = 0x0049d890, kShowPreview = 0x0049b950, kHidePreview = 0x0049b9e0,
  kMoveListHorizontal = 0x0042a930, kObjectMenuNavigation = 0x0049c050,
  kConfirmObject = 0x0049bc60, kUseHighlighted = 0x0049bea0, kCombineHighlighted = 0x0049bf30, kPreviewHighlighted = 0x0049bff0,
  kEnterSceneBackground = 0x0049d9e0, kLeaveSceneBackground = 0x0049db80,
  kConsumeRing = 0x0049bc30, kEnterBackground = 0x0049bc40, kOpenQuit = 0x0049dbf0, kEnterCinematic = 0x0049dba0, kCancelQuit = 0x0049dbc0,
  kSliderCallToPlayer = 0x0049d400, kSliderFocusList = 0x0049d480, kSliderCameraFollow = 0x0049d4a0,
};

// Background image page: surface blit element (`BlitUiElementSurface`, `+0x3C` = `DAT_004decb4`, the surface) and map element
// (`DrawAreaLocationOverlay`, `+0x3C` = `_DAT_004decfc`, the city).
constexpr uint32_t kElBackgroundImage = 0x004dec78, kElBackgroundMap = 0x004decc0;

constexpr uint32_t kGroup20 = 0x20000004;  // "disabled" (element or widget)
constexpr uint32_t kHidden = 0x40000001;

}  // namespace

// The active scene's decor base name (path and extension stripped: `strrchr('\\')`, length - 4) gives `Images\<name>.bmp`. If it
// loads, it becomes the blit element's surface and the map element's city is the entry of the table at 0x4df1f8 whose
// (uppercase) name matches, else -1. If the file is missing, the page goes back to Inventory (`SwitchObjectClass(instance,
// 0x004dee50)`); the surface is then 0 and the city keeps its value.
void Sneak::enterSceneBackground(ui::Instance& inst) {
  ORIG_ADDR(0x0049d9e0);  // LoadSceneBackgroundImage
  ui::System& u = system_;
  const std::string base = host_.activeSceneBaseName();
  const int image = base.empty() ? 0 : host_.loadSceneBackgroundImage(base);
  u.element(element(kElBackgroundImage)).listIndex = image;
  if (image == 0) {
    u.switchClass(inst, cls(kClsInventory));
    return;
  }
  std::string upper = base;
  for (char& c : upper) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  int zone = -1;
  for (int i = 0; i < ui::kMapZoneCount; ++i) {
    if (upper == ui::kMapZones[i].name) {
      zone = ui::kMapZones[i].id;
      break;
    }
  }
  u.element(element(kElBackgroundMap)).listIndex = zone;
}

Sneak::Sneak(ui::System& system, Host& host) : system_(system), host_(host) { bindHandlers(); }

void Sneak::bindHandlers() {
  clsInventory_ = cls(kClsInventory);
  clsSlider_ = cls(kClsSlider);
  clsIdentity_ = cls(kClsIdentity);
  clsMemory_ = cls(kClsMemory);
  clsUseOn_ = cls(kClsUseOn);
  clsMemoryDetail_ = cls(kClsMemoryDetail);
  clsPreview_ = cls(kClsPreview);
  clsQuit_ = cls(kClsQuit);
  wTabBar_ = widget(kWTabBar);
  wList_ = widget(kWList);
  wButtons_ = widget(kWUseButtons);
  wSliderButtons_ = widget(kWSliderButtons);
  wIdentitySub_ = widget(kWIdentitySub);
  wQuitButtons_ = widget(kWQuit);
  wTitleBars_ = widget(kWTitleBars);

  ui::System& u = system_;
  // Default page handler and list handlers (system functions).
  u.bind(kMovePageHorizontal, [&u](ui::Instance& i, int c) { return u.moveMenuPageHorizontal(i, c) ? 1 : 0; });
  u.bind(kMoveListHorizontal, [&u](ui::Instance& i, int w) { return u.moveMenuListSelectionHorizontal(i, w); });
  u.bind(kObjectMenuNavigation, [this, &u](ui::Instance& i, int w) {
    ORIG_ADDR(0x0049c050);  // HandleObjectMenuNavigation
    if (u.handleObjectListNavigation(i, w) != 1) return 0;
    if (tab_ == 2) selectedTip_ = u.element(u.selectedElement(w)).listIndex;
    return 1;
  });
  // `AdjustUiElementWidthOnInput` (0x42a9a0), the scrolling text widget handler, lives in `ui::System`.

  // Identity.
  u.bind(kEnterIdentity, [this, &u](ui::Instance&, int) {
    ORIG_ADDR(0x0049c100);  // EnterSneakIdentityTab
    u.widget(wIdentitySub_).index = 0;
    u.setObjectRenderFlags(element(kElIdentityA), kHidden, false);
    u.setObjectRenderFlags(element(kElIdentityB), kHidden, true);
    tintList(wTitleBars_, kElTabIdentity);
    return 0;
  });
  u.bind(kIdentitySubTabInput, [this](ui::Instance& i, int w) { return identitySubTabInput(i, w); });
  u.bind(kIdentityTabInput, [this](ui::Instance& i, int c) { return identityTabInput(i, c); });

  // Slider.
  u.bind(kEnterSliderTab, [this](ui::Instance& i, int c) {
    enterSliderTab(i, c);
    return 0;
  });
  u.bind(kSliderExit, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x0049d320);  // AttachCameraToActiveScene (page exit)
    if (i.mode == 1 && (i.keys & (0x2000 | 0x20)) != 0) host_.seatPlayerInSlider();
    return 0;
  });
  u.bind(kSliderTabInput, [this](ui::Instance& i, int c) { return sliderTabInput(i, c); });
  u.bind(kSliderCallToPlayer, [this](ui::Instance& i, int) { return sliderCallToPlayer(i); });
  u.bind(kSliderFocusList, [&u](ui::Instance& i, int) {
    ORIG_ADDR(0x0049d480);  // FocusSneakSliderList
    u.cls(i.cls).current = 2;
    return 1;
  });
  u.bind(kSliderCameraFollow, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x0049d4a0);  // AttachCameraFollowRig
    if (host_.startCameraFollow()) i.state = 3;
    return 0;
  });

  // Inventory.
  u.bind(kEnterInventory, [this](ui::Instance& i, int c) {
    enterInventory(i, c);
    return 0;
  });
  u.bind(kLeaveInventory, [](ui::Instance&, int) { return 0; });
  u.bind(kConfirmObject, [this](ui::Instance& i, int e) { return confirmObject(i, e); });
  u.bind(kUseHighlighted, [this](ui::Instance& i, int) { return useHighlightedObject(i); });
  u.bind(kCombineHighlighted, [this](ui::Instance& i, int) { return combineStart(i, highlightedListObject()); });
  u.bind(kPreviewHighlighted, [this](ui::Instance& i, int) { return previewObject(i, highlightedListObject()); });
  u.bind(kConsumeRing, [](ui::Instance&, int) { return 1; });         // ConsumeRingSpriteActivation (0x49bc30)
  u.bind(kEnterBackground, [this](ui::Instance& i, int) {            // switches to the background image page
    ORIG_ADDR(0x0049bc40);  // EnterSceneBackgroundScreen
    system_.switchClass(i, system_.classAt(0x004df190));
    return 1;
  });
  u.bind(kEnterSceneBackground, [this, &u](ui::Instance& i, int) {
    enterSceneBackground(i);
    return 0;
  });
  u.bind(kLeaveSceneBackground, [this, &u](ui::Instance&, int) {
    ORIG_ADDR(0x0049db80);  // FreeSceneBackgroundImage
    ui::Element& surface = u.element(element(kElBackgroundImage));
    host_.freeSceneBackgroundImage(surface.listIndex);
    surface.listIndex = 0;  // `DAT_004decb4 = 0`
    return 0;
  });
  u.bind(kEnterUseOn, [this](ui::Instance&, int) {
    enterUseOnPage();
    return 0;
  });
  u.bind(kLeaveUseOn, [this](ui::Instance&, int) {
    leaveUseOnPage();
    return 0;
  });
  u.bind(kShowPreview, [this, &u](ui::Instance& i, int) {
    ORIG_ADDR(0x0049b950);  // ShowSelectedObjectPreview
    u.elementMaxWidth = 0;  // `g_nUiElementMaxWidth = 0`: object text starts at the top
    u.setObjectSecondaryFlags(wButtons_, kGroup20, true);
    u.setObjectRenderFlags(element(kElPreviewButton), 0x40000002, true);
    u.cls(clsPreview_).current = 2;
    const int id = highlightedListObject();
    if (id != -1 && host_.objectTypeCode(id) == 5) host_.loadScenarObjectImage(id);  // `LoadScenarObjectImage`
    i.silent = true;  // `SetInstanceRenderFlags(instance, 0x20002000, 1)`: text scrolling is silent
    host_.sound(8);
    return 0;
  });
  u.bind(kHidePreview, [this, &u](ui::Instance& i, int) {
    ORIG_ADDR(0x0049b9e0);  // HideSelectedObjectPreview
    u.setObjectRenderFlags(element(kElPreviewButton), 0x40000002, false);
    host_.freeScenarObjectImage();  // `if (DAT_006a5094 != 0) FreeScenarObjectImage()`
    host_.setInputButtonMask(0x203f);
    i.silent = false;  // `SetInstanceRenderFlags(instance, 0x20002000, 0)`
    host_.sound(9);
    return 0;
  });

  // Memory (tips log).
  u.bind(kEnterMemory, [this](ui::Instance& i, int c) {
    enterMemoryTab(i, c);
    return 0;
  });
  u.bind(kLeaveMemory, [](ui::Instance&, int) { return 0; });
  u.bind(kMemoryTabInput, [this, &u](ui::Instance& i, int c) {
    // Returns the `MoveMenuPageHorizontal` result left in EAX (the decompiler shows `void`).
    ORIG_ADDR(0x0049d8b0);  // HandleSneakMemoryTabInput
    u.setObjectRenderFlags(element(kElMemoryText), kHidden, currentWidget(c) != wList_);
    return u.moveMenuPageHorizontal(i, c) ? 1 : 0;
  });
  u.bind(kEnterMemoryDetail, [&u, this](ui::Instance&, int) {
    ORIG_ADDR(0x0049d870);  // EnterSneakMemoryDetailPage
    u.elementMaxWidth = 0;  // `g_nUiElementMaxWidth = 0`
    u.setObjectRenderFlags(element(kElMemoryText), 0x40400080, true);
    return 0;
  });
  u.bind(kLeaveMemoryDetail, [&u, this](ui::Instance&, int) {
    ORIG_ADDR(0x0049d890);  // LeaveSneakMemoryDetailPage
    u.setObjectRenderFlags(element(kElMemoryText), 0x40400080, false);
    host_.setInputButtonMask(0x203f);
    return 0;
  });

  // Options: screen 0x23's instance gets the keys (`activateOptions`, `I2dScreens::activateSlot`).
  u.bind(kEnterOptions, [this](ui::Instance&, int) {
    ORIG_ADDR(0x0049d8f0);  // EnterSneakOptionsTab
    // `SetInstanceRenderFlags(screen 0x23, 0x40000001, 0)` shows the options instance.
    if (setOptionsHidden) setOptionsHidden(false);
    tintList(wTitleBars_, kElTabOptions);
    system_.setElementColor(element(kElPageTitle), 0, 0, 0);
    return 0;
  });
  u.bind(kLeaveOptions, [this](ui::Instance&, int) {
    ORIG_ADDR(0x0049d940);  // LeaveSneakOptionsTab: hides the options instance again
    if (setOptionsHidden) setOptionsHidden(true);
    return 0;
  });
  u.bind(kOptionsTabInput, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x0049d960);  // HandleSneakOptionsTabInput
    if ((i.keys & 3) == 0) return 0;
    if (activateOptions) activateOptions();  // `ActivatePoolSlot(0x23)`
    return 1;
  });

  // Quit.
  u.bind(kEnterQuit, [this, &u](ui::Instance&, int) {
    ORIG_ADDR(0x0049d980);  // EnterSneakQuitConfirmPage
    u.applyObjectFlagsToList(wQuitButtons_, kHidden, true);
    tintList(wTitleBars_, kElTabQuit);
    u.setElementColor(element(kElPageTitle), 0, 0, 0);
    u.widget(wQuitButtons_).index = 0;
    u.cls(clsQuit_).current = 0;
    return 0;
  });
  u.bind(kOpenQuit, [this, &u](ui::Instance& i, int) {
    ORIG_ADDR(0x0049dbf0);  // OpenSneakQuitConfirm
    u.applyObjectFlagsToList(wQuitButtons_, kHidden, false);
    u.widget(wQuitButtons_).index = 1;
    u.cls(i.cls).current = 1;
    return 0;
  });
  u.bind(kEnterCinematic, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x0049dba0);  // EnterCinematicScene
    host_.enableCinematicScene();
    i.state = 3;
    return 1;
  });
  u.bind(kCancelQuit, [this, &u](ui::Instance& i, int) {
    ORIG_ADDR(0x0049dbc0);  // CancelSneakQuitConfirm
    u.cls(i.cls).current = 0;
    u.applyObjectFlagsToList(wQuitButtons_, kHidden, true);
    return 1;
  });
}

int Sneak::currentWidget(int clsIndex) const {  // `GetObjectAnimationClassEntry` (0x428f30)
  const ui::Class& c = const_cast<ui::System&>(system_).cls(clsIndex);
  if (c.current < 0 || c.widgets.empty()) return -1;
  return c.widgets[static_cast<size_t>(c.current)];
}

int Sneak::highlightedListObject() const {
  const int e = system_.selectedElement(wList_);
  return e < 0 ? -1 : const_cast<ui::System&>(system_).element(e).listIndex;
}

// Mode 2 (videophone) is not ported. Loading the ring, imager and animation scenes (`Host::loadCinematicScenes`) and the image
// of screen 0x23 belong to the display.
void Sneak::initialize(ui::Instance& inst, int mode) {
  ORIG_ADDR(0x0049b400);  // InitializeSneakDeviceScreen
  ui::System& u = system_;
  inst.mode = mode;
  if (mode == 0) {
    u.setObjectSecondaryFlags(wTabBar_, kGroup20, false);
    u.setObjectSecondaryFlags(wTabBar_, kHidden, false);
    inst.cls = clsInventory_;
    u.cls(clsInventory_).current = 3;
    u.widget(wList_).index = 0;
    u.element(u.widget(wList_).elements.front()).listIndex = 0;
    u.widget(wTabBar_).index = 2;
    u.cls(clsSlider_).current = 0;
    highlightMode_ = false;
    host_.loadCinematicScenes();  // `LoadObjectSceneFile` of setek, anneau and imager, `LoadAnimationFile`
    host_.setSceneAreaTransitionId(-1);
  } else if (mode == 1) {
    u.setObjectSecondaryFlags(wTabBar_, kGroup20, true);
    u.setObjectSecondaryFlags(wTabBar_, kHidden, false);
    inst.cls = clsSlider_;
    u.cls(clsSlider_).current = 1;
    u.widget(wTabBar_).index = 1;
    u.widget(wSliderButtons_).index = 1;
  }
  // Nine object list rows every 30 from y = 95 (`DistributeObjectListField2(list, 0x5f, 0x1e)`), then
  // `ApplyObjectFlagsToList(0x40000008, 0)`: underline.
  u.distributeListY(wList_, 0x5F, 0x1E);
  u.applyObjectFlagsToList(wList_, 0x40000008, false);
  u.activate(inst);
}

// The auxiliary instance (screen 0x23) is released before; the screen release (`ReleaseObjectSlot`) follows and gives the
// player back.
void Sneak::release(ui::Instance& inst) {
  ORIG_ADDR(0x0049b610);  // ReleaseCinematicSceneResources
  if (inst.mode == 0) host_.releaseCinematicScenes();  // `ReleaseSceneHandle` of the three scenes, `UnloadAnimationFile`
  host_.clearActiveObjectSlot();
}

// Nine rows, inventory list (list 0); if the focus is on an empty list, it goes back to the tab bar.
void Sneak::enterInventory(ui::Instance&, int clsIndex) {
  ORIG_ADDR(0x0049b710);  // InitializeInventoryMenuScreen
  ui::System& u = system_;
  u.widget(wList_).count = 9;
  tab_ = 0;
  u.applyObjectListSelectionRender(wList_, -1, 0);
  if (currentWidget(clsIndex) == wList_ && u.widget(wList_).total < 1) u.cls(clsIndex).current = 0;
  u.setObjectSecondaryFlags(wList_, kGroup20, false);
  u.setObjectSecondaryFlags(wButtons_, kGroup20, true);
  u.applyObjectFlagsToList(wList_, 0x40300000, false);
  tintList(wList_, kElTabInventory);
  tintList(wButtons_, kElTabInventory);
  tintList(wTitleBars_, kElTabInventory);
}

// Five rows, list 2 (tips log); the focus goes back to the tab bar except when returning from the detail page.
void Sneak::enterMemoryTab(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0049d750);  // EnterSneakMemoryTab
  ui::System& u = system_;
  if (inst.prevCls != clsMemoryDetail_) u.cls(clsIndex).current = 0;
  u.widget(wList_).count = 5;
  tab_ = 2;
  u.applyObjectListSelectionRender(wList_, 0, 2);
  u.applyObjectFlagsToList(wList_, 0x40300000, false);
  const int total = u.widget(wList_).total;
  bool checkEmpty = true;
  if (currentWidget(clsIndex) == wList_) {
    if (total < 1) u.cls(clsIndex).current = 0;
    else checkEmpty = false;
  }
  if (checkEmpty && total == 0) {
    selectedTip_ = -1;
  } else {
    selectedTip_ = u.element(u.selectedElement(wList_)).listIndex;
  }
  u.setObjectRenderFlags(element(kElMemoryText), kHidden, true);
  tintList(wList_, kElTabMemory);
  tintList(wTitleBars_, kElTabMemory);
  u.setElementColor(element(kElPageTitle), 0, 0, 0);
}

// Nine rows; list 4 is the destinations, counted by `CountVisibleObjects` (no `SetObjectListContext` / `GetObjectListCount`).
void Sneak::enterSliderTab(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0049d170);  // EnterSneakSliderTab
  ui::System& u = system_;
  const bool notSliderMode = inst.mode != 1;
  if (notSliderMode) {
    u.widget(wSliderButtons_).index = 0;
    u.setObjectRenderFlags(element(kElSliderCall), kHidden, false);
    u.setObjectRenderFlags(element(kElSliderCall), kGroup20, false);
    u.setObjectRenderFlags(element(kElSliderList), kHidden, true);
    u.setObjectRenderFlags(element(kElSliderList), kGroup20, true);
    u.setObjectRenderFlags(element(kElSliderCamera), kHidden, true);
  } else {
    u.widget(wSliderButtons_).index = 1;
    u.setObjectRenderFlags(element(kElSliderCall), kHidden, true);
    u.setObjectRenderFlags(element(kElSliderCall), kGroup20, true);
    u.setObjectRenderFlags(element(kElSliderList), kHidden, false);
    u.setObjectRenderFlags(element(kElSliderList), kGroup20, false);
    u.setObjectRenderFlags(element(kElSliderCamera), kHidden, false);
  }
  u.setObjectRenderFlags(element(kElSliderCamera), kGroup20, notSliderMode);
  u.setObjectSecondaryFlags(wList_, kGroup20, false);
  u.widget(wList_).count = 9;
  tab_ = 4;
  u.applyObjectListSelectionRender(wList_, 0, 4);
  u.applyObjectFlagsToList(wList_, 0x40300000, false);
  tintList(wList_, kElTabSlider);
  if (currentWidget(clsIndex) == wList_ && u.widget(wList_).total < 1) u.cls(clsIndex).current = 0;
  tintList(wTitleBars_, kElTabSlider);
}

// First block: destination already chosen (screen 7 calls the slider back). Otherwise left / right / up / down move the
// focus between the tab bar (0), the buttons (1) and the list (2).
int Sneak::sliderTabInput(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0049d4d0);  // HandleSneakSliderTabInput
  ui::System& u = system_;
  ui::Class& c = u.cls(clsIndex);
  if (host_.sceneAreaTransitionId() != -1) {
    Vec3 target;
    if (!host_.destinationPosition(host_.sceneAreaTransitionId(), target)) return 0;
    if (!host_.callSliderToPosition(target)) {
      host_.message(0x2a);
      return 0;
    }
    inst.state = 3;
    return 0;
  }
  auto firstFree = [&](int w) {
    const ui::Widget& wd = u.widget(w);
    for (int i = 0; i < wd.count; ++i) {
      if ((u.element(wd.elements[static_cast<size_t>(i)]).f30 & 4) == 0) return i;
    }
    return -1;
  };
  auto lastFree = [&](int w) {
    const ui::Widget& wd = u.widget(w);
    for (int i = wd.count - 1; i >= 0; --i) {
      if ((u.element(wd.elements[static_cast<size_t>(i)]).f30 & 4) == 0) return i;
    }
    return -1;
  };
  auto toTabBar = [&]() {
    if (u.getObjectSecondaryFlags(wTabBar_, kGroup20) != 0) return 0;
    c.current = 0;
    return 1;
  };
  if (c.current == 1) {
    if ((inst.keys & 1) != 0 && u.widget(wSliderButtons_).index == firstFree(wSliderButtons_)) return toTabBar();
    if ((inst.keys & 2) != 0 && u.widget(wSliderButtons_).index == lastFree(wSliderButtons_)) return toTabBar();
    if ((inst.keys & 0xc) != 0 && u.getObjectSecondaryFlags(wList_, kGroup20) == 0) {
      c.current = 2;
      if ((inst.keys & 4) != 0) {
        u.widget(wList_).index = lastFree(wList_);
        return 1;
      }
      if ((inst.keys & 8) != 0) u.widget(wList_).index = firstFree(wList_);
      return 1;
    }
    return 0;
  }
  if (c.current != 2) {
    if ((inst.keys & 3) == 0) return 0;
    if (u.getObjectSecondaryFlags(wSliderButtons_, kGroup20) == 0) {
      c.current = 1;
      return 1;
    }
    return 0;
  }
  bool atEdge;
  if ((inst.keys & 4) != 0) {
    atEdge = u.element(u.selectedElement(wList_)).listIndex == 0;
  } else if ((inst.keys & 8) != 0) {
    atEdge = u.element(u.selectedElement(wList_)).listIndex == u.widget(wList_).total - 1;
  } else {
    if ((inst.keys & 3) == 0) return 0;
    return toTabBar();
  }
  if (atEdge && u.getObjectSecondaryFlags(wSliderButtons_, kGroup20) == 0) {
    c.current = 1;
    return 1;
  }
  return 0;
}

// "Call slider" button: the slider comes to the player.
int Sneak::sliderCallToPlayer(ui::Instance& inst) {
  ORIG_ADDR(0x0049d400);  // CallSliderToPlayer
  Vec3 position;
  if (!host_.playerPosition(position)) return 0;
  if (host_.callSliderToPosition(position)) {
    inst.state = 3;
    return 0;
  }
  host_.message(0x2a);
  return 0;
}

int Sneak::identityTabInput(ui::Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0049c1d0);  // HandleSneakIdentityTabInput
  ui::System& u = system_;
  const int old = u.widget(wIdentitySub_).index;
  ui::Class& c = u.cls(clsIndex);
  if (c.current == 1) {
    if ((old == 0 && (inst.keys & 1) != 0) || (old == 1 && (inst.keys & 2) != 0)) return u.moveMenuPageHorizontal(inst, clsIndex) ? 1 : 0;
    return 0;
  }
  if (!u.moveMenuPageHorizontal(inst, clsIndex)) return 0;
  if (c.current == 1) {
    int& sub = u.widget(wIdentitySub_).index;
    if ((inst.keys & 1) == 0) {
      if ((inst.keys & 2) != 0) sub = 0;
    } else {
      sub = 1;
    }
    if (old != sub) {
      if (sub == 0) {
        u.setObjectRenderFlags(element(kElIdentityA), kHidden, false);
        u.setObjectRenderFlags(element(kElIdentityB), kHidden, true);
      } else if (sub == 1) {
        u.setObjectRenderFlags(element(kElIdentityA), kHidden, true);
        u.setObjectRenderFlags(element(kElIdentityB), kHidden, false);
      }
    }
  }
  return 1;
}

int Sneak::identitySubTabInput(ui::Instance& inst, int w) {
  ORIG_ADDR(0x0049c160);  // HandleSneakIdentitySubTabInput
  ui::System& u = system_;
  if (u.moveMenuListSelectionHorizontal(inst, w) != 1) return 0;
  const int index = u.widget(w).index;
  bool set;
  if (index == 0) {
    u.setObjectRenderFlags(element(kElIdentityA), kHidden, false);
    set = true;
  } else if (index == 1) {
    u.setObjectRenderFlags(element(kElIdentityA), kHidden, true);
    set = false;
  } else {
    return 1;
  }
  u.setObjectRenderFlags(element(kElIdentityB), kHidden, set);
  return 1;
}

// Confirming a row, per tab: 0 opens the object action page (or, in combine mode, picks the second object), 2 the tip detail
// page, 4 calls the slider to the destination.
int Sneak::confirmObject(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x0049bc60);  // HandleObjectMenuConfirm
  ui::System& u = system_;
  const int id = u.element(elementIndex).listIndex;
  if (id == -1) return 0;
  if (tab_ == 0) {
    if (highlightMode_) {
      if (combineFirst_ != -1) {
        combineSecond_ = id;
        if (!host_.combineObjects(combineFirst_, id)) {
          host_.message(0x23);
        } else {
          u.applyObjectListSelectionRender(wList_, -1, -1);
          host_.sound(0xc);
        }
        u.switchClass(inst, clsInventory_);
        u.setObjectRenderFlags(element(kElCombineButton), 0x40000002, false);
        return 0;
      }
      combineFirst_ = id;
      return 0;
    }
    u.switchClass(inst, clsUseOn_);
    return 1;
  }
  if (tab_ == 2) {
    u.switchClass(inst, clsMemoryDetail_);
    return 1;
  }
  if (tab_ != 4) return 0;
  Vec3 position;
  if (inst.mode == 1) {
    if (!host_.destinationPosition(id, position)) return 0;
  } else if (!host_.playerPosition(position)) {
    return 0;
  }
  if (!host_.callSliderToPosition(position)) {
    host_.message(0x2a);
    return 0;
  }
  host_.setSceneAreaTransitionId(id);
  inst.state = 3;
  return 0;
}

// A consumed object (e.g. Medikit) keeps the screen open and returns to Inventory.
int Sneak::useHighlightedObject(ui::Instance& inst) {
  ORIG_ADDR(0x0049bea0);  // HandleHighlightedObjectUse
  ui::System& u = system_;
  const int id = highlightedListObject();
  if (id == -1) return 0;
  host_.loadObjectIntoScene(id, 0x14);
  // `UseObjectAndAttach` (0x42b470)
  bool used = false;
  const ui::Host::Reply reply = host_.useObjectFromList(id);
  if (reply.status == 1) {
    host_.attachObjectToPlayer(reply.value);
    used = true;
  } else {
    host_.sound(0xd);
  }
  u.applyObjectListSelectionRender(wList_, -1, -1);
  if (used) {
    inst.state = 3;
    return 1;
  }
  u.switchClass(inst, clsInventory_);
  if (u.widget(wList_).total == 0) u.cls(clsInventory_).current = 0;
  return 0;
}

int Sneak::combineStart(ui::Instance&, int object) {
  ORIG_ADDR(0x0049bf30);  // HandleHighlightedCombineStart
  ui::System& u = system_;
  if (object == -1) return 0;
  highlightMode_ = true;
  if (!host_.combineObjects(object, -1)) {
    combineBowl_ = -1;
    combineFirst_ = object;
  } else {
    combineFirst_ = -1;
    combineBowl_ = object;
  }
  combineSecond_ = -1;
  u.setObjectSecondaryFlags(wButtons_, kGroup20, true);
  u.setObjectSecondaryFlags(wList_, kGroup20, false);
  u.setObjectRenderFlags(element(kElCombineButton), 0x40000002, true);
  u.applyObjectFlagsToList(wList_, 0x40000008, false);
  u.cls(clsUseOn_).current = 3;
  return 1;
}

int Sneak::previewObject(ui::Instance& inst, int object) {
  ORIG_ADDR(0x0049bff0);  // LoadHighlightedObjectPreview
  if (inst.cls == clsPreview_) return 0;
  if (object == -1) return 0;
  system_.element(element(kElPreviewObject)).listIndex = object;
  system_.switchClass(inst, clsPreview_);
  host_.loadObjectIntoScene(object, 4);  // event 4 (examine) gets the object slot: scripts test the examined object
  return 1;
}

void Sneak::enterUseOnPage() {
  ORIG_ADDR(0x0049b810);  // EnterSneakUseOnPage
  ui::System& u = system_;
  u.setObjectSecondaryFlags(wButtons_, kGroup20, false);
  u.setObjectSecondaryFlags(wTabBar_, kGroup20, true);
  u.setObjectSecondaryFlags(widget(kWRingButtons), kGroup20, true);
  u.setObjectSecondaryFlags(wList_, kGroup20, true);
  u.applyObjectFlagsToList(wList_, 0x40300000, false);
  const int e = u.selectedElement(wList_);
  if (e >= 0) u.setObjectRenderFlags(e, 0x40000008, true);
  u.cls(clsUseOn_).current = 2;
}

void Sneak::leaveUseOnPage() {
  ORIG_ADDR(0x0049b8a0);  // LeaveSneakUseOnPage
  ui::System& u = system_;
  u.setObjectSecondaryFlags(wButtons_, kGroup20, true);
  u.setObjectSecondaryFlags(wTabBar_, kGroup20, false);
  u.setObjectSecondaryFlags(widget(kWRingButtons), kGroup20, false);
  u.setObjectSecondaryFlags(wList_, kGroup20, false);
  u.applyObjectFlagsToList(wButtons_, 0x40000002, false);
  const int e = u.selectedElement(wList_);
  if (e >= 0) u.setObjectRenderFlags(e, 0x40000008, false);
  if (highlightMode_) {
    highlightMode_ = false;
    combineFirst_ = combineBowl_ = combineSecond_ = -1;
  }
}

}  // namespace omikron::game

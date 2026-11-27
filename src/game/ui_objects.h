#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace omikron::game::ui {

// The game's UI object system (I2D screens: Sneak, shops, save...), without display. An INSTANCE (a `g_pObjectPools` slot,
// 31 words) has a current CLASS; a class is a PAGE: a list of WIDGETS (element groups), one of which has the focus (`+0x18`),
// a class handler (`+0x10`) called before the widget's, an enter and an exit. A widget is a list of ELEMENTS (buttons, rows)
// with a current index; each element has three flag words (`+0x30`, `+0x34`, `+0x38`), an activation callback (`+0x28`)
// and a child class (`+0x2C`). The original keeps all this in static memory that the code modifies: the start tables are
// generated (`ui_tables.cpp`) and `System` holds the live copy. Callbacks are keyed by original function address
// (`System::bind`).

// ---- Start tables (ui_tables.cpp) ----
struct ElementDef {
  uint32_t address;
  uint32_t id;        // +0x1C
  uint32_t text;      // +0x20 text provider (display: never called)
  uint32_t type;      // +0x24
  uint32_t activate;  // +0x28 activation callback
  int child;          // +0x2C child class (index), -1: none
  uint32_t f30, f34, f38;
};
struct WidgetDef {
  uint32_t address;
  int count;          // +0x00 element count
  int index;          // +0x02 current index
  uint32_t handler;   // +0x04
  uint32_t w8;        // +0x08
  int firstElement;   // into kWidgetElements
  uint32_t f10, f14;  // +0x10, +0x14 flags
  int total;          // +0x18
};
struct ClassDef {
  uint32_t address;
  int parent;         // +0x00 parent class (index), -1: none
  uint32_t enter, exit, handler;  // +0x04, +0x08, +0x10
  int current;        // +0x18 focused widget
  int count;          // +0x1C widget count
  int firstWidget;    // into kClassWidgets
  uint32_t f48, f4c;  // flags
  uint32_t f50;       // +0x50 remembered list selection (options screen)
};
// Element display (same index as kElementDefs): box in the 640 x 480 frame, color, layer, static text and font.
struct ElementDisplay {
  int16_t x, y, w, h;           // +0x00..+0x06
  uint8_t colorR, colorG, colorB;  // +0x08..+0x0A
  uint8_t layer;                // +0x0B: becomes the text blit priority
  uint32_t preDraw;             // +0x14 pre-draw hook
  const char* staticText;       // +0x18 (null: the +0x20 text provider fills the buffer)
  int16_t section;              // +0x1E: text section `[…]` (-1: whole text)
  uint8_t font;                 // +0x24 (low byte): font code, 0xFF: none
  int16_t litX = 0, litY = 0;   // +0x0C / +0x0E: `DrawClippedQuad` source origin in the instance image when lit
  int16_t dimX = 0, dimY = 0;   // +0x10 / +0x12: same origin when not lit
};
struct ClassDisplay {
  int16_t x, y;                 // +0x54 / +0x56: page position, added to its elements'
  uint32_t drawHook;            // +0x0C
  int tileSet;                  // +0x14: background tile map index in `kClassTiles` (-1: none)
};
// An I2D screen of table 0x004cb640: background image (`I2D\bitmaps\<image>`, null: none), IAM category (string table)
// and instance render function.
struct ScreenAsset {
  int id;
  const char* bitmap;
  const char* category;
  uint32_t renderFn;
  uint32_t flags70, flags74;  // instance flag words (+0x70 / +0x74) on open; 0x08000000 in the second also draws the previous page
  // +0x24..+0x53: the 12 instance sounds (`CopySceneSoundData` copies them to +0x3C; -1: none; `kUiSoundNames` ids).
  // 0: key 0x10 (validate), 1: 0x20 (back), 2: directions (0xF), 3: 0x2000, 4: instance activation, 5: its release; the
  // screens play the others (`PlaySoundByIndex`).
  int32_t sounds[12];
};
// A UI sound: id and file name (`I2D\sounds\<name>.wav`).
struct UiSoundName {
  int32_t id;
  const char* name;
};
extern const UiSoundName kUiSoundNames[];
extern const int kUiSoundNameCount;
// Screen `id` in the table (null: unknown).
const ScreenAsset* screenAsset(int id);
extern const ScreenAsset kScreenAssets[];
extern const int kScreenAssetCount;
extern const int8_t kClassTiles[][80];
extern const ElementDisplay kElementDisplay[];
extern const ClassDisplay kClassDisplay[];
extern const ElementDef kElementDefs[];
extern const int kElementDefCount;
extern const int kWidgetElements[];
extern const WidgetDef kWidgetDefs[];
extern const int kWidgetDefCount;
extern const int kClassWidgets[];
extern const ClassDef kClassDefs[];
extern const int kClassDefCount;

// Classes the engine adds to the original tables (ids `0xE00001xx`, no `Runtime.exe` address): a page copied from an original
// class (widgets, parent, exit, display) with its own enter function. Rebuilt by `System::reset` after the tables.
inline constexpr uint32_t kEngineClassInterfaceEnhancements = 0xE0000100;      // "Interface Enhancement" page, copy of Game (0x004dd570)
inline constexpr uint32_t kEngineEnterInterfaceEnhancements = 0xE0000101;      // its enter
inline constexpr uint32_t kEngineClassJoypadEnhancements = 0xE0000102;  // "Joypad Enhancement", copy of Joypad (0x004dd848)
inline constexpr uint32_t kEngineEnterJoypadEnhancements = 0xE0000103;  // its enter
inline constexpr uint32_t kEngineClassVideoEnhancements = 0xE0000104;  // "Video Enhancement" page, copy of Game (0x004dd570)
inline constexpr uint32_t kEngineEnterVideoEnhancements = 0xE0000105;  // its enter

// ---- Live copy ----
struct Element {
  uint32_t address = 0, id = 0, text = 0, type = 0, activate = 0;  // `id` (+0x1C): text index (low), section (high, +0x1E)
  int16_t section() const { return static_cast<int16_t>(id >> 16); }
  void setTextIndex(int16_t index) { id = (id & 0xFFFF0000u) | static_cast<uint16_t>(index); }  // 16-bit write at +0x1C: section kept
  void setSection(int16_t section) { id = (id & 0xFFFFu) | (static_cast<uint32_t>(static_cast<uint16_t>(section)) << 16); }  // at +0x1E
  int child = -1;
  uint32_t f30 = 0, f34 = 0, f38 = 0;
  int32_t listIndex = 0;  // +0x3C: object index in the list (-1: empty row)
  // Box, color and layer (+0x00 to +0x0B): copied from `kElementDisplay`, then rewritten by pages (list row layout, moved
  // buttons).
  int16_t x = 0, y = 0, w = 0, h = 0;
  uint8_t colorR = 0, colorG = 0, colorB = 0, layer = 0;
  int16_t litX = 0, litY = 0, dimX = 0, dimY = 0;  // +0x0C..+0x12: `DrawClippedQuad` origin (lit / unlit); locks move it
};
struct Widget {
  uint32_t address = 0;
  int count = 0, index = 0;
  uint32_t handler = 0, w8 = 0;
  std::vector<int> elements;
  uint32_t f10 = 0, f14 = 0;
  int total = 0;  // +0x18
};
struct Class {
  uint32_t address = 0;
  int parent = -1;
  uint32_t enter = 0, exit = 0, handler = 0;
  int current = 0;
  std::vector<int> widgets;
  uint32_t f48 = 0, f4c = 0;
  uint32_t f50 = 0;  // +0x50
  int display = -1;  // `kClassDisplay` row (own index; its template's for an engine class)
  // Page tween (`StartObjectMoveTween`): live position (added to its elements'), start, total delta, duration and progress
  // (frames).
  int16_t x = 0, y = 0;                // +0x54 / +0x56 (all static `kClassDisplay` positions are zero)
  int16_t startX = 0, startY = 0;      // +0x58 / +0x5A
  int16_t deltaX = 0, deltaY = 0;      // +0x5C / +0x5E
  float duration = 0, progress = 0;    // +0x60 / +0x64
};

// A UI object pool slot.
struct Instance {
  int screen = -1;        // +0x00 screen id
  int mode = 0;           // +0x04 screen table "default value" (page category)
  int state = 0;          // +0x08 1 init, 2 active, 3 to release
  int cls = -1;           // +0x1C current class
  int prevCls = -1;       // +0x20
  int nextCls = -1;       // +0x24
  uint32_t keys = 0;      // +0x6C new keys
  bool active = true;     // +0x70 bit 0: the instance receiving keys (`ActivatePoolSlot`)
  int arg = -1;           // +0x78: `LoadI2DBitmap` arg 3; save screen: costs one stat 5?
  bool noKeys = false;    // +0x70 bit 8 (`SetInstanceRenderFlags(…, 0x20000008, …)`): no keys nor class turn from `UpdateObjectTimers`
  bool bothPages = false; // +0x74 bit 0x08000000 (`…, 0x48000000, …`): previous page drawn too (page slide)
  bool hidden = false;    // +0x74 bit 0 (`…, 0x40000001, …`): not drawn; cleared by `LoadI2DBitmap`, `ActivatePoolSlot`
  bool silent = false;    // +0x70 bit 0x2000 (`…, 0x20002000, …`): `PlayObjectEventSound` skips key sounds (object previews)
  bool throttled = false; // +0x70 bit 0x200000 (`…, 0x20200000, …`): keys once per 200 ms (timer 7), save carousel
};

// Environment: the scenario commands the system issues (traced with their caller) and the key mask.
class Host {
 public:
  struct Reply {
    int value = 0;
    int status = 3;  // 3: no current list
  };
  virtual ~Host() = default;
  virtual void setObjectListContext(int /*list*/) {}                // `SetObjectListContext`
  virtual Reply objectListCount() { return {}; }                    // `GetObjectListCount`
  virtual Reply loadActiveObjectRecord(int /*index*/) { return {}; }// `LoadActiveObjectRecord`
  virtual Reply objectField(int /*index*/) { return {}; }           // `GetObjectField`
  virtual Reply moveObjectBetweenLists(int /*object*/, int /*kind*/) { return {0, 2}; }  // kind 9: can store, 10: can trade
  virtual Reply isObjectInList(int /*object*/) { return {0, 2}; }   // `IsObjectInList` command
  virtual int countVisibleObjects() { return 0; }                   // `CountVisibleObjects` @ 0x0040e8e0
  virtual void loadScenarObjectImage(int /*index*/) {}              // `LoadScenarObjectImage`: `Images\<name>.BMP` of list object `index`
  virtual void freeScenarObjectImage() {}                           // `FreeScenarObjectImage` @ 0x00478f70
  virtual void loadCinematicScenes() {}                             // `InitializeSneakDeviceScreen` mode 0: spinning objects, `F1AVNT.CTL`
  virtual void releaseCinematicScenes() {}                          // `ReleaseCinematicSceneResources` mode 0
  virtual void setInputButtonMask(uint32_t /*mask*/) {}             // `g_dwInputButtonMask`: the `CharacterGlobals` mask
  virtual uint32_t inputButtonMask() const { return 0; }
};

class System {
 public:
  using Fn = std::function<int(Instance&, int)>;  // (instance, class / widget / element index) -> original result
  // `InvokeTimerCallback(slot, ms, instance)` (0x42b820): arms timer `slot` (5: instance close, 6: input frozen) of `I2dScreens`.
  using TimerFn = std::function<void(int slot, int milliseconds, Instance&)>;

  System();

  void setHost(Host* host) { host_ = host; }
  void setTimerHook(TimerFn hook) { timerHook_ = std::move(hook); }
  // The part of `ActivateObjectInstance` beyond the class enter: `g_dwObjectUpdateFlags &= ~1` stops timer 5 (close); called
  // at the end of `activate`.
  void setActivationHook(std::function<void(Instance&)> hook) { activationHook_ = std::move(hook); }
  // `PlayObjectEventSound` (0x482fe0), at the end of `updateInstance` (sound of the instance's new keys).
  void setEventSoundHook(std::function<void(Instance&)> hook) { eventSoundHook_ = std::move(hook); }
  // `PlaySoundByIndex(id)` (0x482d90): a UI sound the screens play themselves (wired by `I2dScreens`).
  void setSoundHook(std::function<void(int32_t id)> hook) { soundHook_ = std::move(hook); }
  void playSound(int32_t id) {
    if (soundHook_) soundHook_(id);
  }
  void invokeTimer(int slot, int milliseconds, Instance& inst) {
    if (timerHook_) timerHook_(slot, milliseconds, inst);
  }
  // `g_dwInputButtonMask`: 0 outside menus (a held key counts every frame), 0x203f in a menu.
  uint32_t inputButtonMask() const { return host_->inputButtonMask(); }
  // `g_nUiElementMaxWidth` (0x6a5090): scrolling text display width (±8 per up / down in `AdjustUiElementWidthOnInput`,
  // reset by the pages that open it); display only.
  int elementMaxWidth = 0;
  // Resets the tables to their start state (game start).
  void reset();

  // Binds engine code to the original function at `address` (class enter / exit / handler, widget handler, activation callback).
  void bind(uint32_t address, Fn fn) { fns_[address] = std::move(fn); }
  // Callbacks called while unbound (display, sound...): address -> call count.
  const std::map<uint32_t, uint32_t>& unbound() const { return unbound_; }

  // ---- Table access ----
  Class& cls(int index) { return classes_[static_cast<size_t>(index)]; }
  const Class& cls(int index) const { return classes_[static_cast<size_t>(index)]; }
  Widget& widget(int index) { return widgets_[static_cast<size_t>(index)]; }
  const Widget& widget(int index) const { return widgets_[static_cast<size_t>(index)]; }
  Element& element(int index) { return elements_[static_cast<size_t>(index)]; }
  const Element& element(int index) const { return elements_[static_cast<size_t>(index)]; }
  int classAt(uint32_t address) const;
  int widgetAt(uint32_t address) const;
  int elementAt(uint32_t address) const;
  int widgetOf(const Class& c, int slot) const { return c.widgets[static_cast<size_t>(slot)]; }

  // ---- Flags ----
  // The mask group picks the flag word: 0x20000000 -> `+0x30` (element) or `+0x10` (widget), 0x40000000 -> `+0x34` or
  // `+0x14`, 0x80000000 -> `+0x38` (element).
  void setObjectRenderFlags(int element, uint32_t mask, bool set);                // @ 0x00428ff0
  void setObjectSecondaryFlags(int widget, uint32_t mask, bool set);              // @ 0x004290d0
  uint32_t getObjectSecondaryFlags(int widget, uint32_t mask) const;              // @ 0x00429080
  void applyObjectFlagsToList(int widget, uint32_t mask, bool set);               // @ 0x00429140
  uint32_t getRenderFlagBits(const Class& c, uint32_t mask) const;                // @ 0x004291e0
  void setRenderFlagBits(Class& c, uint32_t mask, bool set);                      // @ 0x00429230

  // ---- Page tweens ----
  // `StartObjectMoveTween` (0x478ae0): page `cls` moves to (`x`, `y`) in `duration` frames (0: at once; `flags`: class flags,
  // 0x40010000 for linear motion).
  void startObjectMoveTween(int cls, int16_t x, int16_t y, float duration, uint32_t flags);
  // `StartDirectionalSlide` (0x478bc0): 0 to the origin, 1 / 2 up / down (y = -480 / 480), 3 / 4 right / left (x = 640 / -640),
  // the other coordinate unchanged.
  void startDirectionalSlide(int cls, int direction, float duration, uint32_t flags);
  // Log of requested slides, for tests (null: no logging).
  struct SlideCall {
    uint32_t cls;
    int direction;
    float duration;
    uint32_t flags;
  };
  std::vector<SlideCall>* slideLog = nullptr;
  // Start of `RenderUiElementSubtree` (0x475a50), each drawn frame: the moving page advances one frame.
  void stepPage(int cls, float frameDelta = 1.0f);

  // ---- Page mechanics ----
  // `SwitchObjectClass` (0x42a370): exit the current class, switch, enter.
  void switchClass(Instance& inst, int cls);
  // `ActivateObjectInstance` (0x42a050): enter the current class, state 2.
  void activate(Instance& inst);
  // `UpdateObjectInstance` (0x42a0f0): the class handles `inst.keys`, then exits if the instance goes to state 3.
  void updateInstance(Instance& inst);
  // `UpdateObjectClassState` (0x42a430).
  void updateClassState(Instance& inst, int cls);
  // `MoveMenuElementSelection` (0x42a7e0): moves the widget index (`back` / `forward`: key masks), skips disabled elements
  // (flag 4), validates if the index did not change.
  int moveMenuElementSelection(Instance& inst, int widget, uint32_t back, uint32_t forward);
  // `HandleMenuElementActivation` (0x42a750): the validate key calls the element callback or switches to its child class.
  int handleMenuElementActivation(Instance& inst, int widget);
  // `MoveMenuPageSelection` (0x42a5c0): moves a class focus between widgets (skips disabled widgets and those whose elements
  // are all disabled).
  bool moveMenuPageSelection(Instance& inst, int cls, uint32_t back, uint32_t forward);
  bool moveMenuPageHorizontal(Instance& inst, int cls) { return moveMenuPageSelection(inst, cls, 1, 2); }  // @ 0x0042a710
  bool moveMenuPageVertical(Instance& inst, int cls) { return moveMenuPageSelection(inst, cls, 4, 8); }    // @ 0x0042a6f0
  int moveMenuListSelectionHorizontal(Instance& inst, int widget) { return moveMenuElementSelection(inst, widget, 1, 2); }  // @ 0x0042a930

  // ---- Widget layout (list elements) ----
  // `SetObjectListField0` (0x4295c0, x), `SetObjectListField6` (height), `DistributeObjectListField2` (y: `start`,
  // `start + step`, …), `SetObjectListColor`: write the first `count` elements of the widget.
  void setListX(int widget, int16_t x);
  void setListHeight(int widget, int16_t h);
  void distributeListY(int widget, int16_t start, int16_t step);
  void setListColor(int widget, uint8_t r, uint8_t g, uint8_t b);
  void setElementColor(int element, uint8_t r, uint8_t g, uint8_t b);  // `SetObjectColorRgb` @ 0x004296b0
  void copyListColor(int widget, int fromElement);                      // `SetObjectListColor(widget, element color)`

  // ---- Object lists ----
  // `ApplyObjectListElementRender` (0x42aae0): gives each row its object index (`first` + rank) or -1 and sets its flags.
  void applyObjectListElementRender(int widget, int first);
  // `ApplyObjectListSelectionRender` (0x42add0): picks the list (`list`, -1: unchanged, 4: destinations), counts, places the
  // selection, loads the active record.
  void applyObjectListSelectionRender(int widget, int selected, int list);
  // `HandleObjectListNavigation` (0x42aff0): up / down move the row or scroll the window.
  int handleObjectListNavigation(Instance& inst, int widget);
  // `GetSelectedListEntry` (0x428ef0): selected element of the widget (-1: none).
  int selectedElement(int widget) const;

  // `SetInputButtonMask(enabled)` (0x42b5c0): 0x203f (only new keys count) or 0 (a held key counts every frame).
  void setInputButtons(bool enabled) { host_->setInputButtonMask(enabled ? 0x203f : 0); }

  // Calls the callback at `address` (0: none, result 0); unbound callbacks are counted.
  int call(uint32_t address, Instance& inst, int arg);

 private:
  Host defaultHost_;
  Host* host_ = &defaultHost_;
  TimerFn timerHook_;
  std::function<void(Instance&)> activationHook_;
  std::function<void(Instance&)> eventSoundHook_;
  std::function<void(int32_t)> soundHook_;
  std::vector<Class> classes_;
  std::vector<Widget> widgets_;
  std::vector<Element> elements_;
  std::map<uint32_t, Fn> fns_;
  std::map<uint32_t, uint32_t> unbound_;
};

}  // namespace omikron::game::ui

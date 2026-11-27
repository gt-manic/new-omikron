#include "game/ui_objects.h"

#include <algorithm>

#include "core/orig_addr.h"

namespace omikron::game::ui {

namespace {

constexpr uint32_t kGroup20 = 0x20000000, kGroup40 = 0x40000000, kGroup80 = 0x80000000;
constexpr uint32_t kElementDisabled = 0x4;   // `+0x30` bit 2: skipped by the selection
constexpr uint32_t kElementSwitches = 0x40;  // `+0x30` bit 6: selecting the element switches the page
constexpr uint32_t kWidgetNoWrap = 0x80000;  // `+0x10`: the selection stops at the ends instead of wrapping
constexpr uint32_t kKeyValidate = 0x10, kKeyBack = 0x20, kKeyClose = 0x2000, kKeyUp = 0x4, kKeyDown = 0x8;
constexpr int kGuard = 256;  // Deviation: the original loops forever on a fully disabled widget; we stop

}  // namespace

System::System() {
  reset();
  // `RequestScreenClose` (0x42a990), shared activation callback of the "close" buttons (main menu, pause, shops, save): the
  // instance goes to state 3 (`mov [eax+8], 3`; the decompiler loses the write).
  bind(0x0042a990, [](Instance& inst, int) {
    inst.state = 3;
    return 0;
  });
  // `AdjustUiElementWidthOnInput` (0x42a9a0), handler of scrolling text widgets (terminal and archive detail, two Sneak pages,
  // object preview). The first call, key mask still non-zero, sets it to 0 (a held key then counts every frame) and arms timer
  // 6 for 500 ms (page frozen, `UpdateObjectInstance` does nothing); then up / down set the text width (display) and the
  // validate key examines the widget element.
  bind(0x0042a9a0, [this](Instance& inst, int widgetIndex) {
    if (host_->inputButtonMask() != 0) {
      host_->setInputButtonMask(0);
      invokeTimer(6, 500, inst);
      return 0;
    }
    if ((inst.keys & kKeyUp) != 0) elementMaxWidth -= 8;
    if ((inst.keys & kKeyDown) != 0) elementMaxWidth += 8;
    return handleMenuElementActivation(inst, widgetIndex);
  });
}

void System::reset() {
  elements_.clear();
  widgets_.clear();
  classes_.clear();
  for (int i = 0; i < kElementDefCount; ++i) {
    const ElementDef& d = kElementDefs[i];
    Element e;
    e.address = d.address;
    e.id = d.id;
    e.text = d.text;
    e.type = d.type;
    e.activate = d.activate;
    e.child = d.child;
    e.f30 = d.f30;
    e.f34 = d.f34;
    e.f38 = d.f38;
    const ElementDisplay& display = kElementDisplay[i];
    e.x = display.x;
    e.y = display.y;
    e.w = display.w;
    e.h = display.h;
    e.colorR = display.colorR;
    e.colorG = display.colorG;
    e.colorB = display.colorB;
    e.layer = display.layer;
    e.litX = display.litX;
    e.litY = display.litY;
    e.dimX = display.dimX;
    e.dimY = display.dimY;
    elements_.push_back(e);
  }
  for (int i = 0; i < kWidgetDefCount; ++i) {
    const WidgetDef& d = kWidgetDefs[i];
    Widget w;
    w.address = d.address;
    w.count = d.count;
    w.index = d.index;
    w.handler = d.handler;
    w.w8 = d.w8;
    w.f10 = d.f10;
    w.f14 = d.f14;
    w.total = d.total;
    for (int k = 0; k < d.count; ++k) w.elements.push_back(kWidgetElements[d.firstElement + k]);
    widgets_.push_back(std::move(w));
  }
  for (int i = 0; i < kClassDefCount; ++i) {
    const ClassDef& d = kClassDefs[i];
    Class c;
    c.address = d.address;
    c.parent = d.parent;
    c.enter = d.enter;
    c.exit = d.exit;
    c.handler = d.handler;
    c.current = d.current;
    c.f48 = d.f48;
    c.f4c = d.f4c;
    c.f50 = d.f50;
    for (int k = 0; k < d.count; ++k) c.widgets.push_back(kClassWidgets[d.firstWidget + k]);
    c.display = i;
    classes_.push_back(std::move(c));
  }
  // Engine classes: copies of original pages (see `kEngineClassInterfaceEnhancements`).
  struct EngineClass {
    uint32_t address, modelAddress, enter, parentAddress;  // `parentAddress` 0: the template's parent
  };
  for (const EngineClass& extra : {EngineClass{kEngineClassInterfaceEnhancements, 0x004dd570, kEngineEnterInterfaceEnhancements, 0},
                                   EngineClass{kEngineClassJoypadEnhancements, 0x004dd848, kEngineEnterJoypadEnhancements, 0x004dd438},
                                   EngineClass{kEngineClassVideoEnhancements, 0x004dd570, kEngineEnterVideoEnhancements, 0}}) {
    const int model = classAt(extra.modelAddress);
    if (model < 0) continue;
    Class c = classes_[static_cast<size_t>(model)];
    c.address = extra.address;
    c.enter = extra.enter;
    if (extra.parentAddress != 0) c.parent = classAt(extra.parentAddress);
    classes_.push_back(std::move(c));
  }
}

int System::classAt(uint32_t address) const {
  for (size_t i = 0; i < classes_.size(); ++i) {
    if (classes_[i].address == address) return static_cast<int>(i);
  }
  return -1;
}
int System::widgetAt(uint32_t address) const {
  for (size_t i = 0; i < widgets_.size(); ++i) {
    if (widgets_[i].address == address) return static_cast<int>(i);
  }
  return -1;
}
int System::elementAt(uint32_t address) const {
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (elements_[i].address == address) return static_cast<int>(i);
  }
  return -1;
}

int System::call(uint32_t address, Instance& inst, int arg) {
  if (address == 0) return 0;
  const auto it = fns_.find(address);
  if (it == fns_.end()) {
    ++unbound_[address];
    return 0;
  }
  return it->second(inst, arg);
}

// ---- Flags ----

namespace {
uint32_t& elementWord(Element& e, uint32_t mask) { return (mask & kGroup20) != 0 ? e.f30 : (mask & kGroup40) != 0 ? e.f34 : e.f38; }
}  // namespace

// The mask group picks the word: 0x20000000 -> +0x30, 0x40000000 -> +0x34, 0x80000000 -> +0x38; group bits are not copied.
void System::setObjectRenderFlags(int element, uint32_t mask, bool set) {
  ORIG_ADDR(0x00428ff0);  // SetObjectRenderFlags
  if ((mask & (kGroup20 | kGroup40 | kGroup80)) == 0) return;
  uint32_t& word = elementWord(this->element(element), mask);
  const uint32_t bits = (mask & kGroup20) != 0 ? (mask & ~kGroup20) : (mask & kGroup40) != 0 ? (mask & ~kGroup40) : (mask & ~kGroup80);
  word = set ? (word | bits) : (word & ~bits);
}

// Widget flags: 0x20000000 -> +0x10, 0x40000000 -> +0x14.
void System::setObjectSecondaryFlags(int widget, uint32_t mask, bool set) {
  ORIG_ADDR(0x004290d0);  // SetObjectSecondaryFlags
  Widget& w = this->widget(widget);
  if ((mask & kGroup20) != 0) {
    const uint32_t bits = mask & ~kGroup20;
    w.f10 = set ? (w.f10 | bits) : (w.f10 & ~bits);
  } else if ((mask & kGroup40) != 0) {
    const uint32_t bits = mask & ~kGroup40;
    w.f14 = set ? (w.f14 | bits) : (w.f14 & ~bits);
  }
}

uint32_t System::getObjectSecondaryFlags(int widget, uint32_t mask) const {  // ORIG_ADDR(0x00429080)
  const Widget& w = widgets_[static_cast<size_t>(widget)];
  if ((mask & kGroup20) != 0) return w.f10 & mask & ~kGroup20;
  if ((mask & kGroup40) != 0) return w.f14 & mask & ~kGroup40;
  return 0;
}

void System::applyObjectFlagsToList(int widget, uint32_t mask, bool set) {
  ORIG_ADDR(0x00429140);  // ApplyObjectFlagsToList
  const Widget& w = this->widget(widget);
  for (int i = 0; i < w.count; ++i) setObjectRenderFlags(w.elements[static_cast<size_t>(i)], mask, set);
}

// Class flags: 0x20000000 -> `+0x48`, 0x40000000 -> `+0x4C`.
void System::setRenderFlagBits(Class& c, uint32_t mask, bool set) {
  ORIG_ADDR(0x00429230);  // SetRenderFlagBits
  if ((mask & kGroup20) != 0) {
    const uint32_t bits = mask & ~kGroup20;
    c.f48 = set ? (c.f48 | bits) : (c.f48 & ~bits);
  } else if ((mask & kGroup40) != 0) {
    const uint32_t bits = mask & ~kGroup40;
    c.f4c = set ? (c.f4c | bits) : (c.f4c & ~bits);
  }
}

uint32_t System::getRenderFlagBits(const Class& c, uint32_t mask) const {  // ORIG_ADDR(0x004291e0)
  if ((mask & kGroup20) != 0) return c.f48 & mask & ~kGroup20;
  if ((mask & kGroup40) != 0) return c.f4c & mask & ~kGroup40;
  return 0;
}

// A negative duration does nothing; zero writes the position as is; otherwise the delta is computed unless the class has
// 0x40800000 (horizontal) / 0x41000000 (vertical), which leave it zero.
void System::startObjectMoveTween(int clsIndex, int16_t x, int16_t y, float duration, uint32_t flags) {
  ORIG_ADDR(0x00478ae0);  // StartObjectMoveTween
  Class& c = cls(clsIndex);
  if (!(0.0f <= duration)) return;
  if (duration == 0.0f) {
    c.x = x;
    c.y = y;
    return;
  }
  setRenderFlagBits(c, flags, true);
  c.deltaX = getRenderFlagBits(c, 0x40800000u) == 0 ? static_cast<int16_t>(x - c.x) : int16_t{0};
  c.deltaY = getRenderFlagBits(c, 0x41000000u) == 0 ? static_cast<int16_t>(y - c.y) : int16_t{0};
  c.startX = c.x;
  c.startY = c.y;
  c.progress = 0.0f;
  c.duration = duration;
  setRenderFlagBits(c, 0x40008000u, true);
}

// A direction outside 0 to 4 gives x = y = direction (the decompiler keeps it in both variables).
void System::startDirectionalSlide(int clsIndex, int direction, float duration, uint32_t flags) {
  ORIG_ADDR(0x00478bc0);  // StartDirectionalSlide
  const Class& c = cls(clsIndex);
  if (slideLog != nullptr) slideLog->push_back({c.address, direction, duration, flags});
  int x = direction, y = direction;
  switch (direction) {
    case 0: x = 0; y = 0; break;
    case 1: x = c.x; y = -0x1E0; break;
    case 2: x = c.x; y = 0x1E0; break;
    case 3: x = 0x280; y = c.y; break;
    case 4: x = -0x280; y = c.y; break;
    default: break;
  }
  startObjectMoveTween(clsIndex, static_cast<int16_t>(x), static_cast<int16_t>(y), duration, flags);
}

// Start of `RenderUiElementSubtree` (page interpolation). A moving page (0x40008000) with linear motion (0x40010000) sits
// at `start + delta x progress / duration` (`__ftol` truncates toward zero), then advances by `frameDelta` (`_DAT_004c30e0`:
// the `dt` before suspension, 0x00475ac9 and 0x00475c19); on arrival it is at `start + delta`, and once progress reaches the
// duration the motion flags (0x41838000) drop. The original x87 stack is set to 53 bits (`InitializeFloatingPoint`):
// `double`, not `long double` (80 bits on Linux x86-64).
void System::stepPage(int clsIndex, float frameDelta) {
  ORIG_ADDR(0x00475a50);  // RenderUiElementSubtree
  Class& c = cls(clsIndex);
  if (getRenderFlagBits(c, 0x40008000u) == 0) return;
  if (getRenderFlagBits(c, 0x40010000u) != 0) {
    const double t = static_cast<double>(c.progress) / static_cast<double>(c.duration);
    c.x = static_cast<int16_t>(static_cast<int32_t>(static_cast<double>(c.deltaX) * t) + c.startX);
    c.y = static_cast<int16_t>(static_cast<int32_t>(static_cast<double>(c.deltaY) * t) + c.startY);
    const double progress = static_cast<double>(frameDelta) + static_cast<double>(c.progress);
    c.progress = static_cast<float>(progress);
    if (!(progress < static_cast<double>(c.duration))) {
      c.x = static_cast<int16_t>(c.startX + c.deltaX);
      c.y = static_cast<int16_t>(c.startY + c.deltaY);
    }
  }
  if (!(c.progress < c.duration)) setRenderFlagBits(c, 0x41838000u, false);
}

// ---- Widget layout ----

// `SetObjectListField0` (0x4295c0) and its siblings `SetObjectListField6` (0x429650), `DistributeObjectListField2`
// (0x429680), `SetObjectListColor` (0x4296d0), `SetObjectColorRgb` (0x4296b0) walk the first `count` (+0x00) elements of
// the widget, not all: the Sneak sets `count` to 9 or 5 rows.
namespace {
size_t listLength(const Widget& w) { return std::min(static_cast<size_t>(std::max(w.count, 0)), w.elements.size()); }
}  // namespace

void System::setListX(int widget, int16_t x) {
  const Widget& w = widgets_[static_cast<size_t>(widget)];
  for (size_t i = 0; i < listLength(w); ++i) elements_[static_cast<size_t>(w.elements[i])].x = x;
}
void System::setListHeight(int widget, int16_t h) {
  const Widget& w = widgets_[static_cast<size_t>(widget)];
  for (size_t i = 0; i < listLength(w); ++i) elements_[static_cast<size_t>(w.elements[i])].h = h;
}
void System::distributeListY(int widget, int16_t start, int16_t step) {
  const Widget& w = widgets_[static_cast<size_t>(widget)];
  for (size_t i = 0; i < listLength(w); ++i) {
    elements_[static_cast<size_t>(w.elements[i])].y = start;
    start = static_cast<int16_t>(start + step);
  }
}
void System::setListColor(int widget, uint8_t r, uint8_t g, uint8_t b) {
  const Widget& w = widgets_[static_cast<size_t>(widget)];
  for (size_t i = 0; i < listLength(w); ++i) setElementColor(w.elements[i], r, g, b);
}
void System::setElementColor(int element, uint8_t r, uint8_t g, uint8_t b) {
  Element& el = elements_[static_cast<size_t>(element)];
  el.colorR = r;
  el.colorG = g;
  el.colorB = b;
}
void System::copyListColor(int widget, int fromElement) {
  const Element& from = elements_[static_cast<size_t>(fromElement)];
  setListColor(widget, from.colorR, from.colorG, from.colorB);
}

// ---- Page mechanics ----

void System::switchClass(Instance& inst, int cls) {
  ORIG_ADDR(0x0042a370);  // SwitchObjectClass
  const int old = inst.cls;
  inst.nextCls = cls;
  if (old >= 0) call(this->cls(old).exit, inst, old);
  inst.prevCls = inst.cls;
  inst.cls = cls;
  call(this->cls(cls).enter, inst, cls);
}

// Activates the instance: class enter, then state 2, key mask 0x203f.
// The rest is display (timer callbacks with flag 2, sound), except `g_dwObjectUpdateFlags &= ~1`: the "running" flag of
// timer 5 drops (`activationHook_`).
void System::activate(Instance& inst) {
  ORIG_ADDR(0x0042a050);  // ActivateObjectInstance
  if (inst.cls < 0) return;
  inst.prevCls = -1;
  inst.nextCls = -1;
  call(cls(inst.cls).enter, inst, inst.cls);
  inst.state = 2;
  host_->setInputButtonMask(0x203f);
  if (activationHook_) activationHook_(inst);
}

// Classes with flag 8 (the videophone window) handle no keys; the key sound follows in every case.
void System::updateInstance(Instance& inst) {
  ORIG_ADDR(0x0042a0f0);  // UpdateObjectInstance
  if (inst.cls < 0) return;
  if ((cls(inst.cls).f48 & 8) == 0) {
    updateClassState(inst, inst.cls);
    if (inst.state == 3 && inst.cls >= 0) call(cls(inst.cls).exit, inst, inst.cls);
  }
  if (eventSoundHook_) eventSoundHook_(inst);  // `PlayObjectEventSound(instance)`
}

// A class with flag 0x100 (start menu "Options" page: screen 0x23 takes over while it is current) leaves as soon as its
// instance is active again, ignoring keys: it closes (flag 0x10, no parent) or returns to its parent (flag 0x80 clear).
// Then, by priority: the close key (0x2000, class flag 0x20), then the back key (0x20: a parentless class closes if flag
// 0x10 is set, otherwise it returns to its parent if flag 0x80 is clear); otherwise the class handler, then the focused
// widget's (next / previous element on up / down when it has none).
void System::updateClassState(Instance& inst, int clsIndex) {
  ORIG_ADDR(0x0042a430);  // UpdateObjectClassState
  Class& c = cls(clsIndex);
  int handled = 0;
  if ((c.f48 & 0x100) != 0 && inst.active) {
    if (c.parent < 0) {
      if (getRenderFlagBits(c, 0x20000010) != 0) {
        inst.state = 3;
        handled = 1;
      }
    } else if (getRenderFlagBits(c, 0x20000080) == 0) {
      switchClass(inst, c.parent);
      handled = 1;
    }
  }
  if (c.current == -1) return;
  if ((inst.keys & kKeyClose) != 0 && (c.f48 & 0x20) != 0) {
    inst.state = 3;
    handled = 1;
  }
  if ((inst.keys & kKeyBack) != 0) {
    if (c.parent < 0) {
      if (getRenderFlagBits(c, 0x20000010) != 0) {
        inst.state = 3;
        handled = 1;
      } else {
        handled = 0;
      }
    } else if (getRenderFlagBits(c, 0x20000080) == 0) {
      switchClass(inst, c.parent);
      handled = 1;
    } else {
      handled = 0;
    }
  }
  if (handled != 0) return;
  if (c.handler != 0) handled = call(c.handler, inst, clsIndex);
  if (handled != 0) return;
  const int w = c.widgets[static_cast<size_t>(c.current)];
  if (widget(w).handler == 0) moveMenuElementSelection(inst, w, kKeyUp, kKeyDown);
  else call(widget(w).handler, inst, w);
}

namespace {
// Block shared by `MoveMenuElementSelection` and `HandleMenuElementActivation`: page change (exit the old, enter the new).
}  // namespace

// `back` is checked before forward; elements with flag 4 are skipped; if the index did not move the validate key is checked
// (`HandleMenuElementActivation`), otherwise the reached element switches the page when it has flag 0x40 and a child class
// other than the current one.
int System::moveMenuElementSelection(Instance& inst, int widgetIndex, uint32_t back, uint32_t forward) {
  ORIG_ADDR(0x0042a7e0);  // MoveMenuElementSelection
  Widget& w = widget(widgetIndex);
  int idx = w.index;
  const int old = idx;
  const bool noWrap = (w.f10 & kWidgetNoWrap) != 0;
  const bool items = !w.elements.empty();
  if ((inst.keys & back) != 0) {
    for (int guard = 0; guard < kGuard; ++guard) {
      --idx;
      if (idx < 0) idx = noWrap ? 0 : w.count - 1;
      w.index = idx;
      if (!items || (element(w.elements[static_cast<size_t>(idx)]).f30 & kElementDisabled) == 0) break;
    }
  } else if ((forward & inst.keys) != 0) {
    for (int guard = 0; guard < kGuard; ++guard) {
      ++idx;
      if (idx >= w.count) idx = noWrap ? w.count - 1 : 0;
      w.index = idx;
      if (!items || (element(w.elements[static_cast<size_t>(idx)]).f30 & kElementDisabled) == 0) break;
    }
  }
  if (old == w.index) return handleMenuElementActivation(inst, widgetIndex);
  if (items) {
    const Element& e = element(w.elements[static_cast<size_t>(w.index)]);
    if (e.child >= 0 && (e.f30 & kElementSwitches) != 0 && inst.cls != e.child) {
      inst.nextCls = e.child;
      if (inst.cls >= 0) call(cls(inst.cls).exit, inst, inst.cls);
      inst.prevCls = inst.cls;
      inst.cls = e.child;
      call(cls(e.child).enter, inst, e.child);
    }
  }
  return 1;
}

// Returns the element callback's value, or 1 when the page changes.
int System::handleMenuElementActivation(Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x0042a750);  // HandleMenuElementActivation
  if ((inst.keys & kKeyValidate) == 0) return 0;
  Widget& w = widget(widgetIndex);
  if (w.elements.empty()) return 0;
  const int ei = w.elements[static_cast<size_t>(w.index)];
  Element& e = element(ei);
  if (e.activate != 0) return call(e.activate, inst, ei);
  if (e.child >= 0 && (e.f30 & kElementSwitches) == 0 && inst.cls != e.child) {
    inst.nextCls = e.child;
    if (inst.cls >= 0) call(cls(inst.cls).exit, inst, inst.cls);
    inst.prevCls = inst.cls;
    inst.cls = e.child;
    call(cls(e.child).enter, inst, e.child);
    return 1;
  }
  return 0;
}

// Back is checked before forward; a widget with flag 4 (`+0x10`) or whose elements are all disabled is skipped; class flag
// 0x80000 stops the selection at the ends.
bool System::moveMenuPageSelection(Instance& inst, int clsIndex, uint32_t back, uint32_t forward) {
  ORIG_ADDR(0x0042a5c0);  // MoveMenuPageSelection
  Class& c = cls(clsIndex);
  const int old = c.current;
  const int count = static_cast<int>(c.widgets.size());
  const bool noWrap = (c.f48 & kWidgetNoWrap) != 0;
  auto usable = [&](int page) {
    const Widget& w = widget(c.widgets[static_cast<size_t>(page)]);
    if ((w.f10 & kElementDisabled) != 0) return false;
    for (int i = 0; i < w.count; ++i) {
      if ((element(w.elements[static_cast<size_t>(i)]).f30 & kElementDisabled) == 0) return true;
    }
    return false;
  };
  if ((inst.keys & back) != 0) {
    int page = old;
    for (int guard = 0; guard < kGuard; ++guard) {
      --page;
      if (page < 0) page = noWrap ? 0 : count - 1;
      c.current = page;
      if (usable(page)) break;
    }
  } else if ((forward & inst.keys) != 0) {
    int page = old;
    for (int guard = 0; guard < kGuard; ++guard) {
      ++page;
      if (page >= count) page = noWrap ? count - 1 : 0;
      c.current = page;
      if (usable(page)) break;
    }
  }
  return old != c.current;
}

// ---- Object lists ----

void System::applyObjectListElementRender(int widgetIndex, int first) {
  ORIG_ADDR(0x0042aae0);  // ApplyObjectListElementRender
  Widget& w = widget(widgetIndex);
  if (first == -1) first = 0;
  const uint32_t gray = 0x42000000;
  for (int i = 0; i < w.count; ++i) {
    const int ei = w.elements[static_cast<size_t>(i)];
    Element& e = element(ei);
    if (i + first < w.total) {
      e.listIndex = i + first;
      setObjectRenderFlags(ei, 0x40000001, false);
      setObjectRenderFlags(ei, 0x20000004, false);
      setObjectRenderFlags(ei, gray, false);
      if ((w.f10 & 0x8000) != 0) {
        bool skip = false;
        if (e.listIndex != -1) skip = host_->moveObjectBetweenLists(e.listIndex, 10).status != 2;
        if (!skip) setObjectRenderFlags(ei, gray, true);
      }
      if ((w.f10 & 0x4000) != 0) {
        const int value = e.listIndex == -1 ? 0 : host_->objectField(e.listIndex).value;
        if (value < 1) setObjectRenderFlags(ei, gray, true);
      }
      if ((w.f10 & 0x10000) != 0) {
        const bool storable = e.listIndex != -1 && host_->moveObjectBetweenLists(e.listIndex, 9).status != 2;
        if (!storable) setObjectRenderFlags(ei, gray, true);
      }
      if ((w.f10 & 0x20000) != 0) {
        const bool inScene = e.listIndex != -1 && host_->isObjectInList(e.listIndex).status != 2;
        if (!inScene) setObjectRenderFlags(ei, gray, true);
      }
    } else {
      e.listIndex = -1;
      setObjectRenderFlags(ei, 0x40000001, true);
      setObjectRenderFlags(ei, 0x20000004, true);
    }
  }
}

// Calls `SetObjectListContext`, `GetObjectListCount`, `LoadActiveObjectRecord` in that order. `list`: -1 keeps the current
// list, 4 is the slider destination list (counted by `CountVisibleObjects`).
void System::applyObjectListSelectionRender(int widgetIndex, int selected, int list) {
  ORIG_ADDR(0x0042add0);  // ApplyObjectListSelectionRender
  Widget& w = widget(widgetIndex);
  if (list != -1 && list != 4) host_->setObjectListContext(list);
  const int rows = w.count;
  if (list != 4) {
    for (int i = 0; i < rows; ++i) setObjectRenderFlags(w.elements[static_cast<size_t>(i)], 0x20000800, true);
    for (int i = 0; i < rows; ++i) setObjectRenderFlags(w.elements[static_cast<size_t>(i)], 0x20001000, false);
  } else {
    for (int i = 0; i < rows; ++i) setObjectRenderFlags(w.elements[static_cast<size_t>(i)], 0x20000800, false);
    for (int i = 0; i < rows; ++i) setObjectRenderFlags(w.elements[static_cast<size_t>(i)], 0x20001000, true);
  }
  if (selected != -1 && selected < w.count - 1) w.index = selected;
  if (list == 4) {
    w.total = host_->countVisibleObjects();
  } else {
    const Host::Reply r = host_->objectListCount();
    w.total = r.status == 3 ? 0 : std::max(r.value, 0);
  }
  const int first = selected == -1 ? element(w.elements.front()).listIndex : selected;
  applyObjectListElementRender(widgetIndex, first);
  int idx = w.index;
  while (idx > 0 && element(w.elements[static_cast<size_t>(idx)]).listIndex == -1) --idx;
  w.index = idx;
  const int id = (idx < 0 || w.count < 1) ? 0 : element(w.elements[static_cast<size_t>(idx)]).listIndex;
  if (id != -1) host_->loadActiveObjectRecord(id);
}

int System::selectedElement(int widgetIndex) const {  // ORIG_ADDR(0x00428ef0)
  const Widget& w = widgets_[static_cast<size_t>(widgetIndex)];
  if (w.index < 0 || w.count <= 0) return -1;
  return w.elements[static_cast<size_t>(w.index)];
}

// A window of `count` rows over `total` objects: up / down move the row until the window is centered, then scroll by one
// object; the scroll arrows are bits 0x100000 / 0x200000 of the first and last rows.
int System::handleObjectListNavigation(Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x0042aff0);  // HandleObjectListNavigation
  Widget& w = widget(widgetIndex);
  const int count = w.count;
  Element& firstRow = element(w.elements.front());
  const int offset = firstRow.listIndex;
  Element& current = element(w.elements[static_cast<size_t>(std::clamp(w.index, 0, count - 1))]);
  const int total = w.total;
  if (count < total && count / 2 < current.listIndex) firstRow.f34 |= 0x100000;
  else firstRow.f34 &= ~0x100000u;
  Element& lastRow = element(w.elements[static_cast<size_t>(count - 1)]);
  if (count < total && current.listIndex < (total - count / 2) - 1) lastRow.f34 |= 0x200000;
  else lastRow.f34 &= ~0x200000u;
  int lastUsed = count - 1;
  while (lastUsed > 0 && element(w.elements[static_cast<size_t>(lastUsed)]).listIndex == -1) --lastUsed;
  int result = 0;
  if ((inst.keys & kKeyUp) != 0) {
    if (offset < 1 || count / 2 < w.index) {
      if (element(w.elements[static_cast<size_t>(w.index)]).listIndex > offset) {
        --w.index;
        result = 1;
      }
    } else {
      applyObjectListElementRender(widgetIndex, offset - 1);
      result = 1;
    }
  } else if ((inst.keys & kKeyDown) != 0) {
    if (lastUsed + offset == total - 1 || w.index < count / 2) {
      if (lastUsed + offset > element(w.elements[static_cast<size_t>(w.index)]).listIndex) {
        ++w.index;
        result = 1;
      }
    } else {
      applyObjectListElementRender(widgetIndex, offset + 1);
      result = 1;
    }
  }
  if (handleMenuElementActivation(inst, widgetIndex) == 1) result = 1;
  if (result == 1) {
    const int id = (w.index < 0 || w.count < 1) ? 0 : element(w.elements[static_cast<size_t>(w.index)]).listIndex;
    if (id != -1) host_->loadActiveObjectRecord(id);
  }
  return result;
}

}  // namespace omikron::game::ui

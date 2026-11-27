#include "game/ui_object_text.h"

#include <algorithm>
#include <cstdio>

#include "core/orig_addr.h"
#include "game/ui_draw.h"

namespace omikron::game::ui {

namespace {

// Original elements and widgets the providers recognize by address (see `tools/gen_ui_tables.py`).
constexpr uint32_t kShopList = 0x004e3640, kShopTabs = 0x004e3370;
constexpr uint32_t kMultiplanList = 0x004e5670, kMultiplanButtons = 0x004e53a0;
constexpr uint32_t kSneakList = 0x004de6f0, kSneakTabs = 0x004de210;
constexpr uint32_t kMoneyElement = 0x004de338, kRingsElement = 0x004de380, kBackgroundElement = 0x004de3c8, kUseElement = 0x004de230, kCombineElement = 0x004de278, kExamineElement = 0x004de2c0,
                   kPreviewElement = 0x004de710, kIdentityTab = 0x004de040;

std::string cString(const std::string& s) {  // up to the first null byte
  const size_t end = s.find('\0');
  return end == std::string::npos ? s : s.substr(0, end);
}

// `GetSelectedListEntry` (0x428ef0) on the widget at `address`: selected element (-1: none).
int selectedOf(const System& ui, uint32_t address) {
  const int widget = ui.widgetAt(address);
  return widget < 0 ? -1 : ui.selectedElement(widget);
}

// `ResolveUiElementDescriptor` (0x428f50): selected element of the focused widget of class `cls` (-1: none).
int resolveDescriptor(const System& ui, int cls) {
  if (cls < 0) return -1;
  const Class& c = ui.cls(cls);
  if (c.current < 0 || c.widgets.empty() || c.current >= static_cast<int>(c.widgets.size())) return -1;
  return ui.selectedElement(c.widgets[static_cast<size_t>(c.current)]);
}

std::string label(const ObjectTextScreen& s, int element) {
  return copyUiElementDisplayText(s.text, elementView(*s.ui, element));
}

}  // namespace

// Case 0x21 of `ExecuteScenarOpcode`.
void getObjectName(const ObjectTextSource& source, int index, std::string& buffer) {
  ORIG_ADDR(0x004067d0);  // GetObjectName
  if (source.list == -1) return;
  if (index < 0 || index >= source.count || !source.entry) {
    buffer.clear();  // `*buffer = DAT_004e6c94` (zero)
    return;
  }
  const ObjectEntry e = source.entry(index);
  buffer = cString(e.shortDescription.substr(0, 0x20));
  if ((e.flags & 0x20) != 0) {
    char suffix[16];
    if (source.list == 0 && e.type > 1 && e.type < 7 && source.ammo) {
      const int ammo = static_cast<int16_t>(source.ammo(e.type));
      if (ammo > -1) {
        std::snprintf(suffix, sizeof suffix, " - %d", ammo);
        buffer += suffix;
      }
    }
    if (e.type > 6 && e.type < 0xc) {
      std::snprintf(suffix, sizeof suffix, " - %d", static_cast<int>(e.quantity));
      buffer += suffix;
    }
  }
}

// Plus case 0x22 of `ExecuteScenarOpcode`.
int getObjectFieldValue(const ObjectTextSource& source, int index) {
  ORIG_ADDR(0x0042b300);  // GetObjectFieldValue
  if (index == -1) return 0;
  if (source.list == -1 || index < 0 || index >= source.count || !source.entry) return index;
  return source.entry(index).value;
}

// Plus case 0x28 of `ExecuteScenarOpcode`.
int getObjectTypeCode(const ObjectTextSource& source, int index) {
  ORIG_ADDR(0x0042b330);  // GetObjectTypeCode
  if (index == -1) return 0;
  if (source.list == -1) return 3;
  if (index < 0 || index >= source.count || !source.entry) return 0;
  const int16_t type = source.entry(index).type;
  return type == 0xF ? 4 : type == 0x10 ? 5 : 2;
}

void copyObjectDisplayName(const ObjectTextSource& source, int listIndex, uint32_t flags30, std::string& buffer) {
  ORIG_ADDR(0x0042aa00);  // CopyObjectDisplayName
  if (listIndex == -1) return;
  if ((flags30 & 0x1000) == 0) {
    getObjectName(source, listIndex, buffer);
    return;
  }
  const std::optional<std::string> name = source.visibleName ? source.visibleName(listIndex) : std::nullopt;
  if (name) buffer = *name;
}

std::string copyCurrentObjectEntryName(const ObjectTextScreen& screen) {
  ORIG_ADDR(0x00478d60);  // CopyCurrentObjectEntryName
  return cString(screen.message);
}

// The original writes 1 then 0 into the section word (+0x1e) of the three buttons only to read text section 1; the final
// value (0) is the table's.
std::string formatUiElementDisplayText(const ObjectTextScreen& s) {
  ORIG_ADDR(0x0049dc20);  // FormatUiElementDisplayText
  if (s.messageArmed) return copyCurrentObjectEntryName(s);
  if (s.ui == nullptr || s.cls < 0) return {};
  const System& ui = *s.ui;
  const int descriptor = resolveDescriptor(ui, s.cls);
  if (descriptor < 0) return {};
  const uint32_t address = ui.element(descriptor).address;
  const auto stat = [&](int n) { return s.characterStat ? s.characterStat(n) : 0; };
  const auto withValue = [&](int n) {
    char value[16];
    std::snprintf(value, sizeof value, " %d", stat(n));
    return label(s, descriptor) + value;
  };
  switch (address) {
    case kMoneyElement: return withValue(4);
    case kRingsElement: return withValue(5);
    case kBackgroundElement: return label(s, descriptor);
    case kUseElement:
    case kCombineElement:
    case kExamineElement:
    case kPreviewElement: {
      UiElementView view = elementView(ui, descriptor);
      view.display.section = 1;
      return copyUiElementDisplayText(s.text, view);
    }
    default: break;
  }
  const int tab = selectedOf(ui, kSneakTabs);
  if (tab < 0) return {};
  std::string text = label(s, tab);
  if (ui.element(tab).address != kIdentityTab) return text;
  const int list = ui.widgetAt(kSneakList);
  char count[24];
  std::snprintf(count, sizeof count, "  (%d / 18)", list < 0 ? 0 : ui.widget(list).total);
  return text + count;
}

std::string formatShopTitleText(const ObjectTextScreen& s) {
  ORIG_ADDR(0x004aee30);  // FormatShopTitleText
  if (s.messageArmed) return copyCurrentObjectEntryName(s);
  if (s.ui == nullptr) return {};
  const int tab = selectedOf(*s.ui, kShopTabs);
  return tab < 0 ? std::string() : label(s, tab);
}

std::string formatSelectedObjectValue(const ObjectTextScreen& s, const UiElementView& element) {
  ORIG_ADDR(0x004aef60);  // FormatSelectedObjectValue
  if (s.ui == nullptr || s.source == nullptr) return {};
  const std::string text = copyUiElementDisplayText(s.text, element);
  const int selected = selectedOf(*s.ui, kShopList);
  if (selected < 0) return {};
  int value = getObjectFieldValue(*s.source, s.ui->element(selected).listIndex);
  if (s.mode == 0) value /= 2;
  char number[16];
  std::snprintf(number, sizeof number, " %d", value);
  return text + number;
}

namespace {

std::string selectedObjectName(const ObjectTextScreen& s, uint32_t listAddress) {
  if (s.ui == nullptr || s.source == nullptr) return {};
  const int selected = selectedOf(*s.ui, listAddress);
  if (selected < 0) return {};
  std::string buffer;
  copyObjectDisplayName(*s.source, s.ui->element(selected).listIndex, s.ui->element(selected).f30, buffer);
  return cString(buffer);
}

}  // namespace

std::string displaySelectedObjectName(const ObjectTextScreen& s) {
  ORIG_ADDR(0x004aefd0);  // DisplaySelectedObjectName
  return selectedObjectName(s, kShopList);
}

std::string copySelectedObjectName(const ObjectTextScreen& s) {
  ORIG_ADDR(0x004b0c30);  // CopySelectedObjectName
  return selectedObjectName(s, kMultiplanList);
}

std::string formatAdviceRingsText(const TextObject* text, const UiElementView& element, int adviceCount, int rings) {
  ORIG_ADDR(0x004ae290);  // FormatAdviceRingsText
  if (adviceCount < 1) return textLineByIndex(text, 5, -1);
  if (element.textIndex != 6) return textLineByIndex(text, element.textIndex, -1);
  char number[16];
  std::snprintf(number, sizeof number, " %d", rings);
  return "{C}" + textLineByIndex(text, 6, -1) + number;
}

// Without advice the buffer is not written.
std::string formatAdviceCostText(const TextObject* text, const UiElementView& element, int adviceCount, int cost) {
  ORIG_ADDR(0x004ae340);  // FormatAdviceCostText
  if (adviceCount <= 0) return {};
  char number[16];
  std::snprintf(number, sizeof number, " %d", cost);
  return "{C}" + copyUiElementDisplayText(text, element) + number;
}

std::string formatMultiplanTitleText(const ObjectTextScreen& s) {
  ORIG_ADDR(0x004b0b60);  // FormatMultiplanTitleText
  if (s.messageArmed) return copyCurrentObjectEntryName(s);
  if (s.ui == nullptr) return {};
  const int button = selectedOf(*s.ui, kMultiplanButtons);
  return button < 0 ? std::string() : label(s, button);
}

}  // namespace omikron::game::ui

#include "game/ui_hooks.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/orig_addr.h"
#include "game/area_map.h"
#include "game/options_screen.h"

namespace omikron::game::ui {

namespace {

// Elements the hooks look at (`Runtime.exe` addresses, see `tools/gen_ui_tables.py`).
constexpr uint32_t kSneakUseOnClass = 0x004deeb8;
constexpr uint32_t kListElement = 0x004ceb70, kArrowsElement = 0x004cebb8, kThumbnailElement = 0x004ceab8, kScreenSave = 0x1E;

uint32_t pack(uint8_t a, uint8_t r, uint8_t g, uint8_t b) { return uint32_t{a} << 24 | uint32_t{r} << 16 | uint32_t{g} << 8 | b; }  // `PackColorRGBA` (0x478c40)

// Truncation toward zero of `__ftol` (0x4115a0).
int32_t truncate(double v) { return static_cast<int32_t>(v); }

// First visible entry of the scrolling list: -1 while the list fits (under 10 entries) or the choice is in the first four,
// then choice - 4, then the last window of nine.
int firstVisible(int window, int selected) {
  if (window < 10) return -1;
  if (selected < 4) return -1;
  return selected < window - 5 ? selected - 4 : window - 10;
}

TextRenderParams plainColor(uint8_t level) {  // flags = 1 (color only), the three bytes of `DAT_006a4c64..66`
  TextRenderParams p;
  p.flags = 1;
  p.color[0] = p.color[1] = p.color[2] = level;
  return p;
}

}  // namespace

// The save list (at most nine rows); `+0x3c` = `g_nAnimationClassId`. The left/right arrows (element 0x4cebb8) are hidden
// unless the header is selected with several names. No save (outside screen 0x1E): line 0xB in red. Otherwise entries in grey
// (0x80), the selected one white (0xFF) or, when the buttons have focus, blinking with timer 1, with a thin frame
// (`DrawBilinearQuad`, height / 0x12) except for the header. `BuildUiElementRenderParams` is called but its fields are ignored.
void drawUiListEntries(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0047b180);  // DrawUiListEntries
  const TextScreen& s = env.text.screen;
  const int boxHeight = e.display.h;
  const int x = scaleWidth(s, elementScreenX(page, e));
  int y = scaleHeight(s, elementScreenY(page, e));
  int index = firstVisible(h.window, h.selected);
  if (h.ui != nullptr) h.ui->setObjectRenderFlags(h.ui->elementAt(kArrowsElement), 0x40000001u, !(h.selected == -1 && h.uniqueNames > 1));
  if (h.uniqueNames == 0 && h.screen != static_cast<int>(kScreenSave)) {
    TextRenderParams red;
    red.flags = 1;
    red.color[0] = 0xC0;
    drawTextBox(env, x, y, scaleWidth(s, e.display.w) + x, scaleHeight(s, e.display.h) + y, h.textLine ? h.textLine(0xB) : std::string(), red);
    return;
  }
  const uint8_t timer1Level = env.text.timer1 ? 0xFF : 0x80;
  for (int row = 0; row < 9; ++row) {
    if (h.maxIndex < index) return;
    const std::string text = h.entryText ? h.entryText(index) : std::string();
    uint8_t level;
    if (h.selected == index) {
      level = h.buttonsFocused ? timer1Level : 0xFF;
      if (index != -1) {
        const uint8_t alpha = e.flags(0x40400000u) != 0 ? env.timer2 : 0;
        // The LIVE color of the thumbnail element (+0x08..+0x0A): `InitializeStartMenuScreen` sets it to 0xAA, the table starts red.
        uint8_t markerR = kElementDisplay[0].colorR, markerG = kElementDisplay[0].colorG, markerB = kElementDisplay[0].colorB;
        if (h.ui != nullptr) {
          const Element& marker = h.ui->element(h.ui->elementAt(kThumbnailElement));
          markerR = marker.colorR;
          markerG = marker.colorG;
          markerB = marker.colorB;
        }
        const uint32_t color = pack(alpha, markerR, markerG, markerB);
        drawBilinearQuad(x, y, scaleWidth(s, e.display.w), scaleHeight(s, e.display.h / 0x12), color, e.display.layer, env);
      }
    } else {
      level = 0x80;
    }
    drawTextBox(env, x, y, scaleWidth(s, e.display.w) + x, scaleHeight(s, e.display.h) + y, text, plainColor(level));
    y += scaleHeight(s, boxHeight / 9);
    ++index;
  }
}

// The bracket marking the selected row: three thin rectangles in the element color, alpha from timer 2 with flag 0x40400000.
// Float constants from `.rdata` 0x4bcadc / 0x4bcae0 / 0x4bcae4: -0.25, -1/9 and -5/36.
void drawUiListHighlight(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0047b470);  // DrawUiListHighlight
  if (h.selected == -1 || env.list == nullptr || h.ui == nullptr) return;
  const TextScreen& s = env.text.screen;
  const int listIndex = h.ui->elementAt(kListElement);
  const ElementDisplay& list = kElementDisplay[listIndex];
  const int x = elementScreenX(page, e);
  const int listY = page.y + list.y;  // `GetUiElementScreenY` of element 0x4ceb70
  const uint8_t alpha = e.flags(0x40400000u) != 0 ? env.timer2 : 0;
  const uint32_t color = pack(alpha, e.display.colorR, e.display.colorG, e.display.colorB);
  const int left = scaleWidth(s, x);
  const int right = scaleWidth(s, x + e.display.w);
  const int middle = (right + left) / 2;
  const int first = firstVisible(h.window, h.selected);
  int row = 0;
  do {
    if (h.selected == first + row) break;
    ++row;
  } while (row < 9);
  const double height = list.h;  // `MOVSX word [0x004ceb76]`: height of element 0x4ceb70
  const int top = scaleHeight(s, listY - truncate((static_cast<double>(row) - -0.25f) * height * -0.1111111119389534));
  const int bottom = scaleHeight(s, listY - truncate(height * -0.1388888955116272));
  const int one = scaleHeight(s, 1), oneW = scaleWidth(s, 1);
  const auto quad = [&](int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3) {
    render::Ui2dQuad q;
    q.v[0] = {x0, y0, color};
    q.v[1] = {x1, y1, color};
    q.v[2] = {x2, y2, color};
    q.v[3] = {x3, y3, color};
    q.flags = render::kUi2dAlpha;
    env.list->queueQuad(q, e.display.layer);
  };
  quad(left, top, middle + one, top, middle + one, top + one, left, top + one);
  quad(middle, bottom, middle + oneW, bottom, middle + oneW, top, middle, top + one);
  quad(middle, bottom, right, bottom, right, bottom + one, middle, bottom + one);
}

// Save name entry line ("<line 0xD> : <name>", raw text), then while timer 1 is on the "_" cursor after the typed characters
// up to `INT_00657994`. The cursor rectangle mixes pixels and the 640 x 480 frame as the original does.
void drawSaveSlotEntryText(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0047a510);  // DrawSaveSlotEntryText
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  TextRenderParams params = buildUiElementRenderParams(e, nullptr, env.text);
  std::string line = h.textLine ? h.textLine(0xD) : std::string();
  if (line.size() > 63) line.resize(63);  // 64-byte local buffer
  std::string text = line + " : " + h.typedName;
  if (text.size() > 127) text.resize(127);
  params.flags |= 0x10000;
  drawTextBox(env, scaleWidth(s, x), scaleHeight(s, y), scaleWidth(s, e.display.w + x), scaleHeight(s, e.display.h + y), text, params);
  params.flags &= 0xFFFEFFFFu;
  if (env.text.timer1) {
    const size_t count = line.size() + static_cast<size_t>(h.cursor) + 3;
    const std::string head = text.substr(0, count);
    const int width = env.text.fonts != nullptr ? env.text.fonts->stringWidth(head, e.display.font) : 0;
    drawTextBox(env, scaleWidth(s, x) + width, scaleHeight(s, y), scaleWidth(s, width + x + 0x14), scaleHeight(s, y + 0x14), "_", params);
  }
}

// The 128 x 96 thumbnail in the element box, only if the scaled rectangle is entirely on screen.
void drawUiSaveThumbnail(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x00477e00);  // DrawUiSaveThumbnail
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  render::Ui2dRect r;
  r.left = scaleWidth(s, x);
  r.top = scaleHeight(s, y);
  r.right = scaleWidth(s, e.display.w + x);
  r.bottom = scaleHeight(s, e.display.h + y);
  const int width = s.width & 0xFFFF, height = s.height & 0xFFFF;
  if (r.left < 0 || r.left > width || r.top < 0 || r.top > height || r.right < 0 || r.right > width || r.bottom < 0 || r.bottom > height) return;
  if (env.list) env.list->queueThumbnail(r, h.thumbnailImage, e.display.layer);
}

// Option record of `element + 0x3c` (35 words, `game/options_screen`): word 0 category, 2 current choice, 6 / 7 name line and
// section, 13 + choice / 18 + choice value line and section, 23 + choice slider value (category 4: mode list pointer),
// 24 / 25 / 26 keyboard / pad / mouse codes. Buffers start with null bytes nobody writes, so a missing text is empty; the text
// pointers of words 5 and 8 + choice are never written (0). Left-half text ends 20 units before the middle, right-half text
// starts 20 units after.
void drawOptionElementText(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x00493380);  // RenderUiElementText
  const int option = e.listIndex;
  if (option == -1 || !h.optionWord) return;
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  const int width = e.display.w, height = e.display.h;
  const auto word = [&](int w) { return h.optionWord(option, w); };
  const GameLanguage language = optionsTextLanguage(textLineByIndex(env.text.textObject, 0, -1));
  const auto textLine = [&](int32_t index, int32_t section) {  // `GetTextLineByIndex(instance, tampon, (short)index, (short)section)`
    if (section == kEngineTextSection) return engineOptionText(index, language);  // engine label, in the table's language
    return textLineByIndex(env.text.textObject, static_cast<int16_t>(index), static_cast<int16_t>(section));
  };
  // Name: line of word 6 (section word 7), unless word 6 is -1.
  std::string name = word(6) != -1 ? textLine(word(6), word(7)) : std::string();
  TextRenderParams params = buildUiElementRenderParams(e, &name, env.text);
  const int category = word(0);
  const int bottom = scaleHeight(s, height) + scaleHeight(s, y);
  const int rightFull = scaleWidth(s, width) + scaleWidth(s, x);
  const int rightOfNames = scaleWidth(s, width / 2 - 0x14) + scaleWidth(s, x);  // name: left half
  const int leftOfValues = scaleWidth(s, width / 2 + 0x14 + x);                  // value: right half
  // Deviation (Font Scaling only, `FontSet::scale` > 1): a name longer than its half wraps and loses its second line below the
  // box, as in the original at 640 x 480 (French "Niveau d'activité dans les rues"); here its box widens left to the frame edge.
  const auto drawName = [&](int right) {
    int left = scaleWidth(s, x);
    if (env.text.fonts != nullptr && env.text.fonts->scale() > 1.0 && left > 0 && !name.empty()) {
      const int top = scaleHeight(s, y);
      if (measureTextBoxHeight(env.text, name, left, top, right, bottom, params) > measureTextBoxHeight(env.text, name, 0, top, right, bottom, params)) left = 0;
    }
    drawTextBox(env, left, scaleHeight(s, y), right, bottom, name, params);
  };
  const auto drawValue = [&](const std::string& value, int right, uint32_t flagsSet) {
    TextRenderParams valueParams = buildUiElementRenderParams(e, &value, env.text);
    valueParams.flags = (valueParams.flags & 0xFFFFFFE1u) | flagsSet;
    drawTextBox(env, leftOfValues, scaleHeight(s, y), right, bottom, value, valueParams);
  };
  switch (category) {
    case 0: {  // choice list: value of the current choice
      drawName(rightOfNames);
      const int selection = word(2);
      const std::string value = word(13 + selection) != -1 ? textLine(word(13 + selection), word(18 + selection)) : std::string();
      drawValue(value, rightFull, 2);
      break;
    }
    case 1: {  // slider: a `2 x value` bar, yellow on the left, turning red as it grows
      drawName(rightOfNames);
      const int length = word(23 + word(2)) * 2;
      const float fraction = static_cast<float>(static_cast<double>(length) * static_cast<double>(0.005f));  // `FILD`, `FMUL` [0x004bcdec], `FSTP` single precision
      const uint8_t drop = static_cast<uint8_t>(truncate(static_cast<double>(fraction) * 245.0));         // `FMUL` [0x004bcdf0] (245.0), `__ftol`, low byte
      const uint8_t green = static_cast<uint8_t>(0xF5 - drop);
      const int left = scaleWidth(s, width / 2 + 0x14 + x), end = scaleWidth(s, width / 2 + length + 0x14 + x);
      const int top = scaleHeight(s, height / 4 + y), low = scaleHeight(s, height * 3 / 4 + y);
      render::Ui2dQuad q;
      q.v[0] = {left, top, pack(100, 0xFF, 0xF5, 0)};
      q.v[1] = {end, top, pack(100, 0xFF, green, 0)};
      q.v[2] = {end, low, pack(100, 0x7F, static_cast<uint8_t>(green >> 1), 0)};
      q.v[3] = {left, low, pack(100, 0x7F, 0x7A, 0)};
      q.flags = render::kUi2dGouraud | render::kUi2dAlpha;
      if (env.list) env.list->queueQuad(q, e.display.layer);
      break;
    }
    case 2:
    case 5:
    case 6: drawName(rightFull); break;  // label: the whole box for the name
    case 3: {  // bound keys: "keyboard; mouse" or "pad" depending on the row chosen on the Controls page
      drawName(rightOfNames);
      const auto keyName = [&](int kind, int wordIndex) { return h.keyName ? h.keyName(kind, static_cast<uint32_t>(word(wordIndex))) : std::string(); };
      const std::string keyboard = keyName(1, 24), pad = keyName(2, 25), mouse = keyName(3, 26);
      std::string value;
      if (h.optionDeviceMode == 1) value = keyboard + "; " + mouse;
      else if (h.optionDeviceMode == 2) value = pad;
      TextRenderParams valueParams = buildUiElementRenderParams(e, &value, env.text);
      valueParams.flags = (valueParams.flags & 0xFFFFFFE1u) | 0x10002;  // raw text, left-aligned
      drawTextBox(env, leftOfValues, scaleHeight(s, y), scaleWidth(s, x) + scaleWidth(s, width) * 2, bottom, value, valueParams);
      break;
    }
    case 4: {  // display mode: name of the current mode
      drawName(rightOfNames);
      std::string value;
      const std::vector<std::string>* modes = h.displayModes ? h.displayModes(option) : nullptr;
      if (modes != nullptr) {
        const int selection = word(2);
        if (option == 8 && h.optionSoftwareEntry && selection == h.optionWord(8, 1) - 1) value = textLine(0x44, 0);  // last device entry: "Software Rendering"
        else if (selection >= 0 && static_cast<size_t>(selection) < modes->size()) value = (*modes)[static_cast<size_t>(selection)];
      }
      drawValue(value, rightFull, 2);
      break;
    }
    default: break;
  }
}

// The selected entry of list 0x4de6f0 is compared to THIS element (the same UI object serves the inventory and action pages);
// the three highlighted ints are compared to `element + 0x3c`.
void drawSelectedListEntryQuad(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0049c090);  // DrawSelectedListEntryQuad
  if (e.listIndex == -1) return;
  if (h.instanceClass != kSneakUseOnClass) return;
  bool draw;
  if (!h.highlightMode) draw = h.selectedListElement == e.address;
  else draw = e.listIndex == h.highlighted[0] || e.listIndex == h.highlighted[1] || e.listIndex == h.highlighted[2];
  if (draw) drawColoredQuad(e, page, env);
}

// The text is what `ExecuteScenarCommand(GetObjectType)` returns in `args[2]` (`DAT_004e6720`); section `element + 0x1e`
// (unless -1) is cut out by `ParseTextSection`.
void drawScenarTextElement(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x00477f60);  // DrawScenarTextElement
  if (e.listIndex == -1) return;
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  std::string text = h.objectDescription;
  if (e.display.section != -1) text = parseTextSection(e.display.section, text.c_str());
  const TextRenderParams params = buildUiElementRenderParams(e, &text, env.text);
  drawTextBox(env, scaleWidth(s, x), scaleHeight(s, y), scaleWidth(s, e.display.w + x), scaleHeight(s, e.display.h + y), text, params);
}

// Type 2 (3D model) is `drawObjectScenePreview` (`game/ui_scene_hooks`).
void renderUiElementByType(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x004780a0);  // RenderUiElementByType
  if (e.listIndex == -1) return;
  const int code = h.objectTypeCode ? h.objectTypeCode(e.listIndex) : 0;
  if (code == 4) {
    drawScenarTextElement(e, page, env, h);
    return;
  }
  if (code == 2) {
    drawObjectScenePreview(e, page, env, h);
  } else if (code == 5) {
    // The global surface (object image) stretched into the element box: source (0, 0, surface size), flags 0, priority layer - 1.
    if (h.objectImage != 0 && env.list != nullptr) {
      const TextScreen& s = env.text.screen;
      const int x = elementScreenX(page, e), y = elementScreenY(page, e);
      render::Ui2dBlit blit;
      blit.src = {0, 0, h.objectImageWidth, h.objectImageHeight};
      blit.dst = {scaleWidth(s, x), scaleHeight(s, y), scaleWidth(s, e.display.w + x), scaleHeight(s, e.display.h + y)};
      blit.image = h.objectImage;
      blit.flags = 0;
      env.list->queueBlit(blit, static_cast<int>(e.display.layer) - 1);
    }
  } else {
    return;
  }
  drawScenarTextElement(e, page, env, h);
}

// Same copy as `RenderUiElementByType` type 5 (source size from `GetSurfaceDesc`). The surface is `element + 0x3C` (the Sneak
// background page puts `DAT_004decb4` there).
void blitUiElementSurface(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x00477ca0);  // BlitUiElementSurface
  if (e.listIndex == 0 || env.list == nullptr) return;
  const TextScreen& s = env.text.screen;
  const int x = elementScreenX(page, e), y = elementScreenY(page, e);
  const std::pair<int, int> size = h.imageSize ? h.imageSize(e.listIndex) : std::pair<int, int>{0, 0};
  render::Ui2dBlit blit;
  blit.src = {0, 0, size.first, size.second};
  blit.dst = {scaleWidth(s, x), scaleHeight(s, y), scaleWidth(s, e.display.w + x), scaleHeight(s, e.display.h + y)};
  blit.image = e.listIndex;
  blit.flags = 0;
  env.list->queueBlit(blit, static_cast<int>(e.display.layer) - 1);
}

namespace {

// `__ftol` (0x4115a0): truncation toward zero of ST(0); out of int range gives 0x80000000.
int32_t ftolTruncate(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return INT32_MIN;
  return static_cast<int32_t>(v);
}

}  // namespace

// Apex alpha `GetTimerSlot(2)->+0x18 / 2` (signed) & 0xFF, blue; both corners opaque white. Angle (90 - yaw) as float, then
// ±30 degrees, in radians: the cosine takes the unrounded product, the sine the product rounded to float (`FST` then `FLD`).
// Each term x 40, truncated, scaled, added to (x, y). Flags 0xC (alpha and Gouraud).
void drawCameraConeIndicator(int x, int y, float yaw, int layer, UiDrawEnv& env) {
  ORIG_ADDR(0x0049e5b0);  // DrawCameraConeIndicator
  const TextScreen& s = env.text.screen;
  const float angle = 90.0f - yaw;
  render::Ui2dTriangle t;
  t.v[0] = {x, y, pack(static_cast<uint8_t>((int{env.timer2} / 2) & 0xFF), 0, 0, 0xFF)};
  const uint32_t white = pack(0xFF, 0xFF, 0xFF, 0xFF);
  const auto corner = [&](double offset, render::Ui2dVertex& v) {
    const double radians = (static_cast<double>(angle) - offset) * 0.017453292519943295;
    const double rounded = static_cast<double>(static_cast<float>(radians));
    v.x = scaleWidth(s, ftolTruncate(std::cos(radians) * 40.0)) + x;
    v.y = scaleHeight(s, ftolTruncate(std::sin(rounded) * 40.0)) + y;
    v.color = white;
  };
  corner(-30.0, t.v[1]);
  corner(30.0, t.v[2]);
  t.flags = render::kUi2dAlpha | render::kUi2dGouraud;
  if (env.list) env.list->queueTriangle(t, layer);
}

// The city is the city table entry whose id is `element + 0x3C` (none: nothing drawn). A world point (x, z) lands at
// ((x - originX) x width / scaleX, (z - originZ) x height / scaleZ) pixels (truncated) from the element position, WITHOUT the
// page position. Player: view cone, then name (`FetchCharacterStatPointer(6)`) in the box (+10, -10) to (+210, +70). Each
// visible destination whose label starts with the city name (uppercased) has as place the rest of the label after the
// separator (3 chars if a space follows the name, else 2): position from the place table, else the destination's INTEGER
// shortkey (`SwitchSceneArea`); a red triangle (timer 2 alpha, half-base 5, height 10), then the place name.
void drawAreaLocationOverlay(const UiElementView& e, PagePosition, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0049e6f0);  // DrawAreaLocationOverlay
  const MapZone* zone = nullptr;
  for (int i = 0; i < kMapZoneCount; ++i) {
    if (kMapZones[i].id == e.listIndex) {
      zone = &kMapZones[i];
      break;
    }
  }
  if (zone == nullptr) return;
  float playerX = 0, playerZ = 0, yaw = 0;
  if (!h.playerPose || !h.playerPose(playerX, playerZ, yaw)) return;  // without a player the original reads stack bytes
  const TextScreen& s = env.text.screen;
  const std::string zoneName = zone->name;
  const TextRenderParams params = buildUiElementRenderParams(e, nullptr, env.text);
  const auto locate = [&](double worldX, double worldZ, int& x, int& y) {
    x = ftolTruncate((worldX - static_cast<double>(zone->originX)) * e.display.w / static_cast<double>(zone->scaleX)) + e.display.x;
    y = ftolTruncate((worldZ - static_cast<double>(zone->originZ)) * e.display.h / static_cast<double>(zone->scaleZ)) + e.display.y;
  };
  const auto label = [&](int x, int y, const std::string& text) {
    drawTextBox(env, scaleWidth(s, x + 10), scaleHeight(s, y - 10), scaleWidth(s, x + 0xD2), scaleHeight(s, y + 0x46), text, params);
  };
  int x = 0, y = 0;
  locate(static_cast<double>(playerX), static_cast<double>(playerZ), x, y);
  drawCameraConeIndicator(scaleWidth(s, x), scaleHeight(s, y), yaw, e.display.layer, env);
  label(x, y, h.characterStatText ? h.characterStatText(6) : std::string());

  const int count = h.destinationCount ? h.destinationCount() : 0;
  char name[32] = {};  // `GetObjectNameCopy`'s stack buffer: a short label keeps the tail of the previous one
  for (int rank = 0; rank < count; ++rank) {
    const std::string raw = h.destinationName ? h.destinationName(rank) : std::string();
    std::memcpy(name, raw.data(), raw.size() < sizeof name ? raw.size() : sizeof name - 1);
    name[raw.size() < sizeof name ? raw.size() : sizeof name - 1] = '\0';
    // `strncpy`, `_strupr`, `strstr`: does the label start with the city name?
    std::string head;
    for (size_t i = 0; i < zoneName.size() && name[i] != '\0'; ++i) head.push_back(name[i] >= 'a' && name[i] <= 'z' ? static_cast<char>(name[i] - 'a' + 'A') : name[i]);
    if (head != zoneName) continue;
    const size_t start = zoneName.size() + (name[zoneName.size()] == ' ' ? 3 : 2);
    const std::string place = start < sizeof name ? std::string(name + start, strnlen(name + start, sizeof name - start)) : std::string();
    double worldX = 0, worldZ = 0;
    bool found = false;
    for (const MapPlace& p : kMapPlaces) {
      if (place == p.name) {
        worldX = static_cast<double>(p.x);
        worldZ = static_cast<double>(p.z);
        found = true;
        break;
      }
    }
    if (!found) {
      std::array<float, 3> shortKey = {};
      if (!h.destinationPosition || !h.destinationPosition(rank, shortKey)) continue;
      worldX = static_cast<double>(static_cast<int32_t>(shortKey[0]));                       // `FILD`: exact integer
      worldZ = static_cast<double>(static_cast<float>(static_cast<int32_t>(shortKey[2])));   // `FILD` then `FSTP` to float
    }
    locate(worldX, worldZ, x, y);
    const int scaledX = scaleWidth(s, x), scaledY = scaleHeight(s, y);
    const uint32_t color = pack(env.timer2, 0xFF, 0, 0);
    render::Ui2dTriangle t;
    t.v[0] = {scaledX - scaleWidth(s, 5), scaledY, color};
    t.v[1] = {scaledX + scaleWidth(s, 5), scaledY, color};
    t.v[2] = {scaledX, scaledY - scaleHeight(s, 10), color};
    t.flags = render::kUi2dAlpha;
    if (env.list) env.list->queueTriangle(t, e.display.layer);
    label(x, y, place);
  }
}

// Formats `"%s %d"`, `"%d.- %s"`, `"%d'%02d\"%02d"` (0x4e23e8..). The box is scaled (height too, by `ScaleWidthToScreen`); text
// starts at y + 2 x `ScaleHeight(50)`: line 3 (title), `ScaleHeight(30)` lower line 6 (page 0) or line 5 + " <page>";
// `ScaleHeight(50)` lower five rows every `ScaleHeight(30)`: "<rank>.- <name>" (align 2, to mid-box) and the time
// (`ConvertMsToTimeParts`: minutes % 60, seconds, hundredths; align 4) - empty entries too. Font byte is 0x53 then 0x43 before
// the first text: only 0x43 counts. A running message (slot 0) goes `ScaleHeight(20)` below (align 8).
void drawSceneTimerPage(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x004adad0);  // DrawSceneTimerPage
  const TextScreen& s = env.text.screen;
  const int x = scaleWidth(s, elementScreenX(page, e));
  const int width = scaleWidth(s, e.display.w), height = scaleWidth(s, e.display.h);
  int y = scaleHeight(s, elementScreenY(page, e));
  const int pageIndex = h.instanceMode;
  TextRenderParams params = buildUiElementRenderParams(e, nullptr, env.text);
  y += scaleHeight(s, 0x32) + scaleHeight(s, 0x32);
  params.font = 0x43;
  const auto line = [&](int n) { return h.textLine ? h.textLine(n) : std::string(); };
  drawTextBox(env, x, y, width + x, height + y, line(3), params);
  y += scaleHeight(s, 0x1E);
  drawTextBox(env, x, y, width + x, height + y, pageIndex == 0 ? line(6) : line(5) + " " + std::to_string(pageIndex), params);
  y += scaleHeight(s, 0x32);
  if (pageIndex >= 0 && pageIndex < GameSettings::kBestTimePages && h.settings != nullptr) {
    for (int i = 0; i < GameSettings::kBestTimeEntries; ++i) {
      const GameSettings::BestTime& entry = h.settings->bestTimes[static_cast<size_t>(pageIndex)][static_cast<size_t>(i)];
      size_t length = 0;
      while (length < entry.name.size() && entry.name[length] != 0) ++length;
      params.flags = 2;
      drawTextBox(env, x, y, width / 2 + x, height + y, std::to_string(i + 1) + ".- " + std::string(reinterpret_cast<const char*>(entry.name.data()), length), params);
      const int seconds = entry.time / 1000;  // `ConvertMsToTimeParts`
      char time[48];
      std::snprintf(time, sizeof time, "%d'%02d\"%02d", (seconds / 60) % 60, seconds % 60, (entry.time % 1000) / 10);
      params.flags = 4;
      drawTextBox(env, width / 2 + x, y, width + x, height + y, time, params);
      y += scaleHeight(s, 0x1E);
    }
  }
  y += scaleHeight(s, 0x14);
  if (h.messageActive) {
    params.flags = 8;
    drawTextBox(env, x, y, width + x, height + y, h.messageText, params);
  }
}

// Command record {x, y, ?, width, height, ?} (only width and height scaled); `QueueUiNoiseOverlayCommand` rejects it when x is
// not below the width (the shared blit test) or the priority exceeds 15.
// The GOG release's `patch.dll` (`BlockBackbufferLocks=1`, the default) NOPs the `RenderScreenNoiseOverlay` call (0x4810ba);
// the engine keeps the 1999 executable's behaviour.
void drawUiNoiseOverlay(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState&) {
  ORIG_ADDR(0x00477ed0);  // DrawUiNoiseOverlay
  const TextScreen& s = env.text.screen;
  render::Ui2dRect r;
  r.left = scaleWidth(s, elementScreenX(page, e));
  r.top = scaleHeight(s, elementScreenY(page, e));
  r.right = scaleWidth(s, e.display.w);  // the original stores the width, not the right edge
  r.bottom = scaleHeight(s, e.display.h);
  if (env.list != nullptr) env.list->queueNoise(r, e.display.layer);
}

// The box height is scaled by `ScaleWidthToScreen` (the original uses it for both). Labels white, values in the color of the
// table's first element (`_DAT_004ddfb8`); the last two texts ("Signs", "Interests") use `{I...}` color commands.
void drawCharacterStatPanel(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0049c2b0);  // DrawCharacterStatPanel
  const TextScreen& s = env.text.screen;
  const int x0 = elementScreenX(page, e), y0 = elementScreenY(page, e);
  const int w = scaleWidth(s, e.display.w), hh = scaleWidth(s, e.display.h);
  int px = scaleWidth(s, x0), py = scaleHeight(s, y0);
  TextRenderParams params = buildUiElementRenderParams(e, nullptr, env.text);
  const Element* firstLive = h.ui != nullptr ? &h.ui->element(0) : nullptr;  // `_DAT_004ddfb8`: LIVE (R, G, B) of the table's first element
  struct { uint8_t colorR, colorG, colorB; } first = {kElementDisplay[0].colorR, kElementDisplay[0].colorG, kElementDisplay[0].colorB};
  if (firstLive != nullptr) first = {firstLive->colorR, firstLive->colorG, firstLive->colorB};
  const auto line = [&](int n) { return h.textLine ? h.textLine(n) : std::string(); };
  const auto stat = [&](int n) { return h.characterStat ? h.characterStat(n) : 0; };
  const auto statText = [&](int n) { return h.characterStatText ? h.characterStatText(n) : std::string(); };
  const auto color = [&](bool value) {
    params.color[0] = value ? first.colorR : 0xFF;
    params.color[1] = value ? first.colorG : 0xFF;
    params.color[2] = value ? first.colorB : 0xFF;
  };
  const auto draw = [&](const std::string& text, int bottom) { drawTextBox(env, px, py, w + px, bottom, text, params); };
  color(false);
  draw(line(0xF), hh + py);
  color(true);
  px += scaleWidth(s, 100);
  draw(statText(6), hh + py);
  color(false);
  px -= scaleWidth(s, 100);
  py += scaleHeight(s, 0x14);
  const std::string label16 = line(0x10);
  char number[16];
  std::snprintf(number, sizeof number, "%d", stat(8));
  draw(label16, hh + py);
  color(true);
  px += scaleWidth(s, 0x3C);
  draw(number, hh + py);
  color(false);
  px += scaleWidth(s, 0x28);
  draw(line(0x11), hh + py);
  color(true);
  px += scaleWidth(s, 0x46);
  draw(statText(0), hh + py);
  color(false);
  px += scaleWidth(s, 0x1E);
  draw(line(0x12), hh + py);
  color(true);
  px += scaleWidth(s, 0x82);
  draw(statText(0xD), hh + py);
  color(false);
  px -= scaleWidth(s, 0x14A);
  py += scaleHeight(s, 0x14);
  draw(line(0x13), hh + py);
  color(true);
  px += scaleWidth(s, 0x3C);
  draw(statText(9), hh + py);
  color(false);
  px += scaleWidth(s, 0x28);
  draw(line(0x14), hh + py);
  color(true);
  px += scaleWidth(s, 0x46);
  draw(statText(10), hh + py);
  color(false);
  px += scaleWidth(s, 0x1E);
  draw(line(0x15), hh + py);
  color(true);
  px += scaleWidth(s, 0x50);
  draw(statText(0xC), hh + py);
  color(false);
  px -= scaleWidth(s, 0x118);
  py += scaleHeight(s, 0x14);
  draw(line(0x16), hh + py);
  color(true);
  px += scaleWidth(s, 100);
  draw(statText(0xB), hh + py);
  color(false);
  // "Signs" and "Interests": two lines "<label> : {I<color>} <text>", the second after a newline and white.
  char colorCode[24];
  std::snprintf(colorCode, sizeof colorCode, "%03d%03d%03d", first.colorR, first.colorG, first.colorB);
  const std::string signs = line(0x17) + " : {I" + colorCode + "} " + statText(0xF);
  const std::string both = signs + "\n{I255255255}" + line(0x18) + " : {I" + colorCode + "} " + statText(0xE);
  px -= scaleWidth(s, 100);
  const int top = py + scaleHeight(s, 0x14);
  drawTextBox(env, px, top, w + px, hh + py + scaleHeight(s, 0x14), both, params);
}

// Coordinates already in screen pixels. The number uses font 'J' (0x4a); the panel's params keep font 'C' (0x43) afterwards,
// used by the next labels. Frame: four lines (flags 0x14, priority 6); fill: a gradient (0xC) then a flat quad (4).
void drawStatValueGauge(int x, int y, uint32_t color, int value, int height, TextRenderParams& params, UiDrawEnv& env) {
  ORIG_ADDR(0x0049ce60);  // DrawStatValueGauge
  const TextScreen& s = env.text.screen;
  char number[16];
  std::snprintf(number, sizeof number, "%d", value);
  params.font = 0x4A;
  drawTextBox(env, x + 5, y, scaleWidth(s, 100) + x, height + y, number, params);
  params.font = 0x43;
  const uint32_t frame = pack(100, 0x32, 0x32, 0x32);
  const int half = height / 2;
  const int middle = y + half;
  const int two = scaleHeight(s, 2), right = scaleWidth(s, 200) + x;
  const int top = middle - two - 1, bottom = two + y + 1 + half;
  const auto line = [&](int x0, int y0, int x1, int y1) {
    render::Ui2dLine l;
    l.v[0] = {x0, y0, frame};
    l.v[1] = {x1, y1, 0};
    l.flags = 0x14;
    if (env.list != nullptr) env.list->queueLine(l, 6);
  };
  line(x, top, right, top);
  line(right, bottom, right, top);
  line(right, bottom, x, bottom);
  line(x, top, x, bottom);
  const int fill = scaleWidth(s, value);
  const int barTop = middle - two, barBottom = two + y + half;
  render::Ui2dQuad q;
  q.v[0] = {fill - 1 + x, barTop, color};
  q.v[1] = {fill - 1 + x, barBottom, color};
  q.v[2] = {fill + 4 + x, barBottom, 0};
  q.v[3] = {fill + 4 + x, barTop, 0};
  q.flags = render::kUi2dGouraud | render::kUi2dAlpha;
  if (env.list != nullptr) env.list->queueQuad(q, 6);
  q.v[0] = {x + 1, barTop, color};
  q.v[1] = {fill - 1 + x, barTop, color};
  q.v[2] = {fill - 1 + x, barBottom, 0};
  q.v[3] = {x + 1, barBottom, 0};
  q.flags = render::kUi2dAlpha;
  if (env.list != nullptr) env.list->queueQuad(q, 6);
}

// Health state = stat 0x13 / 41 (0 to 4: lines 0x24 to 0x28, else none).
void drawCharacterVitalsPanel(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0049ca30);  // DrawCharacterVitalsPanel
  const TextScreen& s = env.text.screen;
  const int x0 = elementScreenX(page, e), y0 = elementScreenY(page, e);
  const uint32_t color = pack(100, e.display.colorR, e.display.colorG, e.display.colorB);
  const int half = scaleWidth(s, e.display.w / 2);
  const int h20 = scaleHeight(s, 0x14);
  const int w = scaleWidth(s, e.display.w), hh = scaleWidth(s, e.display.h);
  int px = scaleWidth(s, x0), py = scaleHeight(s, y0);
  TextRenderParams params = buildUiElementRenderParams(e, nullptr, env.text);
  const auto line = [&](int n) { return h.textLine ? h.textLine(n) : std::string(); };
  const auto stat = [&](int n) { return h.characterStat ? h.characterStat(n) : 0; };
  const auto label = [&](int n) { drawTextBox(env, px, py, w + px, hh + py, line(n), params); };
  const auto gauge = [&](int n) { drawStatValueGauge(px + half, py, color, stat(n), h20, params, env); };
  label(0x19);
  gauge(1);
  py += scaleHeight(s, 0x1E);
  label(0x1A);
  gauge(0x10);
  py += scaleHeight(s, 0x1E);
  label(0x1B);
  px += half;
  const int state = stat(0x13) / 0x29;
  // Out of 0..4 asks for line -1: `GetTextLineByIndex` writes nothing, the 32-byte buffer keeps line 0x1B, drawn a second time.
  drawTextBox(env, px, py, w + px, hh + py, line(state >= 0 && state <= 4 ? 0x24 + state : 0x1B), params);
  px -= half;
  py += scaleHeight(s, 0x1E);
  label(0x1C);
  gauge(0x11);
  py += scaleHeight(s, 0x1E);
  label(0x1D);
  gauge(3);
  py += scaleHeight(s, 0x1E);
  label(0x1E);
  gauge(0x12);
  py += scaleHeight(s, 0x1E);
  label(0x1F);
  gauge(2);
}

bool runPreDrawHook(uint32_t address, const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& state) {
  switch (address) {
    case 0x0047b180: drawUiListEntries(e, page, env, state); return true;
    case 0x0047b470: drawUiListHighlight(e, page, env, state); return true;
    case 0x0047a510: drawSaveSlotEntryText(e, page, env, state); return true;
    case 0x00477e00: drawUiSaveThumbnail(e, page, env, state); return true;
    case 0x00493380: drawOptionElementText(e, page, env, state); return true;
    case 0x0049c090: drawSelectedListEntryQuad(e, page, env, state); return true;
    case 0x00477f60: drawScenarTextElement(e, page, env, state); return true;
    case 0x004780a0: renderUiElementByType(e, page, env, state); return true;
    case 0x00477ed0: drawUiNoiseOverlay(e, page, env, state); return true;
    case 0x00477ca0: blitUiElementSurface(e, page, env, state); return true;
    case 0x0049e6f0: drawAreaLocationOverlay(e, page, env, state); return true;
    case 0x004adad0: drawSceneTimerPage(e, page, env, state); return true;
    case 0x0049c2b0: drawCharacterStatPanel(e, page, env, state); return true;
    case 0x0049ca30: drawCharacterVitalsPanel(e, page, env, state); return true;
    case 0x0049df30: drawCinematicSceneSprite(0, e, page, env, state); return true;
    case 0x0049dee0: drawCinematicSceneSprite(1, e, page, env, state); return true;
    case 0x0049df80: drawCinematicSceneSprite(2, e, page, env, state); return true;
    case 0x004779c0: drawAnimationScenePreview(e, page, env, state); return true;
    case 0x00477ad0: drawObjectScenePreview(e, page, env, state); return true;
    case 0x004782b0: drawActiveSceneSprite(e, page, env, state); return true;
    default: return false;
  }
}

}  // namespace omikron::game::ui

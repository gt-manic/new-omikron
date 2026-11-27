#include "game/ui_text.h"

#include <algorithm>

#include "core/orig_addr.h"

namespace omikron::game::ui {

namespace {

constexpr uint32_t kCopyUiElementDisplayText = 0x00476860;

uint8_t byteAtOrZero(const TextObject* object, size_t at) { return object && at < object->data.size() ? object->data[at] : 0; }

// The null-terminated string starting at `at`.
std::string cStringAt(const TextObject* object, size_t at) {
  std::string out;
  for (;; ++at) {
    const uint8_t b = byteAtOrZero(object, at);
    if (b == 0) break;
    out.push_back(static_cast<char>(b));
  }
  return out;
}

// Skips `index` null bytes, without passing the table length (`GetTextLineByIndex` / `CopyUiElementDisplayText`).
size_t skipLines(const TextObject* object, int index) {
  size_t at = 0;
  if (index != 0) {
    do {
      if (static_cast<int>(object->data.size()) <= static_cast<int>(at)) break;
      if (object->data[at] == 0) --index;
      ++at;
    } while (index != 0);
  }
  return at;
}

TextLayoutHost layoutHost(const UiTextEnv& env) {
  TextLayoutHost host;
  host.fonts = env.fonts;
  host.screen = env.screen;
  host.blinkOn = env.timer1;
  return host;
}

}  // namespace

std::string textLineByIndex(const TextObject* object, int index, int section) {
  ORIG_ADDR(0x004767e0);  // GetTextLineByIndex
  if (index < 0 || !object || object->data.empty()) return {};
  const size_t at = skipLines(object, static_cast<int16_t>(index));
  const std::string line = cStringAt(object, at);
  if (section == -1) return line;
  return parseTextSection(section, line.c_str());
}

std::string copyUiElementDisplayText(const TextObject* object, const UiElementView& element) {
  ORIG_ADDR(0x00476860);  // CopyUiElementDisplayText
  if (element.textIndex < 0 || !object || object->data.empty()) return {};
  const size_t at = skipLines(object, element.textIndex);
  const std::string line = cStringAt(object, at);
  if (element.flags(0x80000200u) == 0 && element.display.section != -1) return parseTextSection(element.display.section, line.c_str());
  return line;
}

TextRenderParams buildUiElementRenderParams(const UiElementView& e, const std::string* text, UiTextEnv& env) {
  ORIG_ADDR(0x004769a0);  // BuildUiElementRenderParams
  TextRenderParams p;
  p.flags = 1;

  // Element color, or white; halved when the element is not lit.
  uint8_t r, g, b;
  if (e.flags(0x80000001u) != 0) {
    r = g = b = 0xFF;
  } else {
    r = e.display.colorR;
    g = e.display.colorG;
    b = e.display.colorB;
  }
  int lit = 0;
  if (e.flags(0x40000008u) != 0) {
    lit = 1;
  } else if (e.flags(0x40000004u) != 0) {
    lit = env.timer1 ? 1 : 0;
  } else if (e.flags(0x40000002u) != 0) {
    if (e.flags(0x20000002u) != 0) lit = env.timer1 ? 1 : 0;
  } else if (e.flags(0x20000002u) != 0 && e.flags(0x20000001u) != 0) {
    lit = 1;
  }
  if (lit == 0) {
    r >>= 1;
    g >>= 1;
    b >>= 1;
  }
  p.color[0] = r;
  p.color[1] = g;
  p.color[2] = b;

  // Font: the original compares the byte to -1 in an EAX with non-zero high bytes, so the test always passes; 0xFF falls back to
  // the default font of `FindGlyphEntry`.
  p.font = e.display.font;
  p.flags |= 0x20;
  p.flags |= 0x8000;
  p.priority = e.display.layer;

  if (e.flags(0x80000004u) != 0) p.flags |= 2;
  else if (e.flags(0x80000008u) != 0) p.flags |= 4;
  else if (e.flags(0x80000010u) != 0) p.flags |= 8;
  else if (e.flags(0x80000020u) != 0) p.flags |= 0x10;

  if (e.flags(0x80000040u) != 0) p.flags |= 0x400;
  else if (e.flags(0x80000080u) != 0) p.flags |= 0x800;
  else if (e.flags(0x80000100u) != 0) p.flags |= 0x1000;

  // Scroll: how far the text overflows the box, capped by `g_nUiElementMaxWidth`.
  if (e.flags(0x80000002u) != 0) {
    p.offsetX = 0;
    p.flags |= 0x80;
    const int height = scaleHeight(env.screen, e.display.h);
    const int width = scaleWidth(env.screen, e.display.w);
    const int y = scaleHeight(env.screen, e.display.y);
    const int x = scaleWidth(env.screen, e.display.x);
    int scroll = 0;
    int newMax = env.maxWidth;
    if (text) {
      TextRenderParams measure;
      measure.flags = 0x40;
      TextRenderState state;
      const int measured = configureTextRenderer(state, layoutHost(env), x, y, width + x, height + y, *text, &measure);
      scroll = measured - height;
      if (scroll < 0) scroll = 0;
      newMax = scroll;
      if (env.maxWidth <= scroll) {
        scroll = env.maxWidth;
        newMax = env.maxWidth;
        if (env.maxWidth < 0) {
          scroll = 0;
          newMax = 0;
        }
      }
    }
    env.maxWidth = newMax;
    p.offsetY = static_cast<uint32_t>(scroll);
  }

  // Text section: the element's index, in bright red, with the current font and alignment.
  if (e.flags(0x80000200u) != 0 && e.display.section != -1) {
    const uint32_t before = p.flags;
    p.flags |= 0x200;
    p.sectionIndex = static_cast<uint32_t>(static_cast<int32_t>(e.display.section));
    p.sectionColor[0] = 0xFF;
    p.sectionColor[1] = 0;
    p.sectionColor[2] = 0;
    p.sectionMode = before & 0x1E;
    p.sectionFont = p.font;
  }
  return p;
}

std::string uiElementText(const UiElementView& e, UiTextEnv& env) {
  if (e.display.staticText != nullptr) {
    std::string text = e.display.staticText;
    if (text.size() > 0x100) text.resize(0x100);  // `strncpy(tampon, texte, 0x100)`
    return text;
  }
  if (e.textProvider == 0) return env.initialChar ? std::string(1, static_cast<char>(env.initialChar)) : std::string();
  if (e.textProvider == kCopyUiElementDisplayText) return copyUiElementDisplayText(env.textObject, e);
  const auto it = env.providers.find(e.textProvider);
  if (it == env.providers.end()) return env.initialChar ? std::string(1, static_cast<char>(env.initialChar)) : std::string();
  return it->second(e);
}

int traceText(UiTextEnv& env, int x, int y, int right, int bottom, const std::string& text, const TextRenderParams& params) {
  TextLayoutHost host = layoutHost(env);
  host.surface = env.surface;
  host.calls = env.calls;
  TextRenderState state;
  return configureTextRenderer(state, host, x, y, right, bottom, text, &params);
}

std::string drawUiElementText(const UiElementView& e, PagePosition page, UiTextEnv& env, TextRenderParams* paramsOut) {
  ORIG_ADDR(0x00476c70);  // RenderUiTextElement
  const int x = page.x + e.display.x;
  const int y = page.y + e.display.y;
  const std::string text = uiElementText(e, env);
  if (text.empty()) return text;
  const TextRenderParams params = buildUiElementRenderParams(e, &text, env);
  if (paramsOut) *paramsOut = params;
  TextLayoutHost host = layoutHost(env);
  host.surface = env.surface;
  host.calls = env.calls;
  TextRenderState state;
  configureTextRenderer(state, host, scaleWidth(env.screen, x), scaleHeight(env.screen, y), scaleWidth(env.screen, e.display.w + x), scaleHeight(env.screen, e.display.h + y), text, &params);
  return text;
}

int measureTextRenderHeight(const UiTextEnv& env, const std::string* text, int x, int y, int width, int height) {
  ORIG_ADDR(0x00478ca0);  // MeasureTextRenderHeight
  if (!text) return 0;
  TextRenderParams measure;
  measure.flags = 0x40;
  TextRenderState state;
  const int measured = configureTextRenderer(state, layoutHost(env), x, y, width + x, height + y, *text, &measure);
  return std::max(0, measured - height);
}

int measureTextBoxHeight(const UiTextEnv& env, const std::string& text, int x, int y, int right, int bottom, const TextRenderParams& params) {
  TextRenderParams measure = params;
  measure.flags |= 0x40;
  TextRenderState state;
  return configureTextRenderer(state, layoutHost(env), x, y, right, bottom, text, &measure);
}

int measureTextRenderMaxWidth(UiTextEnv& env, const std::string* text, int x, int y, int width, int height) {
  ORIG_ADDR(0x00478cf0);  // MeasureTextRenderMaxWidth
  if (!text) return 0;
  const int measured = measureTextRenderHeight(env, text, x, y, width, height);
  if (measured < env.maxWidth) {
    env.maxWidth = measured;
    return measured;
  }
  if (env.maxWidth < 0) env.maxWidth = 0;
  return env.maxWidth;
}

}  // namespace omikron::game::ui

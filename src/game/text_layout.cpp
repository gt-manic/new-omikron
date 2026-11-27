#include "game/text_layout.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

// Line buffer entry (6 bytes in the original: char, style start, red, green, blue, font).
struct LineEntry {
  uint8_t ch = 0;
  uint8_t newStyle = 0;
  uint8_t r = 0, g = 0, b = 0;
  uint8_t font = 0;
};

// C integer division (toward zero), for readability of the original's formulas.
int centered(int value) { return value / 2; }

}  // namespace

std::string parseTextSection(int level, const char* text) {
  ORIG_ADDR(0x0043fea0);  // ParseTextSection
  if (!text) return "{TEXT ERROR !}";
  bool done = false, error = false;
  int depth = 0;
  size_t count = 0;
  const char* start = text;
  const char* p = text;
  while (!done) {
    const char c = *p++;
    if (c == '\0') {
      error = true;
      done = true;
    } else if (c == '[') {
      ++depth;
      if (depth == 1) {
        if (level == 0) {
          count = 0;
          start = p;
        }
      } else {
        error = true;
      }
    } else if (c == ']') {
      --depth;
      if (depth != 0) {
        error = true;
      } else if (level == 0) {
        done = true;
      } else {
        --level;
      }
    } else {
      ++count;
    }
  }
  std::string out = error ? "{TEXT ERROR!}" : "";
  out.append(start, count);
  return out;
}

int configureTextRenderer(TextRenderState& state, const TextLayoutHost& host, int x, int y, int right, int bottom, std::string_view text, const TextRenderParams* params) {
  ORIG_ADDR(0x0043f180);  // ConfigureTextRenderer
  state = TextRenderState{};  // colors 0xFF, font 'J', priority 0xB, flags and mode 2, section 0xFFFFFFFF, rest 0
  state.top = y;
  state.left = x;
  state.bottom = bottom;
  state.right = right;
  bool measureOnly = false, raw = false;
  if (params) {
    const uint32_t f = params->flags;
    if (f & 0x1) {
      state.colorR = params->color[0];
      state.colorG = params->color[1];
      state.colorB = params->color[2];
    }
    if (f & 0x2) state.flags = 2;
    else if (f & 0x4) state.flags = 4;
    else if (f & 0x10) state.flags = 0x10;
    else if (f & 0x8) state.flags = 8;
    if (f & 0x400) state.flags |= 0x400;
    else if (f & 0x800) state.flags |= 0x800;
    else if (f & 0x1000) state.flags |= 0x1000;
    if (f & 0x8000) state.priority = params->priority;
    if (f & 0x20) state.fontCode = static_cast<int>(params->font);
    measureOnly = (f & 0x40) != 0;
    if (f & 0x80) {
      state.offsetX = params->offsetX;
      state.offsetY = params->offsetY;
    }
    if (f & 0x200) {
      state.sectionIndex = params->sectionIndex;
      state.sectionR = params->sectionColor[0];
      state.sectionG = params->sectionColor[1];
      state.sectionB = params->sectionColor[2];
      state.sectionFont = static_cast<int>(params->sectionFont);
      state.sectionMode = params->sectionMode;
      if ((state.sectionMode & 0x1E) == 0) state.sectionMode |= 2;
      state.sectionEffect = params->sectionEffect;
    }
    if (f & 0x2000) state.effectParam = params->effectParam;
    if (f & 0x4000) state.flags |= 0x4000;
    raw = (f & 0x10000) != 0;
  }
  if (host.screen.lowResolution()) {
    state.fontCode = 'L';
    state.sectionFont = 'L';
  }
  return formatTextString(state, host, text, measureOnly, raw);
}

// Mirrors the original's locals one by one (jump tables at 0x43fdd0 / 0x43fe0c and 0x43fe74 / 0x43fe88), including two
// quirks: the last-space pointer (`breakBuf`) is NEVER reset between lines, and a section does not restore the local
// flags (see `[`).
int formatTextString(TextRenderState& g, const TextLayoutHost& host, std::string_view text, bool measureOnly, bool raw) {
  ORIG_ADDR(0x0043f3e0);  // FormatTextString
  if (host.fonts == nullptr) return g.top;  // no fonts: nothing to lay out
  const FontSet& fonts = *host.fonts;
  const auto byteAt = [&](size_t i) -> uint8_t { return i < text.size() ? static_cast<uint8_t>(text[i]) : 0; };
  if (byteAt(0) == 0) return g.top;

  // Locals, with the original's stack offsets in brackets.
  size_t p = 0;                          // [0x1c74] text
  int sectionCount = -1;                 // [0x38] 0xFFFFFFFF
  bool command = false;                  // [0x3c] between `{` and `}`
  std::vector<LineEntry> line(0x400);    // [0x470] line buffer
  std::optional<size_t> lineEnd_;        // [0x14] current line end (none: no line started)
  std::optional<size_t> breakBuf;        // [0x28] last space entry
  constexpr size_t kNoResume = SIZE_MAX;
  size_t resume = kNoResume;             // [0x20] text resume after the last space (null: kNoResume)
  bool needStyle = false;                // [0x24] next entry opens a style run
  bool endOfLine = false;                // [0x2c]
  bool finished = false;                 // [0x30]
  int lineWidth = 0;                     // [0x48] current line width
  const int available = g.right - g.left;  // [0x5c]
  int xOrigin = g.left;                  // [0x44]
  int maxY = g.top;                      // [0x40] largest line y reached
  uint32_t localFlags = g.flags;         // [0x10]
  // What the section's `[` replaces, restored at `]`.
  uint32_t savedFlags = g.flags;
  int savedFont = g.fontCode;
  uint32_t savedEffect = g.effectParam;
  std::array<uint8_t, 3> savedColor = {g.colorR, g.colorG, g.colorB};
  uint8_t c = 0;

  const auto lineHeight = [&](int fontCode) { return static_cast<int>(fonts.find(fontCode).metrics.lineHeight); };
  const auto at = [&](size_t index) -> LineEntry& {
    if (index >= line.size()) line.resize(index + 0x100);
    return line[index];
  };

  int y;
  if (g.flags & kTextAnchorBottom) {
    y = g.bottom - lineHeight(g.fontCode);
  } else {
    y = g.top;
    if (g.flags & kTextAnchorMiddle) y = centered((g.bottom - lineHeight(g.fontCode)) - g.top) + g.top;
  }

  TextSurface scratch;  // empty surface: DrawTextString draws nothing, same return values
  TextSurface& surface = host.surface ? *host.surface : scratch;

  // Three-digit numbers of commands `I` and `X`.
  const auto digits3 = [&](size_t at3) { return (byteAt(at3) - 0x30) * 100 + (byteAt(at3 + 1) - 0x30) * 10 + (byteAt(at3 + 2) - 0x30); };

  for (;;) {
    endOfLine = false;
    c = byteAt(p);
    ++p;
    bool toTail = true;  // false: the command jumps to the end of the iteration (0x43fdab), skipping the flush check

    if (c == '{' && !raw) {
      command = true;
    } else if (c == '}' && !raw) {
      command = false;
    } else if (c == '[' && !raw) {
      ++sectionCount;
      if (static_cast<uint32_t>(sectionCount) == g.sectionIndex) {
        // The section takes the pending color, font, flags and effect. LOCAL flags do not change, so the next flush draws
        // with the section flags in `g.flags`, then the local flags overwrite them.
        savedColor = {g.colorR, g.colorG, g.colorB};
        savedFlags = g.flags;
        savedEffect = g.effectParam;
        savedFont = g.fontCode;
        g.colorR = g.sectionR;
        g.colorG = g.sectionG;
        g.colorB = g.sectionB;
        g.fontCode = g.sectionFont;
        g.flags = g.sectionMode;
        g.effectParam = g.sectionEffect;
      }
    } else if (c == ']' && !raw) {
      if (static_cast<uint32_t>(sectionCount) == g.sectionIndex) {
        g.colorR = savedColor[0];
        g.colorG = savedColor[1];
        g.colorB = savedColor[2];
        g.fontCode = savedFont;
        g.flags = savedFlags;
        g.effectParam = savedEffect;
      }
    } else if (!command) {
      if (!lineEnd_) {
        lineEnd_ = 0;
        lineWidth = 0;
        resume = kNoResume;
        needStyle = true;
      }
      if (c != '\r') {
        if (c == '\n') {
          resume = kNoResume;
          endOfLine = true;
        } else {
          bool store = true;
          const int step = fonts.glyphAdvance(c, g.fontCode);
          const int total = lineWidth + step;
          if (total > available) {
            if (breakBuf || c == ' ' || c == 0) {
              store = false;
              if (breakBuf) lineEnd_.reset();
              endOfLine = true;
            }
            // No break point and not a space: stored anyway (a word longer than the line overflows).
          } else if (c == ' ') {
            breakBuf = lineEnd_;
            resume = p;
          } else if (c == 0) {
            store = false;
            endOfLine = true;
            resume = p - 1;
          }
          if (store) {
            LineEntry& e = at(*lineEnd_);
            e.ch = c;
            e.newStyle = needStyle ? 1 : 0;
            if (needStyle) {
              if ((localFlags & kTextBlink) && host.blinkOn) {
                e.r = 0xFF;
                e.g = 0;
                e.b = 0;
              } else {
                e.r = g.colorR;
                e.g = g.colorG;
                e.b = g.colorB;
              }
              needStyle = false;
              e.font = static_cast<uint8_t>(g.fontCode);
            }
            ++*lineEnd_;
          }
          lineWidth = total;
        }
      }
    } else {
      switch (c) {
        case 0:
          finished = true;
          break;
        case 'B':
          needStyle = true;
          localFlags ^= kTextBlink;
          toTail = false;
          break;
        case 'C':
          localFlags = (localFlags & 0xFFFFFFE9u) | 8;
          toTail = false;
          break;
        case 'D':
          localFlags = (localFlags & 0xFFFFFFE5u) | 4;
          toTail = false;
          break;
        case 'E':
          needStyle = true;
          g.effectParam = byteAt(p);
          ++p;
          toTail = false;
          break;
        case 'F':
          localFlags = (localFlags & 0xFFFFFFF1u) | 0x10;
          break;  // goes through the flush check
        case 'G':
          localFlags = (localFlags & 0xFFFFFFE3u) | 2;
          toTail = false;
          break;
        case 'H':
          g.top = 0;
          localFlags = (localFlags & 0xFFFFE7FFu) | 0x400;
          y = 0;
          toTail = false;
          break;
        case 'I':
          needStyle = true;
          g.colorR = static_cast<uint8_t>(digits3(p));
          g.colorG = static_cast<uint8_t>(digits3(p + 3));
          g.colorB = static_cast<uint8_t>(digits3(p + 6));
          p += 9;
          toTail = false;
          break;
        case 'L':
          localFlags = (localFlags & 0xFFFFEBFFu) | 0x800;
          y = g.bottom - lineHeight(g.fontCode);
          toTail = false;
          break;
        case 'M':
          localFlags = (localFlags & 0xFFFFF3FFu) | 0x1000;
          y = centered((g.bottom - lineHeight(g.fontCode)) - g.top) + g.top;
          toTail = false;
          break;
        case 'X': {
          const int px = digits3(p) & 0xFF;
          const int py = digits3(p + 3) & 0xFF;
          p += 6;
          xOrigin = px * host.screen.width / 100;
          y = py * host.screen.height / 100;
          if (xOrigin < g.left) g.left = xOrigin;
          if (y < g.top) g.top = y;
          break;  // goes through the flush check
        }
        case 'f':
          if (host.screen.lowResolution()) {
            ++p;  // below 640 x 480 the font character is skipped
          } else {
            needStyle = true;
            g.fontCode = byteAt(p);
            ++p;
          }
          toTail = false;
          break;
        case 'g':
          toTail = false;
          break;
        default:
          break;  // unknown letter: flush check
      }
    }

    if (toTail && (endOfLine || ((localFlags ^ g.flags) & 0x1C1E) != 0)) {
      if (lineEnd_ || breakBuf) {
        if (!measureOnly) {
          const size_t end = lineEnd_ ? *lineEnd_ : *breakBuf;
          at(end).ch = 0;
          at(end).newStyle = 1;
          if (line[0].ch != 0) {
            // Line width, with each run's font.
            int width = 0;
            int font = g.fontCode;
            for (size_t i = 0;; ++i) {
              const LineEntry e = at(i);
              if (e.newStyle) font = e.font;
              if (e.ch == 0) break;
              width += fonts.glyphAdvance(e.ch, font);
            }
            // Alignment from the GLOBAL flags (those of the buffered text).
            int x = xOrigin - static_cast<int>(g.offsetX);
            const int yDraw = y - static_cast<int>(g.offsetY);
            switch (g.flags & kTextAlignMask) {
              case kTextAlignRight:
                x = g.right - width;
                break;
              case kTextAlignCenter:
                x = centered(g.right - width - g.left) + g.left;
                break;
              default:
                break;  // left (2), flush (0x10) and anything else: left edge
            }
            // A style run ends when the next entry opens a style, or at the line end.
            std::string segment;
            uint8_t r = 0, gr = 0, b = 0;
            font = g.fontCode;
            for (size_t i = 0;; ++i) {
              const LineEntry e = at(i);
              if (e.newStyle) {
                r = e.r;
                gr = e.g;
                b = e.b;
                font = e.font;
                segment.clear();
              }
              if (e.ch != 0) segment.push_back(static_cast<char>(e.ch));
              if (e.ch == 0 || at(i + 1).newStyle != 0) {
                const TextClip clip{g.left, g.top, g.right, g.bottom};
                const DrawTextResult result = drawTextString(fonts, host.screen, surface, x, yDraw, segment, r, gr, b, font, &clip);
                // The terminator's empty run is a no-op call.
                if (host.calls && !segment.empty()) host.calls->push_back({x, yDraw, segment, r, gr, b, font, g.priority, result.blit});
                x = result.nextX;
              }
              if (e.ch == 0) break;
            }
          }
        }
        if (resume != kNoResume) {
          p = resume;
          resume = kNoResume;
          c = byteAt(p);
        }
        if (c == 0) finished = true;
      }
      lineEnd_.reset();
      g.flags = localFlags;
      if (endOfLine) {
        y += lineHeight(g.fontCode) * 120 / 100;
        if (y > maxY) maxY = y;
      }
    }

    if (finished) return maxY - g.top;
  }
}

}  // namespace omikron::game

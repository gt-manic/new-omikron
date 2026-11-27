#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "game/ui_text.h"

using namespace omikron;
using namespace omikron::game;
using namespace omikron::game::ui;

namespace {

UiElementView element(uint32_t f30 = 0, uint32_t f34 = 0, uint32_t f38 = 0) {
  UiElementView e;
  e.display = {10, 20, 100, 30, 200, 100, 50, 6, 0, nullptr, -1, 'D'};
  e.f30 = f30;
  e.f34 = f34;
  e.f38 = f38;
  return e;
}

TextObject table(const std::string& text) { return TextObject{std::vector<uint8_t>(text.begin(), text.end())}; }

}  // namespace

TEST_CASE("UI text: GetObjectRenderFlags picks the word by its group bit") {
  CHECK(renderFlags(0xFFFFFFFF, 0, 0, 0x20000003) == 0x00000003);          // the group bit is not returned
  CHECK(renderFlags(0, 0xFFFFFFFF, 0, 0x40000006) == 0x00000006);
  CHECK(renderFlags(0, 0, 0xFFFFFFFF, 0x80000010) == 0x00000010);
  CHECK(renderFlags(0x1, 0x2, 0x4, 0x00000007) == 0);                      // no group bit
  CHECK(renderFlags(0x20000001, 0x40000002, 0x80000004, 0x20000001) == 1);
  CHECK(renderFlags(0x20000001, 0x40000002, 0x80000004, 0x60000003) == 1);  // group 0x20000000 wins
}

TEST_CASE("UI text: GetTextLineByIndex and CopyUiElementDisplayText") {
  const TextObject t = table(std::string("Zero\0One\0[a][b]Two\0Three", 25));
  CHECK(textLineByIndex(&t, 0, -1) == "Zero");
  CHECK(textLineByIndex(&t, 1, -1) == "One");
  CHECK(textLineByIndex(&t, 2, -1) == "[a][b]Two");
  CHECK(textLineByIndex(&t, 2, 1) == "b");           // section 1
  CHECK(textLineByIndex(&t, 3, -1) == "Three");
  CHECK(textLineByIndex(&t, 9, -1).empty());         // past the end of the table
  CHECK(textLineByIndex(&t, -1, -1).empty());
  CHECK(textLineByIndex(nullptr, 0, -1).empty());

  UiElementView e = element();
  e.textIndex = 2;
  e.display.section = 0;
  CHECK(copyUiElementDisplayText(&t, e) == "a");      // section cut out
  e.f38 = 0x80000200;
  CHECK(copyUiElementDisplayText(&t, e) == "[a][b]Two");  // flag 0x80000200: whole line, the section is picked at draw time
  e.textIndex = -1;
  CHECK(copyUiElementDisplayText(&t, e).empty());
}

TEST_CASE("UI text: element color and brightness") {
  UiTextEnv env;
  SUBCASE("no flag: dim, color halved") {
    const auto p = buildUiElementRenderParams(element(), nullptr, env);
    CHECK(p.color[0] == 100);
    CHECK(p.color[1] == 50);
    CHECK(p.color[2] == 25);
    CHECK((p.flags & 1) != 0);
  }
  SUBCASE("0x40000008: always lit") {
    const auto p = buildUiElementRenderParams(element(0, 0x40000008), nullptr, env);
    CHECK(p.color[0] == 200);
  }
  SUBCASE("0x40000004: follows timer 1") {
    env.timer1 = true;
    CHECK(buildUiElementRenderParams(element(0, 0x40000004), nullptr, env).color[0] == 200);
    env.timer1 = false;
    CHECK(buildUiElementRenderParams(element(0, 0x40000004), nullptr, env).color[0] == 100);
  }
  SUBCASE("0x40000002: timer only when the element is selected (0x20000002)") {
    env.timer1 = true;
    CHECK(buildUiElementRenderParams(element(0, 0x40000002), nullptr, env).color[0] == 100);
    CHECK(buildUiElementRenderParams(element(0x20000002, 0x40000002), nullptr, env).color[0] == 200);
  }
  SUBCASE("selected and focused (0x20000002 + 0x20000001) without 0x4000000x flags: lit") {
    CHECK(buildUiElementRenderParams(element(0x20000003), nullptr, env).color[0] == 200);
    CHECK(buildUiElementRenderParams(element(0x20000002), nullptr, env).color[0] == 100);
  }
  SUBCASE("0x80000001: white, then brightness") {
    CHECK(buildUiElementRenderParams(element(0, 0, 0x80000001), nullptr, env).color[0] == 127);
    CHECK(buildUiElementRenderParams(element(0, 0x40000008, 0x80000001), nullptr, env).color[0] == 255);
  }
}

TEST_CASE("UI text: render params alignment, anchor, font, priority and section") {
  UiTextEnv env;
  auto p = buildUiElementRenderParams(element(), nullptr, env);
  CHECK(p.font == 'D');
  CHECK((p.flags & 0x20) != 0);
  CHECK((p.flags & 0x8000) != 0);
  CHECK(p.priority == 6);
  CHECK((p.flags & 0x1E) == 0);

  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000004), nullptr, env).flags & 0x1E) == 2);
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000008), nullptr, env).flags & 0x1E) == 4);
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000010), nullptr, env).flags & 0x1E) == 8);
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000020), nullptr, env).flags & 0x1E) == 0x10);
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000004 | 0x80000008), nullptr, env).flags & 0x1E) == 2);  // the first one wins
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000040), nullptr, env).flags & 0x1C00) == 0x400);
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000080), nullptr, env).flags & 0x1C00) == 0x800);
  CHECK((buildUiElementRenderParams(element(0, 0, 0x80000100), nullptr, env).flags & 0x1C00) == 0x1000);

  // Section: only with flag 0x80000200 and a section index; the current alignment is reused.
  UiElementView s = element(0, 0, 0x80000200 | 0x80000008);
  s.display.section = 3;
  const auto sp = buildUiElementRenderParams(s, nullptr, env);
  CHECK((sp.flags & 0x200) != 0);
  CHECK(sp.sectionIndex == 3);
  CHECK(sp.sectionColor[0] == 0xFF);
  CHECK(sp.sectionColor[1] == 0);
  CHECK(sp.sectionMode == 4);
  CHECK(sp.sectionFont == 'D');
  s.display.section = -1;
  CHECK((buildUiElementRenderParams(s, nullptr, env).flags & 0x200) == 0);
}

TEST_CASE("UI text: scaling from 640 x 480") {
  TextScreen s;
  s.width = 1280;
  s.height = 720;
  CHECK(scaleWidth(s, 100) == 200);
  CHECK(scaleHeight(s, 100) == 150);
  CHECK(scaleWidth(s, -3) == -6);
  s.width = 320;
  CHECK(scaleWidth(s, 5) == 2);   // 1600 / 640 = 2
  CHECK(scaleWidth(s, -5) == -2); // division truncates toward zero
}

TEST_CASE("UI text: element text, static or provided") {
  UiTextEnv env;
  UiElementView e = element();
  e.display.staticText = "static";
  CHECK(uiElementText(e, env) == "static");
  e.display.staticText = nullptr;
  CHECK(uiElementText(e, env).empty());  // neither text nor provider
  e.textProvider = 0x1234;
  CHECK(uiElementText(e, env).empty());  // unknown provider: the buffer keeps its first byte
  env.providers[0x1234] = [](const UiElementView&) { return std::string("provided"); };
  CHECK(uiElementText(e, env) == "provided");
  e.textProvider = 0x00476860;
  const TextObject t = table(std::string("A\0B", 3));
  env.textObject = &t;
  e.textIndex = 1;
  CHECK(uiElementText(e, env) == "B");
  const std::string longText(300, 'x');
  UiElementView l = element();
  std::string keep = longText;
  l.display.staticText = keep.c_str();
  CHECK(uiElementText(l, env).size() == 0x100);  // strncpy(…, 0x100)
}

// Every UI element of the game: the original `RenderUiTextElement` machine code run on each, with 10 flag variants, 4 screens,
// timers, scrolls and string tables, against the port. The file keeps only hashes.
TEST_CASE("UI text: UI element text matches the original machine code") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  const auto loaded = FontSet::load(files);
  REQUIRE(loaded.ok());
  const FontSet& fonts = loaded.value();

  std::ifstream in(std::string(OMIKRON_TEST_DATA_DIR) + "/ui_text_golden.tsv");
  REQUIRE(in.good());
  std::map<std::string, TextObject> categories;
  std::string line;
  size_t cases = 0, withCalls = 0, scrolled = 0, sections = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> f;
    {
      std::string cur;
      for (char c : line) {
        if (c == '\t') {
          f.push_back(cur);
          cur.clear();
        } else {
          cur.push_back(c);
        }
      }
      f.push_back(cur);
    }
    REQUIRE(f.size() == 14);
    const int id = std::stoi(f[0]);
    const size_t index = static_cast<size_t>(std::stoul(f[1]));
    REQUIRE(index < static_cast<size_t>(kElementDefCount));

    UiElementView e;
    e.display = kElementDisplay[index];
    e.f30 = static_cast<uint32_t>(std::stoul(f[2]));
    e.f34 = static_cast<uint32_t>(std::stoul(f[3]));
    e.f38 = static_cast<uint32_t>(std::stoul(f[4]));
    e.textIndex = static_cast<int16_t>(kElementDefs[index].id & 0xFFFF);
    e.textProvider = kElementDefs[index].text;

    UiTextEnv env;
    env.fonts = &fonts;
    env.screen.width = std::stoi(f[5]);
    env.screen.height = std::stoi(f[6]);
    env.timer1 = f[7] == "1";
    env.maxWidth = std::stoi(f[8]);
    const std::string& category = f[9];
    if (!categories.count(category)) {
      const auto bytes = files.read("IAM/" + category);
      REQUIRE_MESSAGE(bytes.ok(), category);
      categories[category] = TextObject{bytes.value()};
    }
    env.textObject = &categories[category];
    std::vector<TextCall> calls;
    env.calls = &calls;
    // Providers other than CopyUiElementDisplayText: the generator's deterministic text.
    for (int k = 0; k < kElementDefCount; ++k) {
      const uint32_t provider = kElementDefs[k].text;
      if (provider == 0 || provider == 0x00476860 || env.providers.count(provider)) continue;
      env.providers[provider] = [provider](const UiElementView& view) {
        std::ostringstream text;
        text << "P" << std::hex << provider << std::dec << "." << view.textIndex;
        std::string out = text.str();
        if (view.textIndex & 1) out += " the quick brown fox jumps over the lazy dog and keeps running across the wide open field until the sun goes down";
        return out;
      };
    }
    const PagePosition page = {static_cast<int16_t>(std::stoi(f[10])), static_cast<int16_t>(std::stoi(f[11]))};

    TextRenderParams params;
    const std::string drawn = drawUiElementText(e, page, env, &params);

    // The parameter block in the original layout (0x40 bytes), then the scroll and the calls.
    std::vector<uint8_t> stream(0x40, 0);
    const auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&stream[at], &v, 4); };
    if (!drawn.empty()) {
      put32(0, params.flags);
      for (int k = 0; k < 3; ++k) stream[4 + static_cast<size_t>(k)] = params.color[k];
      put32(8, params.font);
      put32(0xC, params.offsetX);
      put32(0x10, params.offsetY);
      put32(0x14, params.effectParam);
      put32(0x28, params.priority);
      put32(0x2C, params.sectionIndex);
      for (int k = 0; k < 3; ++k) stream[0x30 + static_cast<size_t>(k)] = params.sectionColor[k];
      put32(0x34, params.sectionFont);
      put32(0x38, params.sectionMode);
      put32(0x3C, params.sectionEffect);
    }
    const auto append32 = [&](int32_t v) {
      const auto* b = reinterpret_cast<const uint8_t*>(&v);
      stream.insert(stream.end(), b, b + 4);
    };
    append32(env.maxWidth);
    size_t callCount = 0;
    for (const TextCall& c : calls) {
      if (c.text.empty()) continue;
      ++callCount;
      append32(c.x);
      append32(c.y);
      stream.push_back(c.r);
      stream.push_back(c.g);
      stream.push_back(c.b);
      stream.push_back(0);
      append32(c.font);
      append32(static_cast<int32_t>(c.priority));
      stream.insert(stream.end(), c.text.begin(), c.text.end());
      stream.push_back(0);
    }
    uint64_t h = 0xCBF29CE484222325ULL;
    for (uint8_t b : stream) h = (h ^ b) * 0x100000001B3ULL;
    CHECK_MESSAGE(h == std::stoull(f[12], nullptr, 16), "case " << id << " element " << index << " screen " << f[5] << "x" << f[6] << ": hash differs (" << callCount << " calls)");
    ++cases;
    if (callCount > 0) ++withCalls;
    if (params.offsetY != 0) ++scrolled;
    if ((params.flags & 0x200) != 0) ++sections;
  }
  CHECK(cases > 1800);
  MESSAGE("cases " << cases << ", drawn " << withCalls << ", scrolled " << scrolled << ", with section " << sections);
}

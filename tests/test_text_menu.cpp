#include <doctest/doctest.h>

#include <variant>

#include "game/text_menu.h"

using namespace omikron;
using namespace omikron::game;

namespace {

TextLayoutHost host640() {
  TextLayoutHost host;
  host.screen.width = 640;
  host.screen.height = 480;
  return host;  // no fonts: layout draws nothing and returns the block top
}

}  // namespace

// `DrawTextMenuPanel` (0x4400d0): a choice menu gets an alpha background raised by 0x20 and two arrows whose alpha follows the
// real-time milliseconds.
TEST_CASE("DrawTextMenuPanel: a choice menu has an alpha background and two arrows") {
  TextMenu menu;
  menu.active = true;
  menu.palette = kTextMenuPaletteChoices;
  menu.items.push_back({true, 0xFFFFFF, "un", 0x20, 0, 600, 0x60});
  render::Ui2dList list;
  drawTextMenuPanel(menu, 0, 400, 0, 479, 3, 500, host640(), list);
  const auto commands = list.insertionOrder();
  REQUIRE(commands.size() == 3);
  const auto* quad = std::get_if<render::Ui2dQuad>(&commands[0]->payload);
  REQUIRE(quad != nullptr);
  CHECK(commands[0]->priority == 10);
  CHECK(quad->flags == render::kUi2dAlpha);
  CHECK(quad->v[0].x == 0x12);
  CHECK(quad->v[0].y == 400 - 0x20 - 8);
  CHECK(quad->v[0].color == 0x80002040u);
  CHECK(quad->v[2].x == 640 - 0x12);
  CHECK(quad->v[2].y == 480 - 0x12);
  const auto* up = std::get_if<render::Ui2dTriangle>(&commands[1]->payload);
  const auto* down = std::get_if<render::Ui2dTriangle>(&commands[2]->payload);
  REQUIRE(up != nullptr);
  REQUIRE(down != nullptr);
  CHECK(commands[1]->priority == 0xB);
  CHECK(up->v[0].x == 640 - 0x20);
  CHECK(up->v[0].y == 400 - 0x20 + 7);
  CHECK(up->v[2].x == 640 - 0x1D);
  CHECK(up->v[2].y == 400 - 0x20);
  CHECK(up->v[0].color == 0x7FFF0000u);  // 500 * 255 / 999 = 127
  CHECK(down->v[0].y == 479 - 7);
  CHECK(down->v[2].y == 479);
}

TEST_CASE("DrawTextMenuPanel: a dialogue line has a subtractive background raised by 4 and no arrow") {
  TextMenu menu;
  menu.active = true;
  menu.palette = kTextMenuPaletteLine;
  menu.items.push_back({false, 0xFFFFFF, "texte", 0x20, 0, 600, 60});
  render::Ui2dList list;
  drawTextMenuPanel(menu, 0, 420, 0, 479, 0, 0, host640(), list);
  const auto commands = list.insertionOrder();
  REQUIRE(commands.size() == 1);
  const auto* quad = std::get_if<render::Ui2dQuad>(&commands[0]->payload);
  REQUIRE(quad != nullptr);
  CHECK(quad->flags == render::kUi2dSubtractive);
  CHECK(quad->v[0].y == 420 - 4 - 8);
  CHECK(quad->v[0].color == 0x808080u);
}

TEST_CASE("DrawTextMenuPanel: without subtractive blending the background is black with no blend mode") {
  TextMenu menu;
  menu.active = true;
  menu.palette = kTextMenuPaletteLine;
  TextMenuBlend blend;
  blend.subtractive = false;
  render::Ui2dList list;
  drawTextMenuPanel(menu, 0, 420, 0, 479, 0, 0, host640(), list, blend);
  const auto* quad = std::get_if<render::Ui2dQuad>(&list.insertionOrder()[0]->payload);
  REQUIRE(quad != nullptr);
  CHECK(quad->flags == 0);
  CHECK(quad->v[0].color == 0u);
}

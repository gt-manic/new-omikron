#include <algorithm>
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

#include "core/game_files.h"
#include "game/display_modes.h"
#include "game/game_session.h"
#include "game/i2d.h"
#include "game/ui_hooks.h"

using namespace omikron::game;

namespace {

constexpr uint32_t kLeft = 0x1, kRight = 0x2, kUp = 0x4, kDown = 0x8, kOk = 0x10;

// Video page of the options screen (`game/options_screen`): rows "Resolution" (option 2) and "Select 3D Acceleration" (option 8)
// with a host simulating the window. No oracle trace opens this screen; tests follow the decompilation (ApplyDisplayModeIndex,
// SyncDisplayModeListOption, ApplyVideoModeOption, ProcessObjectMenuInput).
struct VideoPage {
  CharacterGlobals globals;
  struct TestHost : I2dScreens::Host {
  } host;
  struct Options : OptionsScreen::Host {
    std::vector<DisplayMode> modes = {{640, 480, 32}, {800, 600, 32}, {1280, 720, 32}, {1920, 1080, 32}};
    std::vector<std::pair<int, int>> applied;
    int changed = 0, saved = 0;
    std::vector<int> msaa = {2, 4, 8};  // what the GPU accepts
    bool msaaSupported(int samples) override { return std::find(msaa.begin(), msaa.end(), samples) != msaa.end(); }
    std::vector<DisplayMode> displayModes() override { return modes; }
    void applyDisplayMode(int w, int h) override { applied.emplace_back(w, h); }
    std::vector<bool> fullscreen;
    void applyFullscreen(bool on) override { fullscreen.push_back(on); }
    std::string graphicsDeviceName() override { return "Metal"; }
    void settingsChanged() override { ++changed; }
    void saveSettings() override { ++saved; }
  } options;
  I2dScreens ui{globals, host, nullptr, nullptr, &options};
  uint32_t now = 100000;

  explicit VideoPage(int width = 800, int height = 600, std::vector<OptionsScreen::Host::DisplayMode> screenModes = {}) {
    if (!screenModes.empty()) options.modes = std::move(screenModes);
    globals.gamePauseState = 2;
    globals.scriptStateValue = -1;
    options.settings().screenWidth = static_cast<uint16_t>(width);
    options.settings().screenHeight = static_cast<uint16_t>(height);
    REQUIRE(ui.open(0x09));
    ui.activateSlot(0x23);
    frame(0);
    press(kOk);  // the root: the first row opens the Video page
    frame(0);
  }
  void frame(uint32_t polled) {
    globals.polledInput = polled;
    ui.pollInput();
    now += 33;
    ui.update(now);
  }
  void press(uint32_t key) {
    frame(key);
    frame(0);
  }
  int currentOption() {
    ui::System& u = ui.ui();
    return u.element(u.selectedElement(u.widgetAt(0x004dd2a8))).listIndex;
  }
  bool goTo(int option) {
    for (int i = 0; i < 20; ++i) {
      if (currentOption() == option) return true;
      press(kDown);
    }
    return false;
  }
  int word(int option, int cell) { return ui.options().optionWord(option, static_cast<size_t>(cell)); }
  // "back" to the root (no setting changed: direct return, no confirmation), then the root's row `option`.
  void openFromRoot(int option) {
    REQUIRE(goTo(0x48));
    press(kOk);
    frame(0);
    REQUIRE(goTo(option));
    press(kOk);
    frame(0);
  }
  GameSettings& settings() { return options.settings(); }
};

}  // namespace

TEST_CASE("Video: mode list, mode names and current mode (`SyncDisplayModeListOption`)") {
  VideoPage page;
  const std::vector<std::string>* names = page.ui.options().displayNames(2);
  REQUIRE(names != nullptr);
  REQUIRE(names->size() == 4);
  CHECK((*names)[0] == "640 x 480 x 32 bpp");  // `EnumDisplayModeCallback` format: "%d x %d x %d bpp"
  CHECK((*names)[3] == "1920 x 1080 x 32 bpp");
  CHECK(page.word(2, 1) == 4);  // number of choices
  CHECK(page.word(2, 2) == 1);  // current choice: the `g_dwScreenResolution` mode (800 x 600)
  CHECK(page.word(2, 23) != 0);
}

TEST_CASE("Video: a size the screen does not offer is inserted in order, an unknown mode erases nothing") {
  VideoPage page(1280, 960);
  const std::vector<std::string>* names = page.ui.options().displayNames(2);
  REQUIRE(names != nullptr);
  REQUIRE(names->size() == 5);
  CHECK((*names)[3] == "1280 x 960 x 32 bpp");  // between 1280 x 720 (921 600 pixels) and 1920 x 1080
  CHECK(page.word(2, 2) == 3);
}

TEST_CASE("Video: more than 32 modes (the original's capacity) all stay in the list, and the last is reachable") {
  std::vector<OptionsScreen::Host::DisplayMode> many;
  for (int i = 0; i < 40; ++i) many.push_back({640 + 128 * i, 480 + 72 * i, 32});
  VideoPage page(800, 600, many);
  const std::vector<std::string>* names = page.ui.options().displayNames(2);
  REQUIRE(names != nullptr);
  REQUIRE(names->size() == 41);  // + 800 x 600, the current size
  CHECK(names->back() == "5632 x 3288 x 32 bpp");
  CHECK(page.word(2, 1) == 41);
  CHECK(page.word(2, 2) == 2);  // 800 x 600, after 640 x 480 and 768 x 552
  REQUIRE(page.goTo(2));
  for (int i = 0; i < 3; ++i) page.press(kLeft);  // to the first, then wrap: the last choice
  CHECK(page.word(2, 2) == 40);
  REQUIRE(!page.options.applied.empty());
  CHECK(page.options.applied.back() == std::pair<int, int>(5632, 3288));
}

TEST_CASE("Video: right and left change the resolution, apply it to the window and store it in the settings") {
  VideoPage page;
  REQUIRE(page.goTo(2));
  page.press(kRight);
  CHECK(page.word(2, 2) == 2);
  REQUIRE(page.options.applied.size() == 1);
  CHECK(page.options.applied[0] == std::pair<int, int>(1280, 720));
  CHECK(page.settings().screenWidth == 1280);
  CHECK(page.settings().screenHeight == 720);
  CHECK(page.ui.options().dirty());
  page.press(kLeft);
  page.press(kLeft);
  CHECK(page.word(2, 2) == 0);
  CHECK(page.settings().screenWidth == 640);
  page.press(kLeft);  // the list wraps
  CHECK(page.word(2, 2) == 3);
  CHECK(page.settings().screenWidth == 1920);
  CHECK(page.settings().screenHeight == 1080);
  CHECK(page.options.applied.size() == 4);
}

TEST_CASE("Video: the resolution round-trips through the IAM\\GAMES header") {
  GameSettings s;
  s.screenWidth = 1280;
  s.screenHeight = 720;
  const std::vector<uint8_t> header = s.toHeader();
  CHECK(header[0x0C] == 0x00);  // 1280 = 0x0500 then 720 = 0x02D0, little-endian
  CHECK(header[0x0D] == 0x05);
  CHECK(header[0x0E] == 0xD0);
  CHECK(header[0x0F] == 0x02);
  const auto parsed = GameSettings::fromHeader(header);
  REQUIRE(parsed.ok());
  CHECK(parsed.value().screenWidth == 1280);
  CHECK(parsed.value().screenHeight == 720);
}

TEST_CASE("Video: \"Select 3D Acceleration\" has one choice, the GPU driver, and validating it only changes the video mode") {
  VideoPage page;
  const std::vector<std::string>* names = page.ui.options().displayNames(8);
  REQUIRE(names != nullptr);
  REQUIRE(names->size() == 1);
  CHECK((*names)[0] == "Metal");
  CHECK(page.word(8, 1) == 1);
  CHECK(page.word(8, 2) == 0);
  page.settings().windowMode = 2;  // a software mode inherited from an original header
  REQUIRE(page.goTo(8));
  page.press(kRight);  // the choice stays the only one: the video mode reverts to the GPU one
  CHECK(page.word(8, 2) == 0);
  CHECK(page.settings().windowMode == 0);
  CHECK(page.settings().videoMode == 0);
  CHECK(page.options.applied.empty());  // the resolution did not change
  // The mode list is reread after this choice (`FreeDisplayModeList`, `EnumerateDisplayModes`, `DispatchObjectCallback(2)`): the
  // current choice returns to the window mode.
  CHECK(page.word(2, 2) == 1);
}

TEST_CASE("Video: without a display host both rows stay empty and nothing breaks") {
  CharacterGlobals globals;
  I2dScreens::Host host;
  OptionsScreen::Host options;  // defaults: no mode, empty driver name
  globals.gamePauseState = 2;
  globals.scriptStateValue = -1;
  I2dScreens ui{globals, host, nullptr, nullptr, &options};
  REQUIRE(ui.open(0x09));
  ui.activateSlot(0x23);
  ui.pollInput();
  ui.update(100000);
  globals.polledInput = kOk;
  ui.pollInput();
  ui.update(100033);
  globals.polledInput = 0;
  ui.pollInput();
  ui.update(100066);
  const std::vector<std::string>* modes = ui.options().displayNames(2);
  REQUIRE(modes != nullptr);
  CHECK(modes->empty());
  CHECK(ui.options().optionWord(2, 1) == 0);
}

TEST_CASE("Display modes: `EnumDisplayModeCallback` filters, the desktop as the only upper bound") {
  const std::vector<std::pair<int, int>> sizes = {{1920, 1080}, {640, 480}, {320, 240}, {800, 600}, {800, 600}, {2560, 1440}, {1280, 720}, {1024, 400}, {1920, 1200}};
  auto modes = selectDisplayModes(sizes, 1920, 1080);
  // 320 x 240 too small, 1024 x 400 too short, 2560 x 1440 and 1920 x 1200 larger than the desktop, 800 x 600 once
  REQUIRE(modes.size() == 4);
  CHECK(modes[0].width == 640);
  CHECK(modes[1].width == 800);
  CHECK(modes[2].width == 1280);
  CHECK(modes[3].width == 1920);
  modes = selectDisplayModes(sizes, 3000, 2000);  // a large desktop: nothing else bounds the top
  CHECK(modes.size() == 6);
  CHECK(modes.back().width == 2560);
  CHECK(modes.back().height == 1440);
  std::vector<std::pair<int, int>> many;  // a high-density screen offering 40 sizes: all stay
  for (int i = 0; i < 40; ++i) many.emplace_back(640 + 128 * i, 480 + 72 * i);
  modes = selectDisplayModes(many, 5632, 3288);
  REQUIRE(modes.size() == 40);
  CHECK(modes.front().width == 640);
  CHECK(modes.back().width == 640 + 128 * 39);
  modes = selectDisplayModes({}, 1280, 800);  // the screen gives none: the usual sizes that fit
  REQUIRE(modes.size() == 4);
  CHECK(modes.back().width == 1280);
  CHECK(modes.back().height == 720);
}

// Display of both rows (`RenderUiElementText`, category 4) with the options screen lists: the value is the current choice's name;
// option 8 lacks the original's "Software Rendering" entry.
TEST_CASE("Video: the rows show \"800 x 600 x 32 bpp\" and \"Metal\"") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  using namespace omikron;
  using namespace omikron::game::ui;
  const GameFiles files(gameDir);
  const auto fonts = FontSet::load(files);
  REQUIRE(fonts.ok());
  const auto bytes = files.read("IAM/Options");
  REQUIRE(bytes.ok());
  const TextObject object{bytes.value()};
  VideoPage page;
  const OptionsScreen& options = page.ui.options();
  const auto shown = [&](int option, bool softwareEntry) {
    System ui;
    const int index = ui.elementAt(0x004dcde8);
    REQUIRE(index >= 0);
    UiElementView e;
    e.display = kElementDisplay[index];
    e.address = 0x004dcde8;
    e.listIndex = option;
    omikron::render::Ui2dList list;
    UiDrawEnv env;
    env.list = &list;
    env.text.fonts = &fonts.value();
    env.text.screen.width = 640;
    env.text.screen.height = 480;
    env.text.textObject = &object;
    std::vector<TextCall> calls;
    env.text.calls = &calls;
    UiHookState h;
    h.optionWord = [&](int o, int w) { return options.flatWord(o, w); };
    h.optionSoftwareEntry = softwareEntry;
    h.displayModes = [&](int o) { return options.displayNames(o); };
    REQUIRE(runPreDrawHook(0x00493380, e, PagePosition{0, 0}, env, h));
    std::vector<std::string> texts;
    for (const TextCall& c : calls)
      if (!c.text.empty()) texts.push_back(c.text);
    return texts;
  };
  const auto resolution = shown(2, false);
  REQUIRE(resolution.size() == 2);
  CHECK(resolution[0] == "Resolution");
  CHECK(resolution[1] == "800 x 600 x 32 bpp");
  const auto device = shown(8, false);
  REQUIRE(device.size() == 2);
  CHECK(device[0] == "Select 3D Acceleration");
  CHECK(device[1] == "Metal");
  const auto original = shown(8, true);  // the original: the last entry is "Software Rendering"
  REQUIRE(original.size() == 2);
  CHECK(original[1] == "Software Rendering");
  // Engine options: their labels come from the engine, except "Off" (from the screen's string table).
  const auto filter = shown(kOptionTextureFilter, false);
  REQUIRE(filter.size() == 2);
  CHECK(filter[0] == "Texture Filtering");
  CHECK(filter[1] == "Bilinear");
  const auto supersampling = shown(kOptionSupersampling, false);
  REQUIRE(supersampling.size() == 2);
  CHECK(supersampling[0] == "Supersampling");
  CHECK(supersampling[1] == "Off");
}

TEST_CASE("Engine settings: separate file, defaults, unknown values ignored") {
  CHECK(EngineSettings::parse("") == EngineSettings{});
  const EngineSettings s = EngineSettings::parse("# commentaire\n texture_filter = nearest \r\nsupersampling=4  # 1 | 2 | 4\ninconnue = 3\n");
  CHECK(s.textureFilter == EngineSettings::TextureFilter::Nearest);
  CHECK(s.supersampling == 4);
  CHECK(EngineSettings::parse("msaa = 8\n").msaa == 8);
  CHECK(EngineSettings::parse("msaa = 3\n").msaa == 1);
  CHECK(EngineSettings::parse(s.serialize()) == s);  // round trip
  const EngineSettings bad = EngineSettings::parse("texture_filter = trilinear\nsupersampling = 3\nfont_scaling = maybe\n");
  CHECK(bad == EngineSettings{});  // out of range: the default stays
  CHECK_FALSE(EngineSettings{}.fontScaling);  // off by default: the original's look
  const EngineSettings scaled = EngineSettings::parse("font_scaling = on\n");
  CHECK(scaled.fontScaling);
  CHECK(EngineSettings::parse(scaled.serialize()) == scaled);
  CHECK(EngineSettings::parse(scaled.serialize()).fontScaling);
  CHECK_FALSE(EngineSettings{}.vectorRuneFont);
  const EngineSettings vector = EngineSettings::parse("vector_rune_font = on\n");
  CHECK(vector.vectorRuneFont);
  CHECK(EngineSettings::parse(vector.serialize()) == vector);
  CHECK_FALSE(EngineSettings{}.rightStickAiming);
  const EngineSettings aiming = EngineSettings::parse("right_stick_aiming = on\n");
  CHECK(aiming.rightStickAiming);
  CHECK(EngineSettings::parse(aiming.serialize()) == aiming);
  CHECK_FALSE(EngineSettings{}.widescreen);
  const EngineSettings wide = EngineSettings::parse("widescreen = on\n");
  CHECK(wide.widescreen);
  CHECK(EngineSettings::parse(wide.serialize()) == wide);
  CHECK_FALSE(EngineSettings{}.enhancedLighting);
  const EngineSettings lighting = EngineSettings::parse("enhanced_lighting = on\n");
  CHECK(lighting.enhancedLighting);
  CHECK(EngineSettings::parse(lighting.serialize()) == lighting);
  CHECK_FALSE(EngineSettings{}.ambientOcclusion);
  const EngineSettings occlusion = EngineSettings::parse("ambient_occlusion = on\n");
  CHECK(occlusion.ambientOcclusion);
  CHECK(EngineSettings::parse(occlusion.serialize()) == occlusion);
  CHECK_FALSE(EngineSettings{}.smoothLightTransitions);
  const EngineSettings transitions = EngineSettings::parse("smooth_light_transitions = on\n");
  CHECK(transitions.smoothLightTransitions);
  CHECK(EngineSettings::parse(transitions.serialize()) == transitions);
  CHECK(EngineSettings{}.filmGrain == 0);
  const EngineSettings grain = EngineSettings::parse("film_grain = medium\n");
  CHECK(grain.filmGrain == 2);
  CHECK(EngineSettings::parse(grain.serialize()) == grain);
  CHECK(EngineSettings::parse("film_grain = 5\n").filmGrain == 0);  // out of range: the default stays
  CHECK(EngineSettings{}.crowdDetail == 0);
  const EngineSettings crowd = EngineSettings::parse("crowd_detail = far\n");
  CHECK(crowd.crowdDetail == 2);
  CHECK(EngineSettings::parse(crowd.serialize()) == crowd);
  CHECK(EngineSettings::parse("crowd_detail = 4x\n").crowdDetail == 0);
  CHECK(EngineSettings{}.frameRate == 30);
  const EngineSettings rate = EngineSettings::parse("frame_rate = 60\n");
  CHECK(rate.frameRate == 60);
  CHECK(EngineSettings::parse(rate.serialize()) == rate);
  CHECK(EngineSettings::parse("frame_rate = 144\n").frameRate == 30);  // out of range
  CHECK(EngineSettings{}.loadingLogo);  // on, like the original
  const EngineSettings logo = EngineSettings::parse("loading_logo = off\n");
  CHECK_FALSE(logo.loadingLogo);
  CHECK(EngineSettings::parse(logo.serialize()) == logo);
  CHECK(EngineSettings::parse("loading_logo = maybe\n").loadingLogo);
  CHECK(EngineSettings{}.subtitles);  // on, like the original
  const EngineSettings subs = EngineSettings::parse("subtitles = off\n");
  CHECK_FALSE(subs.subtitles);
  CHECK(EngineSettings::parse(subs.serialize()) == subs);
  CHECK(EngineSettings::parse("subtitles = maybe\n").subtitles);
  CHECK(EngineSettings{}.leftStickSensitivity == 50);
  CHECK(EngineSettings{}.rightStickSensitivity == 50);
  const EngineSettings sticks = EngineSettings::parse("left_stick_sensitivity = 80\nright_stick_sensitivity = 0\n");
  CHECK(sticks.leftStickSensitivity == 80);
  CHECK(sticks.rightStickSensitivity == 0);
  CHECK(EngineSettings::parse(sticks.serialize()) == sticks);
  // out of 0 .. 100 or unreadable: the default stays
  CHECK(EngineSettings::parse("left_stick_sensitivity = 101\nright_stick_sensitivity = 5x\n") == EngineSettings{});
  const auto missing = loadEngineSettings(std::filesystem::temp_directory_path() / "omikron_test_engine_absent.ini");
  REQUIRE(missing.ok());
  CHECK(missing.value() == EngineSettings{});
}

// Engine label language: that of the screen's string table (`IAM\\Options`, first line "Video" or "Vidéo" in CP1252); French
// labels come as CP1252 bytes.
TEST_CASE("Options: engine labels follow the string table language") {
  CHECK(optionsTextLanguage("Video") == GameLanguage::English);
  CHECK(optionsTextLanguage("Vid\xE9o") == GameLanguage::French);
  CHECK(optionsTextLanguage("") == GameLanguage::English);
  CHECK(optionsTextLanguage("Vid\xC3\xA9o") == GameLanguage::English);  // UTF-8 is not the game's table
  VideoPage page;
  const int widescreen = static_cast<int>(page.word(kOptionWidescreen, 6));
  CHECK(engineOptionText(widescreen) == "Widescreen");
  CHECK(engineOptionText(widescreen, GameLanguage::French) == "\xC9" "cran large");
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFontScaling, 6)), GameLanguage::French) == "Mise \xE0 l'\xE9" "chelle des polices");
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionVideoEnhancements, 6)), GameLanguage::French) == "Am\xE9liorations vid\xE9o");
  CHECK(engineOptionText(-1, GameLanguage::French).empty());
  for (int i = 0;; ++i) {  // no UTF-8 lead byte left in a French label
    const std::string fr = engineOptionText(i, GameLanguage::French);
    if (fr.empty()) break;
    CHECK(fr.find('\xC3') == std::string::npos);
    CHECK(!engineOptionText(i).empty());
  }
  // "On", "Low" / "Medium" / "High", "Near" / "Far": lines of the game table (section 0), translated by the installation
  CHECK(page.word(kOptionWidescreen, 14) == 0x3F);
  CHECK(page.word(kOptionWidescreen, 19) == 0);
  CHECK(page.word(kOptionFilmGrain, 14) == 0x49);
  CHECK(page.word(kOptionFilmGrain, 16) == 0x4B);
  CHECK(page.word(kOptionCrowdDetail, 14) == 0x06);
  CHECK(page.word(kOptionCrowdDetail, 15) == 0x04);
}

// "Video Enhancement" page: second root row (right after "Video"), a copy of the Game page starting with "Fullscreen"; the
// Video page is the original one.
TEST_CASE("Options: \"Video Enhancement\" follows \"Video\" and holds the engine's image options") {
  VideoPage page;
  REQUIRE(page.goTo(8));
  page.press(kDown);
  CHECK(page.currentOption() == 0x48);  // the original Video page: "back" follows "Select 3D Acceleration"
  page.openFromRoot(kOptionVideoEnhancements);
  {  // the page title, like "Video" on the Video page: the first row, disabled
    ui::System& u = page.ui.ui();
    const ui::Element& title = u.element(u.widget(u.widgetAt(0x004dd2a8)).elements[0]);
    CHECK(title.listIndex == kOptionVideoEnhancements);
    CHECK((title.f30 & 4) != 0);
  }
  CHECK(page.word(kOptionVideoEnhancements, 0) == 2);  // a label that opens a page, like "Video"
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionVideoEnhancements, 6))) == "Video Enhancement");
  for (const int option : {kOptionFullscreen, kOptionWidescreen, kOptionFrameRate, kOptionTextureFilter, kOptionSupersampling, kOptionMsaa, kOptionEnhancedLighting, kOptionAmbientOcclusion, kOptionSmoothLightTransitions, kOptionFilmGrain, kOptionCrowdDetail, 0x48}) {
    CHECK(page.currentOption() == option);
    page.press(kDown);
  }
  {  // `LayoutListEntryPositions`: thirteen rows (title included), step (0x118 - 20 x 13) / 12 + 20 = 21 from 0x50
    ui::System& u = page.ui.ui();
    CHECK(u.element(u.elementAt(0x004dcde8)).y == 0x50);
    for (int k = 1; k < 13; ++k) CHECK(u.element(u.elementAt(0x004dcde8 + static_cast<uint32_t>(k) * 0x48)).y == 0x50 + 21 * k);
  }
  REQUIRE(page.goTo(kOptionFullscreen));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFullscreen, 6))) == "Fullscreen");
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFullscreen, 6)), GameLanguage::French) == "Plein \xE9" "cran");
  CHECK(page.word(kOptionFullscreen, 2) == 0);  // off by default
  page.press(kRight);  // the window switches at once, like a resolution
  CHECK(page.options.engineSettings().fullscreen);
  CHECK(page.word(kOptionFullscreen, 2) == 1);
  CHECK(page.options.fullscreen == std::vector<bool>{true});
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().fullscreen);
  CHECK(page.options.fullscreen == std::vector<bool>{true, false});
  page.options.engineSettings().fullscreen = true;  // F11 while the page is open: the row shows the window's state again
  page.ui.options().refreshFullscreen();
  CHECK(page.word(kOptionFullscreen, 2) == 1);
  page.options.engineSettings().fullscreen = false;
  page.ui.options().refreshFullscreen();
  CHECK(page.word(kOptionTextureFilter, 2) == 0);  // bilinear, the default
  CHECK(page.word(kOptionSupersampling, 1) == 3);
  CHECK(page.word(kOptionSupersampling, 2) == 0);  // off
  REQUIRE(page.goTo(kOptionTextureFilter));
  const int changedBefore = page.options.changed;
  page.press(kRight);
  CHECK(page.options.engineSettings().textureFilter == EngineSettings::TextureFilter::Nearest);
  CHECK(page.options.changed == changedBefore + 1);
  CHECK(page.ui.options().dirty());
  page.press(kRight);  // the list wraps
  CHECK(page.options.engineSettings().textureFilter == EngineSettings::TextureFilter::Bilinear);
  REQUIRE(page.goTo(kOptionSupersampling));
  page.press(kRight);
  CHECK(page.options.engineSettings().supersampling == 2);
  page.press(kRight);
  CHECK(page.options.engineSettings().supersampling == 4);
  page.press(kRight);
  CHECK(page.options.engineSettings().supersampling == 1);
  page.press(kLeft);
  CHECK(page.options.engineSettings().supersampling == 4);
  CHECK(page.ui.options().flatWord(kOptionSupersampling, kOptionWords) == 0);  // no overflow into the next record
  REQUIRE(page.goTo(kOptionMsaa));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionMsaa, 6))) == "MSAA");
  CHECK(page.word(kOptionMsaa, 1) == 4);  // Off, 2x, 4x, 8x
  CHECK(page.word(kOptionMsaa, 2) == 0);  // off by default
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionMsaa, 16))) == "8x");
  for (const int samples : {2, 4, 8, 1}) {
    page.press(kRight);
    CHECK(page.options.engineSettings().msaa == samples);
  }
  REQUIRE(page.goTo(kOptionEnhancedLighting));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionEnhancedLighting, 6))) == "Enhanced Lighting");
  CHECK(page.word(kOptionEnhancedLighting, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().enhancedLighting);
  CHECK(page.word(kOptionEnhancedLighting, 2) == 1);
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().enhancedLighting);
  REQUIRE(page.goTo(kOptionAmbientOcclusion));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionAmbientOcclusion, 6))) == "Ambient Occlusion");
  CHECK(page.word(kOptionAmbientOcclusion, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().ambientOcclusion);
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().ambientOcclusion);
  // nor from the original table into the engine options
  CHECK(page.ui.options().flatWord(kOptionCount - 1, static_cast<int>(kOptionWords)) == 0);
  REQUIRE(page.goTo(kOptionWidescreen));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionWidescreen, 6))) == "Widescreen");
  CHECK(page.word(kOptionWidescreen, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().widescreen);
  CHECK(page.word(kOptionWidescreen, 2) == 1);
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().widescreen);
  REQUIRE(page.goTo(kOptionFrameRate));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFrameRate, 6))) == "Frame Rate");
  CHECK(page.word(kOptionFrameRate, 1) == 2);
  CHECK(page.word(kOptionFrameRate, 2) == 0);  // 30 by default
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFrameRate, 13))) == "30 fps");
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFrameRate, 14))) == "60 fps");
  page.press(kRight);
  CHECK(page.options.engineSettings().frameRate == 60);
  CHECK(page.word(kOptionFrameRate, 2) == 1);
  page.press(kRight);
  CHECK(page.options.engineSettings().frameRate == 30);
  REQUIRE(page.goTo(kOptionSmoothLightTransitions));
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionSmoothLightTransitions, 6))) == "Smooth Light Transitions");
  CHECK(page.word(kOptionSmoothLightTransitions, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().smoothLightTransitions);
  CHECK(page.word(kOptionSmoothLightTransitions, 2) == 1);
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().smoothLightTransitions);
  page.press(kDown);
  CHECK(page.currentOption() == kOptionFilmGrain);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFilmGrain, 6))) == "Film Grain");
  CHECK(page.word(kOptionFilmGrain, 1) == 4);  // Off, Low, Medium, High
  CHECK(page.word(kOptionFilmGrain, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().filmGrain == 1);
  page.press(kRight);
  CHECK(page.options.engineSettings().filmGrain == 2);
  page.press(kRight);
  CHECK(page.options.engineSettings().filmGrain == 3);
  CHECK(page.word(kOptionFilmGrain, 2) == 3);
  page.press(kRight);  // the list wraps
  CHECK(page.options.engineSettings().filmGrain == 0);
  page.press(kDown);
  CHECK(page.currentOption() == kOptionCrowdDetail);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionCrowdDetail, 6))) == "Crowd Detail");
  CHECK(page.word(kOptionCrowdDetail, 1) == 4);  // Original, Near, Far, Max
  CHECK(page.word(kOptionCrowdDetail, 2) == 0);  // like the original by default
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionCrowdDetail, 13))) == "Original");
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionCrowdDetail, 16))) == "Max");
  page.press(kRight);
  CHECK(page.options.engineSettings().crowdDetail == 1);
  page.press(kRight);
  page.press(kRight);
  CHECK(page.options.engineSettings().crowdDetail == 3);
  page.press(kRight);
  CHECK(page.options.engineSettings().crowdDetail == 0);
}

TEST_CASE("Video: \"MSAA\" only offers the sample counts the GPU accepts") {
  const auto texts = [](VideoPage& page) {
    std::vector<std::string> out;
    for (int i = 0; i < page.word(kOptionMsaa, 1); ++i) out.push_back(page.word(kOptionMsaa, 18 + i) == kEngineTextSection ? engineOptionText(page.word(kOptionMsaa, 13 + i)) : "Off");
    return out;
  };
  {  // no 8x (Apple M4); a setting of 8 from another machine shows 4x, what the renderer uses, without being rewritten
    VideoPage page;
    page.options.msaa = {2, 4};
    page.options.engineSettings().msaa = 8;
    page.openFromRoot(kOptionVideoEnhancements);
    CHECK(texts(page) == std::vector<std::string>{"Off", "2x", "4x"});
    CHECK(page.word(kOptionMsaa, 2) == 2);
    CHECK(page.options.engineSettings().msaa == 8);
    CHECK(page.word(kOptionMsaa, 16) == -1);
    REQUIRE(page.goTo(kOptionMsaa));
    for (const int samples : {1, 2, 4, 1}) {  // the list wraps without ever hitting 8
      page.press(kRight);
      CHECK(page.options.engineSettings().msaa == samples);
    }
  }
  {  // no 2x (Vulkan only guarantees 1 and 4)
    VideoPage page;
    page.options.msaa = {4};
    page.openFromRoot(kOptionVideoEnhancements);
    CHECK(texts(page) == std::vector<std::string>{"Off", "4x"});
    REQUIRE(page.goTo(kOptionMsaa));
    page.press(kRight);
    CHECK(page.options.engineSettings().msaa == 4);
    page.press(kLeft);
    CHECK(page.options.engineSettings().msaa == 1);
  }
  {  // none: "Off" only, keys change nothing
    VideoPage page;
    page.options.msaa = {};
    page.openFromRoot(kOptionVideoEnhancements);
    CHECK(texts(page) == std::vector<std::string>{"Off"});
    REQUIRE(page.goTo(kOptionMsaa));
    page.press(kRight);
    page.press(kLeft);
    CHECK(page.options.engineSettings().msaa == 1);
    CHECK(page.word(kOptionMsaa, 2) == 0);
  }
}

TEST_CASE("Video: the page rereads the engine settings when opened") {
  VideoPage page;
  page.options.engineSettings().supersampling = 4;
  page.options.engineSettings().textureFilter = EngineSettings::TextureFilter::Nearest;
  page.openFromRoot(kOptionVideoEnhancements);  // the page rereads the settings on every opening
  CHECK(page.word(kOptionTextureFilter, 2) == 1);
  CHECK(page.word(kOptionSupersampling, 2) == 2);
}

// End to end on the real engine: start menu, "Options", "Video", a resolution, "back", "save"; the save file header holds the new
// size (and only it: the rest of the file is intact) and a new session rereads it. The file is a copy of `IAM\GAMES`.
TEST_CASE("Video: the chosen resolution is saved in the IAM\\GAMES header and reread at launch") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  using namespace omikron;
  const GameFiles files(gameDir);
  const auto original = files.resolve("IAM/GAMES");
  REQUIRE(original.ok());
  const std::filesystem::path copy = std::filesystem::temp_directory_path() / "omikron_test_video_GAMES";
  std::filesystem::copy_file(original.value(), copy, std::filesystem::copy_options::overwrite_existing);
  const std::filesystem::path engineFile = std::filesystem::temp_directory_path() / "omikron_test_video_engine.ini";
  std::filesystem::remove(engineFile);
  {  // the starting resolution is set in the copy: the game's IAM\GAMES holds the player's last choice
    std::fstream patch(copy, std::ios::binary | std::ios::in | std::ios::out);
    patch.seekp(0x0C);
    const char resolution[4] = {static_cast<char>(1280 & 0xFF), static_cast<char>(1280 >> 8), static_cast<char>(720 & 0xFF), static_cast<char>(720 >> 8)};
    patch.write(resolution, sizeof(resolution));
    REQUIRE(patch.good());
  }
  const auto readAll = [](const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  const std::vector<char> before = readAll(copy);
  REQUIRE(before.size() > GameSettings::kHeaderSize);

  const auto display = [](std::vector<std::pair<int, int>>* applied) {
    GameSession::DisplayControl control;
    control.modes = [] { return selectDisplayModes({{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1920, 1080}}, 1920, 1080); };
    control.apply = [applied](int w, int h) { applied->emplace_back(w, h); };
    control.deviceName = [] { return std::string("Metal"); };
    return control;
  };
  std::vector<std::pair<int, int>> applied;
  {
    auto created = GameSession::create(files);
    REQUIRE(created.ok());
    GameSession& session = *created.value();
    session.setSaveFile(copy);
    session.setEngineSettingsFile(engineFile);
    session.setDisplayControl(display(&applied));
    session.enableSettingsWriteBack(true);
    session.enableUiDrawing(true);
    session.start();
    uint32_t ms = 0;
    const auto step = [&] {
      ms += 1000 / 30 + 1;
      session.world().elapsedMs = ms;
      session.frame(1.0f);
      session.buildUiFrame();
    };
    const auto press = [&](uint32_t key) {
      session.characters().globals.polledInput = key;
      step();
      session.characters().globals.polledInput = 0;
      for (int i = 0; i < 12; ++i) step();
    };
    for (int i = 0; i < 40; ++i) step();
    REQUIRE(session.i2d().slotPresent(0x1D));
    press(kDown);
    press(kDown);
    press(kOk);  // "Options"
    for (int i = 0; i < 20; ++i) step();
    press(kOk);  // "Video"
    REQUIRE(session.settings().screenWidth == 1280);  // the starting header size
    press(kRight);  // 1280 x 720 -> 1920 x 1080
    REQUIRE(applied.size() == 1);
    CHECK(applied[0] == std::pair<int, int>(1920, 1080));
    CHECK(session.settings().screenWidth == 1920);
    CHECK(session.settings().screenHeight == 1080);
    CHECK(session.savedSettings().empty());  // nothing is saved before the confirmation
    for (int i = 0; i < 7; ++i) press(kDown);  // from "Resolution" to "back" (the last row of the Video page)
    press(kOk);
    press(0x4);  // the confirmation opens on its row 1: one row up, "Save Options"
    press(kOk);
    REQUIRE_FALSE(session.savedSettings().empty());
    press(kDown);  // the root kept its row (Video): "Video Enhancement"
    press(kOk);
    press(kDown);  // from "Fullscreen", the first row, to "Widescreen"
    press(kDown);  // "Frame Rate"
    press(kRight);  // 30 -> 60 frames per second
    CHECK(session.engineSettings().frameRate == 60);
    press(kDown);  // "Texture Filtering"
    press(kRight);  // bilinear -> nearest
    CHECK(session.engineSettings().textureFilter == EngineSettings::TextureFilter::Nearest);
    press(kDown);
    press(kRight);  // off -> 2x
    CHECK(session.engineSettings().supersampling == 2);
    press(kDown);  // "MSAA", left off
    press(kDown);
    press(kRight);  // enhanced lighting: off -> on
    CHECK(session.engineSettings().enhancedLighting);
    press(kDown);
    press(kRight);  // ambient occlusion: off -> on
    CHECK(session.engineSettings().ambientOcclusion);
    for (int i = 0; i < 4; ++i) press(kDown);  // "back" (after Smooth Light Transitions, Film Grain, Crowd Detail)
    press(kOk);
    press(0x4);
    press(kOk);
    REQUIRE_FALSE(session.savedSettings().empty());
  }
  const std::vector<char> after = readAll(copy);
  REQUIRE(after.size() == before.size());
  CHECK(static_cast<uint8_t>(after[0x0C]) == (1920 & 0xFF));
  CHECK(static_cast<uint8_t>(after[0x0D]) == (1920 >> 8));
  CHECK(static_cast<uint8_t>(after[0x0E]) == (1080 & 0xFF));
  CHECK(static_cast<uint8_t>(after[0x0F]) == (1080 >> 8));
  // the saves did not change
  CHECK(std::equal(before.begin() + GameSettings::kHeaderSize, before.end(), after.begin() + GameSettings::kHeaderSize));
  {
    auto again = GameSession::create(files);
    REQUIRE(again.ok());
    again.value()->setSaveFile(copy);
    again.value()->setEngineSettingsFile(engineFile);
    again.value()->start();
    CHECK(again.value()->settings().screenWidth == 1920);  // reread at launch
    CHECK(again.value()->settings().screenHeight == 1080);
    CHECK(again.value()->engineSettings().frameRate == 60);
    CHECK(again.value()->engineSettings().textureFilter == EngineSettings::TextureFilter::Nearest);  // the separate file, reread too
    CHECK(again.value()->engineSettings().supersampling == 2);
    CHECK(again.value()->engineSettings().enhancedLighting);
    CHECK(again.value()->engineSettings().ambientOcclusion);
  }
  std::filesystem::remove(copy);
  std::filesystem::remove(engineFile);
}

// The window switching on its own (F11, window controls) moves the "Fullscreen" option and writes only that key at once: other
// options changed on the page but not saved stay unsaved.
TEST_CASE("Video: the Fullscreen option follows the window and is written alone") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  using namespace omikron;
  const GameFiles files(gameDir);
  const std::filesystem::path engineFile = std::filesystem::temp_directory_path() / "omikron_test_fullscreen_engine.ini";
  {
    std::ofstream out(engineFile, std::ios::binary | std::ios::trunc);
    out << "msaa = 4\n";
  }
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& session = *created.value();
  session.setEngineSettingsFile(engineFile);
  session.start();
  session.engineSettings().widescreen = true;  // changed on the page, not saved
  session.windowFullscreenChanged(true);
  CHECK(session.engineSettings().fullscreen);
  CHECK_FALSE(loadEngineSettings(engineFile).value().fullscreen);  // no write-back (tests, replays): the file stays
  session.enableSettingsWriteBack(true);
  session.windowFullscreenChanged(true);
  EngineSettings stored = loadEngineSettings(engineFile).value();
  CHECK(stored.fullscreen);
  CHECK(stored.msaa == 4);
  CHECK_FALSE(stored.widescreen);
  session.windowFullscreenChanged(false);
  CHECK_FALSE(session.engineSettings().fullscreen);
  CHECK_FALSE(loadEngineSettings(engineFile).value().fullscreen);
  std::filesystem::remove(engineFile);
}

// "Interface Enhancement" page: seventh root row (after "Joypad Enhancement"), a copy of the Game page with options "Subtitles",
// "Font Scaling", "Vector Rune Font" and "Loading Logo" (Off / On) that write the engine settings.
TEST_CASE("Options: \"Interface Enhancement\" opens a page with \"Font Scaling\"") {
  VideoPage page;
  REQUIRE(page.goTo(0x48));
  page.press(kOk);  // "back": no setting changed, direct return to the root
  page.frame(0);
  {  // the Sneak root: Video, Video Enhancement, Audio, Game, Controls, Joypad Enhancement, Interface Enhancement (last row stays
    // empty in mode 0)
    ui::System& u = page.ui.ui();
    const int list = u.widgetAt(0x004dd2a8);
    CHECK(u.element(u.widget(list).elements[0]).listIndex == 1);
    CHECK(u.element(u.widget(list).elements[1]).listIndex == kOptionVideoEnhancements);
    CHECK(u.element(u.widget(list).elements[1]).child == u.classAt(ui::kEngineClassVideoEnhancements));
    CHECK(u.element(u.widget(list).elements[2]).listIndex == 9);
    CHECK(u.element(u.widget(list).elements[4]).listIndex == 0x13);
    CHECK(u.element(u.widget(list).elements[5]).listIndex == kOptionJoypadEnhancements);
    CHECK(u.element(u.widget(list).elements[5]).child == u.classAt(ui::kEngineClassJoypadEnhancements));
    CHECK(u.element(u.widget(list).elements[6]).listIndex == kOptionInterfaceEnhancements);
    CHECK(u.element(u.widget(list).elements[6]).child == u.classAt(ui::kEngineClassInterfaceEnhancements));
    CHECK(u.element(u.widget(list).elements[7]).listIndex == -1);
  }
  CHECK(page.word(kOptionInterfaceEnhancements, 0) == 2);  // a label that opens a page, like "Video"
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionInterfaceEnhancements, 6))) == "Interface Enhancement");
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionFontScaling, 6))) == "Font Scaling");
  REQUIRE(page.goTo(kOptionInterfaceEnhancements));
  page.press(kOk);
  {  // the page title, like "Video" on the Video page: the first row, disabled
    ui::System& u = page.ui.ui();
    const ui::Element& title = u.element(u.widget(u.widgetAt(0x004dd2a8)).elements[0]);
    CHECK(title.listIndex == kOptionInterfaceEnhancements);
    CHECK((title.f30 & 4) != 0);
  }
  CHECK(page.currentOption() == kOptionSubtitles);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionSubtitles, 6))) == "Subtitles");
  CHECK(page.word(kOptionSubtitles, 1) == 2);  // Off, On
  CHECK(page.word(kOptionSubtitles, 2) == 1);  // on by default
  const int changedBefore = page.options.changed;
  page.press(kRight);
  CHECK(page.options.changed == changedBefore + 1);
  CHECK(page.ui.options().dirty());
  CHECK_FALSE(page.options.engineSettings().subtitles);
  CHECK(page.word(kOptionSubtitles, 2) == 0);
  page.press(kRight);
  CHECK(page.options.engineSettings().subtitles);
  page.press(kDown);
  CHECK(page.currentOption() == kOptionFontScaling);
  CHECK(page.word(kOptionFontScaling, 1) == 2);  // Off, On
  CHECK(page.word(kOptionFontScaling, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().fontScaling);
  CHECK(page.word(kOptionFontScaling, 2) == 1);
  page.press(kRight);  // the list wraps
  CHECK_FALSE(page.options.engineSettings().fontScaling);
  page.press(kLeft);
  CHECK(page.options.engineSettings().fontScaling);
  page.press(kDown);
  CHECK(page.currentOption() == kOptionVectorRuneFont);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionVectorRuneFont, 6))) == "Vector Rune Font");
  CHECK(page.word(kOptionVectorRuneFont, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().vectorRuneFont);
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().vectorRuneFont);
  page.press(kDown);
  CHECK(page.currentOption() == kOptionLoadingLogo);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionLoadingLogo, 6))) == "Loading Logo");
  CHECK(page.word(kOptionLoadingLogo, 1) == 2);  // Off, On
  CHECK(page.word(kOptionLoadingLogo, 2) == 1);  // on by default, like the original
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().loadingLogo);
  page.press(kRight);
  CHECK(page.options.engineSettings().loadingLogo);
  page.press(kDown);
  CHECK(page.currentOption() == 0x48);  // "back"
}

// "Joypad Enhancement" page: sixth root row (after "Controls"), a copy of the Joypad page whose parent becomes the root:
// "Right Stick Aiming" (Off / On) then one slider per stick. Both "Redefine Controls" pages (keyboard and joypad) are original.
TEST_CASE("Options: \"Joypad Enhancement\" holds right-stick aiming and one slider per stick") {
  VideoPage page;
  REQUIRE(page.goTo(0x48));
  page.press(kOk);  // back to the root
  page.frame(0);
  REQUIRE(page.goTo(0x13));
  page.press(kOk);  // Controls
  for (const int row : {0x14, 0x15}) {  // keyboard and mouse, then joypad: no engine row
    CAPTURE(row);
    REQUIRE(page.goTo(row));
    page.press(kOk);
    {
      ui::System& u = page.ui.ui();
      const int list = u.widgetAt(0x004dd2a8);
      CHECK(u.element(u.widget(list).elements[0]).listIndex == row);
      CHECK(u.element(u.widget(list).elements[4]).listIndex == 0x3D);
      CHECK(u.element(u.widget(list).elements[5]).listIndex == 0x48);
      CHECK(u.element(u.widget(list).elements[6]).listIndex == -1);
    }
    REQUIRE(page.goTo(0x48));
    page.press(kOk);  // back to the Controls page
    page.frame(0);
  }
  REQUIRE(page.goTo(0x48));
  page.press(kOk);  // back to the root
  page.frame(0);
  CHECK(page.word(kOptionJoypadEnhancements, 0) == 2);  // a label that opens a page, like "Video"
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionJoypadEnhancements, 6))) == "Joypad Enhancement");
  REQUIRE(page.goTo(kOptionJoypadEnhancements));
  page.press(kOk);
  {  // the title, disabled, then aiming and both sliders
    ui::System& u = page.ui.ui();
    const ui::Element& title = u.element(u.widget(u.widgetAt(0x004dd2a8)).elements[0]);
    CHECK(title.listIndex == kOptionJoypadEnhancements);
    CHECK((title.f30 & 4) != 0);
    CHECK(u.cls(u.classAt(ui::kEngineClassJoypadEnhancements)).parent == u.classAt(0x004dd438));
  }
  CHECK(page.currentOption() == kOptionRightStickAiming);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionRightStickAiming, 6))) == "Right Stick Aiming");
  CHECK(page.word(kOptionRightStickAiming, 2) == 0);  // off by default
  page.press(kRight);
  CHECK(page.options.engineSettings().rightStickAiming);
  CHECK(page.word(kOptionRightStickAiming, 2) == 1);
  CHECK(page.ui.options().dirty());
  page.press(kRight);
  CHECK_FALSE(page.options.engineSettings().rightStickAiming);
  page.press(kDown);
  CHECK(page.currentOption() == kOptionLeftStickSensitivity);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionLeftStickSensitivity, 6))) == "Left Stick Sensitivity");
  CHECK(page.word(kOptionLeftStickSensitivity, 0) == 1);  // a slider
  CHECK(page.word(kOptionLeftStickSensitivity, 23) == 50);
  page.press(kRight);
  CHECK(page.options.engineSettings().leftStickSensitivity == 60);
  CHECK(page.word(kOptionLeftStickSensitivity, 23) == 60);
  for (int i = 0; i < 6; ++i) page.press(kRight);
  CHECK(page.options.engineSettings().leftStickSensitivity == 100);  // clamped
  page.press(kDown);
  CHECK(page.currentOption() == kOptionRightStickSensitivity);
  CHECK(engineOptionText(static_cast<int>(page.word(kOptionRightStickSensitivity, 6))) == "Right Stick Sensitivity");
  page.press(kLeft);
  CHECK(page.options.engineSettings().rightStickSensitivity == 40);
  CHECK(page.options.engineSettings().leftStickSensitivity == 100);
  page.press(kDown);
  CHECK(page.currentOption() == 0x48);
  page.press(kOk);  // "back": a setting changed, the confirmation (on "No")
  page.frame(0);
  page.press(kUp);  // "Save Options"
  page.press(kOk);  // the root, on its remembered row
  page.frame(0);
  CHECK(page.options.saved == 1);
  CHECK(page.currentOption() == kOptionJoypadEnhancements);
  page.press(kOk);  // reopened, it rereads the settings
  CHECK(page.word(kOptionLeftStickSensitivity, 23) == 100);
  CHECK(page.word(kOptionRightStickSensitivity, 23) == 40);
}

TEST_CASE("Options: without engine options the root is the original one") {
  VideoPage page;
  page.ui.options().showEngineOptions(false);
  REQUIRE(page.goTo(0x48));
  page.press(kOk);
  page.frame(0);
  ui::System& u = page.ui.ui();
  const int list = u.widgetAt(0x004dd2a8);
  CHECK(u.element(u.widget(list).elements[3]).listIndex == 0x13);
  for (size_t i = 4; i < 16; ++i) CHECK(u.element(u.widget(list).elements[i]).listIndex == -1);
}

TEST_CASE("Options: \"Font Scaling\" scales game fonts with the resolution, off it gives the original ones") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: game data test skipped");
    return;
  }
  using namespace omikron;
  const GameFiles files(gameDir);
  auto created = GameSession::create(files);
  REQUIRE(created.ok());
  GameSession& session = *created.value();
  session.settings().screenWidth = 1280;
  session.settings().screenHeight = 720;
  {
    const TextLayoutHost off = session.textHost(nullptr);
    REQUIRE(off.fonts != nullptr);
    CHECK(off.fonts->scale() == 1.0);
    CHECK(off.fonts->find('J').metrics.lineHeight == 17);  // JOURNAL, the Sneak list rows
    CHECK(off.fonts->find('J').fnt.glyphs['H'].height == 14);
  }
  session.engineSettings().fontScaling = true;
  {
    const TextLayoutHost on = session.textHost(nullptr);
    CHECK(on.fonts->scale() == 1.5);  // 1280 x 720: the smaller of 2 and 1.5
    CHECK(on.fonts->find('J').metrics.lineHeight == 26);  // 17 x 1.5 = 25.5 rounded
    CHECK(on.fonts->find('J').fnt.glyphs['H'].height == 21);
  }
  session.settings().screenWidth = 640;
  session.settings().screenHeight = 480;
  CHECK(session.textHost(nullptr).fonts->scale() == 1.0);  // the reference: nothing to scale
  session.settings().screenWidth = 1920;
  session.settings().screenHeight = 1080;
  CHECK(session.textHost(nullptr).fonts->scale() == 2.25);
  session.engineSettings().vectorRuneFont = true;  // both rune fonts take OMIKRON.TTF outlines, the others do not
  {
    const TextLayoutHost vector = session.textHost(nullptr);
    CHECK(vector.fonts->vectorGlyphs());
    CHECK(vector.fonts->vectorUnitsToPixels('I') > 0.0);
    CHECK(vector.fonts->vectorUnitsToPixels('S') > 0.0);
    CHECK(vector.fonts->vectorUnitsToPixels('J') == 0.0);
  }
  session.engineSettings().vectorRuneFont = false;
  session.engineSettings().fontScaling = false;
  const TextLayoutHost back = session.textHost(nullptr);
  CHECK(back.fonts->scale() == 1.0);
  // Widescreen: the UI in a full-height centered 4:3 frame; the world scene keeps the whole screen.
  CHECK(session.logicalScreen() == std::pair<int, int>{1920, 1080});
  CHECK(session.uiFrameLeft() == 0);
  session.engineSettings().widescreen = true;
  CHECK(session.screenResolution() == std::pair<int, int>{1920, 1080});
  CHECK(session.logicalScreen() == std::pair<int, int>{1440, 1080});
  CHECK(session.uiFrameLeft() == 240);
  CHECK(session.textHost(nullptr).screen.width == 1440);
  session.settings().screenWidth = 1024;  // 4:3: nothing changes
  session.settings().screenHeight = 768;
  CHECK(session.logicalScreen() == std::pair<int, int>{1024, 768});
  CHECK(session.uiFrameLeft() == 0);
  session.settings().screenWidth = 1280;  // 5:4, taller than 4:3: the whole screen
  session.settings().screenHeight = 1024;
  CHECK(session.logicalScreen() == std::pair<int, int>{1280, 1024});
  session.engineSettings().widescreen = false;
  CHECK(back.fonts->find('J').metrics.lineHeight == 17);
}

// The Game page is the original one, with or without engine options ("Subtitles" is on the "Interface Enhancement" page).
TEST_CASE("Options: the Game page is the original one") {
  for (const bool engine : {true, false}) {
    CAPTURE(engine);
    VideoPage page;
    page.ui.options().showEngineOptions(engine);
    page.openFromRoot(0xE);  // "Game"
    REQUIRE(page.goTo(0x12));
    page.press(kDown);
    CHECK(page.currentOption() == 0x48);  // "back"
  }
}

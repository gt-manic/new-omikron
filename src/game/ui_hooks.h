#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "game/settings.h"
#include "game/skeleton_pose.h"
#include "game/ui_draw.h"
#include "render/ui_command_list.h"

namespace omikron::game::ui {

// Pre-draw hooks (`element + 0x14`, called by `DrawUiElement`, 0x4764a0) of the start menu (I2D screen 0x1D), the save screen
// (0x1E), the Sneak, shops and Multiplan: save list, its highlight, thumbnail, name entry, and the panels below.

// Image id (`GameSession::screenImage`) of slot `n`'s thumbnail: `kThumbnailImageBase + n`.
constexpr int kThumbnailImageBase = 0x200;
// Image id of a type-0x10 object's picture (`LoadScenarObjectImage`: `Images\<name>.BMP`, no color key): base + object id.
constexpr int kObjectImageBase = 0x400;
// Image id of the slider map (`Images\<city>.bmp`, the Sneak background page, no color key): base + city id from `area_map.h`.
constexpr int kMapImageBase = 0x300;

// A UI 3D scene seen by the hooks: the original's `Scene*` and the main node they frame and rotate (`DAT_00670bfc`,
// `g_pAnimationTrackData`, record + 4).
struct UiScene {
  int handle = 0;                                   // the `Scene*`: an id the display host resolves (0: none, nothing queued)
  bool hasNode = false;                             // node pointer not null
  std::array<float, 3> position{};                  // `*node + 0x24`
  std::array<float, 3> boxMin{}, boxMax{};          // `*node + 0x5C` / `+ 0x68` (`GetObjectBoundingBox`)
  std::function<void(const Mat3&)> setRotation;     // `node + 0x38`: matrix written by `BuildRotationMatrix`
};

// What the hooks read from the menu (globals of `UpdateSaveGameScreen` and the screen class).
struct UiHookState {
  System* ui = nullptr;
  int screen = 0;               // `*instance`: 0x1D or 0x1E
  int selected = -1;            // `g_nAnimationClassId` (+0x3c of element 0x4ceb70): selected entry, -1: header
  int window = 0;               // `DAT_00657960`: entry count (scrolling)
  int uniqueNames = 0;          // `INT_0065796c`: distinct name count
  int maxIndex = 0;             // `INT_00657964`: last entry
  int cursor = 0;               // `INT_00657994`: entry cursor position in the name
  std::string typedName;        // `INT_0069bda0`
  bool buttonsFocused = false;  // `GetObjectAnimationClassEntry(current class)` is the buttons widget (0x4cea98)
  std::function<std::string(int line)> textLine;     // `GetTextLineByIndex(instance, tampon, ligne, -1)`
  std::function<std::string(int index)> entryText;   // `FormatUiListEntryText(instance, index)`
  int thumbnailImage = 0;       // thumbnail image of the selected save (0: none)
  // Sneak, shop and Multiplan screens.
  uint32_t instanceClass = 0;          // `instance + 0x1c`: current class address (0x4deeb8: Sneak object action page)
  uint32_t selectedListElement = 0;    // `GetSelectedListEntry(0x004de6f0)`: selected element of the Sneak object list (0: none)
  bool highlightMode = false;          // `g_dwListEntryHighlightMode`
  std::array<int, 3> highlighted = {-1, -1, -1};  // `INT_00670be4` / `be8` / `bec`
  int objectImage = 0;                 // image id of the global surface `DAT_006a5094` (0: none)
  int objectImageWidth = 0, objectImageHeight = 0;  // `GetSurfaceDesc`: its size
  std::string objectDescription;       // `DAT_004e6720`: active object's long text, returned by `GetObjectType` in `args[2]`
  std::function<int(int stat)> characterStat;               // `FetchCharacterStatValue` (0x42b1c0): scalar stat of the active character
  std::function<std::string(int stat)> characterStatText;  // `FetchCharacterStatPointer` (0x42b1f0): sheet text (0, 6, 9..0xF)
  std::function<int(int index)> objectTypeCode;   // `GetObjectTypeCode` (0x42b330): 2 model, 4 text, 5 image, 3 no current list
  // UI 3D scenes (`QueueSceneLayerCommand`).
  std::array<UiScene, 3> cinematicScenes;         // setek, ring, imager (`g_pCinematicSceneHandle`, `...B`, `INT_00670cc0`)
  UiScene animationScene;                         // `g_pAnimationSceneHandle`: the player posed by `F1AVNT.CTL`
  std::function<int(int index)> resolveActiveObject;  // `ResolveActiveObjectRecord` (0x42b2c0): active object slot (-1: none)
  std::function<UiScene(int slot)> objectScene;       // `GetSceneRecordAt` (0x41cff0): the record's scene (+0) and node (+4)
  int activeSceneHandle = 0;                      // `g_pActiveScene` (0: none)
  render::Ui2dSceneLayer::Camera gameCamera;      // `g_adwGameCameraState`
  // Slider map (the Sneak background page, `DrawAreaLocationOverlay`).
  std::function<bool(float& x, float& z, float& yaw)> playerPose;   // `g_pPlayerPerso` +0xF4 (X), +0xFC (Z), +0x1A4 (yaw, deg); false: none
  std::function<int()> destinationCount;                            // `CountVisibleObjects` (0x40e8e0)
  std::function<std::string(int rank)> destinationName;             // `GetObjectNameCopy` (0x42b220): CP1252 label
  std::function<bool(int rank, std::array<float, 3>& position)> destinationPosition;  // `SwitchSceneArea`: integer shortkey position
  std::function<std::pair<int, int>(int image)> imageSize;         // `GetSurfaceDesc`: image width and height
  // Best times board (`DrawSceneTimerPage`).
  int instanceMode = 0;                              // `*(instance + 4)`: board page (0 to 3)
  const GameSettings* settings = nullptr;            // `DAT_0090e454`: the board is in the `IAM\GAMES` header
  bool messageActive = false;                        // `FetchTimerSlotFlags(GetTimerSlot(0), 1)`: the slot-0 message is running
  std::string messageText;                           // `DAT_006a4ca0`: its text (`CopyCurrentObjectEntryName`)
  // Options screen (`RenderUiElementText`).
  std::function<int32_t(int option, int word)> optionWord;  // 35 words per record; beyond, the next record's
  int optionDeviceMode = 0;                       // `INT_004dd628`: row chosen on the Controls page (1 keyboard and mouse, 2 pad)
  std::function<std::string(int kind, uint32_t code)> keyName;  // `GetKeyNameFromScanCode` (0x490bb0) (empty: no name)
  bool optionSoftwareEntry = true;                // option 8 ends with the original's "Software Rendering" entry (`kSoftwareRenderEntries`)
  std::function<const std::vector<std::string>*(int option)> displayModes;  // category 4 names (`*(word 23 + 0xC)`); null: word 23 is 0
};

// `DrawUiListEntries` (hook of element 0x4ceb70).
void drawUiListEntries(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawUiListHighlight` (hook of element 0x4ceb00).
void drawUiListHighlight(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawSaveSlotEntryText` (hook of element 0x4ce840).
void drawSaveSlotEntryText(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawUiSaveThumbnail` (hook of element 0x4ceab8).
void drawUiSaveThumbnail(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// `DrawSelectedListEntryQuad` (the nine rows of the Sneak object list): on the object action page (class 0x4deeb8), the
// selected object's row rectangle, or during a combination, the highlighted objects'.
void drawSelectedListEntryQuad(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawScenarTextElement` (examine pages): the active object's long text (or section `element + 0x1e`) in the element box.
void drawScenarTextElement(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `RenderUiElementByType`, by object type code: 2 the 3D model (`drawObjectScenePreview`), 4 text, 5 image; 2 and 5 then
// draw the text too.
void renderUiElementByType(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawUiNoiseOverlay`: noise overlay (`QueueUiNoiseOverlayCommand`, 0x4286f0) on the element box, at its priority.
void drawUiNoiseOverlay(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// `BlitUiElementSurface`: surface `element + 0x3C` (0: none) stretched into the box, no color key, priority layer - 1.
void blitUiElementSurface(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawCameraConeIndicator`: the player's view cone on the map, a gradient triangle (blue apex with alpha timer 2 / 2, two
// opaque white corners 40 pixels out at ±30 degrees from yaw). `x`, `y` in screen pixels, `yaw` in degrees.
void drawCameraConeIndicator(int x, int y, float yaw, int layer, UiDrawEnv& env);
// `DrawAreaLocationOverlay`: the city map of `element + 0x3C` (`area_map.h`): player (view cone and name) and the city's
// destinations (red triangle and name).
void drawAreaLocationOverlay(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// `DrawSceneTimerPage`: best times of the instance page (five "rank.- name" / minutes'seconds"hundredths rows) under two
// title lines, then the running message.
void drawSceneTimerPage(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// `RenderUiElementText` (hook of the 16 cells of options screen 0x23): name and value of option `element + 0x3c` by category
// (word 0): 0 choice list, 1 slider (200-unit bar from yellow to red), 2 / 5 / 6 label only, 3 bound keys, 4 display mode.
void drawOptionElementText(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// `DrawCharacterStatPanel` (Sneak Identity tab): labels (string lines 0xF to 0x18) and values of the character sheet on four rows.
void drawCharacterStatPanel(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawStatValueGauge`: value (font 'J'), frame (four lines) and fill of `value` over 200 units from (x, y) screen pixels;
// `params` is the panel's block (its font becomes 'C' afterwards).
void drawStatValueGauge(int x, int y, uint32_t color, int value, int height, TextRenderParams& params, UiDrawEnv& env);
// `DrawCharacterVitalsPanel` (Sneak Identity tab): a label and gauge per vital stat, and the health state in words.
void drawCharacterVitalsPanel(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// UI 3D scene layers (`QueueSceneLayerCommand`, 0x428900; `game/ui_scene_hooks.cpp`).
// `CalculateCameraFitDistance` (0x478de0): camera facing the node, `distance` back; `distance <= 0`: back by the largest
// bounding box dimension, seen with a 50-degree field of view.
render::Ui2dSceneLayer::Camera calculateCameraFitDistance(const UiScene& node, float distance);
// `BuildTimerAngleMatrix` (0x478ec0): rotates the node about its vertical axis by timer 4's angle (degrees).
void buildTimerAngleMatrix(const UiScene& node, int32_t angle);
// `QueueUiElementSprite` (0x478360): the scene in the element box (scaled), priority layer - 1.
void queueUiElementSprite(const UiElementView& element, PagePosition page, UiDrawEnv& env, int scene, const render::Ui2dSceneLayer::Camera& camera);
// `DrawSetekSceneSprite` (0x49df30), `DrawAnneauSceneSprite` (0x49dee0), `DrawImagerSceneSprite` (0x49df80): the three
// rotating objects of the Sneak wealth page (`scene` 0, 1, 2).
void drawCinematicSceneSprite(int scene, const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawAnimationScenePreview` (0x4779c0): the player character, framed at 3 m (118.11 units).
void drawAnimationScenePreview(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `DrawActiveScenePreview` (0x477ad0) and type 2 of `RenderUiElementByType`: model of the list's active object
// (`element + 0x3c`), framed on its box.
void drawObjectScenePreview(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);
// `QueueShootMecaOverlaySprite` (0x42e980, element 0x4c43d0 of shoot screen 0x22): the ring, framed at 10 units, rotating
// with timer 4.
void drawShootRingSprite(const UiScene& ring, const UiElementView& element, PagePosition page, UiDrawEnv& env);
// `QueueAnimationTrackSprite` (0x42e600, element 0x4c41d8 of mech shoot screen 0x21): the player character posed by `MECA.CTL`,
// framed at 10 m, rotating with timer 4.
void drawMecaAnimationSprite(const UiScene& animation, const UiElementView& element, PagePosition page, UiDrawEnv& env);
// `DrawActiveSceneSprite` (0x4782b0): the game's active scene seen by the game camera, in the element box (slider window).
void drawActiveSceneSprite(const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

// Runs the hook at `address`; false if it is not ported (the caller counts the element as unported).
bool runPreDrawHook(uint32_t address, const UiElementView& element, PagePosition page, UiDrawEnv& env, const UiHookState& state);

}  // namespace omikron::game::ui

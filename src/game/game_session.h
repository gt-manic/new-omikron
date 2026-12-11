#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "core/frame_clock.h"
#include "core/game_files.h"
#include "core/game_random.h"
#include "core/result.h"
#include "formats/bmp.h"
#include "formats/iam_global.h"
#include "formats/iam_objects.h"
#include "formats/save_games.h"
#include "game/weather.h"
#include "game/area_transition.h"
#include "game/camera.h"
#include "game/cloud_overlay.h"
#include "game/character_physics.h"
#include "game/collision_world.h"
#include "game/combat_log.h"
#include "game/dialogue.h"
#include "game/duel.h"
#include "game/effect_system.h"
#include "game/async_files.h"
#include "game/game_audio.h"
#include "game/hud.h"
#include "game/screen_fade.h"
#include "render/light_fade.h"
#include "render/screen_fade_noise.h"
#include "render/screen_noise.h"
#include "game/hud_draw.h"
#include "game/i2d.h"
#include "game/intro_movies.h"
#include "game/ui_particles.h"
#include "game/nav_map.h"
#include "game/game_loop.h"
#include "game/inserted_polygons.h"
#include "game/passers.h"
#include "game/perso.h"
#include "game/slider_drive.h"
#include "game/projectile_nodes.h"
#include "game/radar.h"
#include "game/scenario_engine.h"
#include "game/speech_morph.h"
#include "game/scenario_zones.h"
#include "game/scene_objects.h"
#include "game/scene_graph.h"
#include "game/settings.h"
#include "game/shooter.h"
#include "game/scene_scripts.h"
#include "game/scene_slots.h"
#include "game/tag_characters.h"
#include "game/ui_draw.h"
#include "game/ui_object_text.h"
#include "game/ui_scenes.h"
#include "game/text_layout.h"
#include "game/text_message.h"
#include "game/world.h"
#include "render/ui_command_list.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Screen rectangle of the cutscene still (`UpdateCutsceneSequence` 0x466e70): the whole screen when the image fits, otherwise
// the image scaled by min(W / w, (float)(H / h)) (the first quotient stays a double on the x87 stack) and centered:
// left (W - ftol(k w)) / 2, top (H - ftol(k h)) / 2, right (ftol(k w) + W) / 2, bottom (ftol(k h) + H) / 2.
render::Ui2dRect cutsceneRect(int width, int height, int screenWidth, int screenHeight);

// A game built from the installation files: every engine system, wired together, and the real game startup.
//
// `start()` is `RunScenarMode(0)`: `SeedScenarioStart` (0x40e170) reads `IAM\GLOBAL` and `IAM\START`, then
// `InitializeScenario` (0x40db00) loads the start area into slot 0. Mode 2 (`LoadScenarioStart` 0x40e060, after a too long
// intro wait) does the same without rereading `IAM\GLOBAL` or reseeding the random. `frame()` is then one `GameLoop` frame.
class GameSession {
 public:
  static Result<std::unique_ptr<GameSession>> create(const GameFiles& files);
  ~GameSession();
  // Scenario command `UseObjectFromList(index)`, sent by the Sneak: a consumable applies its effect to the active
  // character (status 2), anything else is loaded into the scene for the player's hand (status 1, value: scene object record).
  ui::Host::Reply useObjectFromList(int index);
  // Scenario command `CombineObjects({(first << 16) | second})`: `second` is an index in the current list, `first` too or -1
  // (the "is this object the bowl?" question). Status 1: done.
  ui::Host::Reply combineObjects(uint32_t packed);
  GameSession(const GameSession&) = delete;
  GameSession& operator=(const GameSession&) = delete;

  // `RunScenarMode(0)`, preceded by `LoadSaveGame` (the settings header of `IAM\GAMES`).
  void start();
  // `FLIS` videos: the player host (none: nothing plays, as in tests), `g_bSkipIntro` (`NOFMV`) and `g_nIntroMoviePlayed`.
  void setMoviePlayer(MoviePlayer* player) { moviePlayer_ = player; }
  void setSkipIntro(bool skip) { skipIntro_ = skip; }
  bool introMoviePlayed() const { return introMoviePlayed_; }
  // `GameStartup` (0x439470), between `Initialize3DEngine` (`start`) and `MainLoop`: EIDOS, QUANTIC, GAME.
  void playStartupMovies(bool splash = true);
  // `g_flStartMenuIdleTime`.
  float startMenuIdleTime() const { return startMenuIdle_.time; }
  // `DisplayTagMessage` (0x404590, opcode 0x5C): the object text goes to the bottom of the screen; the jingle (`<name>.ADP`)
  // and the cutscene still (type 0x10 objects: newspapers, notes, maps) are stored, and the player enters `Cutscene`.
  void displayTagMessage(std::span<const int32_t> args);
  // `LoadTagBitmap` (0x4048d0, opcode 0x5E): cutscene still `IMAGES\<6-digit hex id>.BMP` and the player in Cutscene until the
  // first key. No game script uses it.
  void loadTagBitmap(std::span<const int32_t> args);
  // `UpdateCutsceneSequence` (0x466e70): the `Cutscene` state of the player. The still is drawn at priority 3; the first new
  // key (not paused, screen 0x1F) releases it and restores the previous state (`Perso+0x198`); scenario zones are scanned either way.
  void updateCutscene(Perso& p);
  // `g_pCutsceneImage` (0x93072c) and `g_nCutsceneImageFromMessage`. `UpdateCutsceneSequence` frees the image without
  // clearing the pointer or the flag: `freed` records it.
  // Image id for the display host: base plus object, so id-keyed texture caches never show another newspaper's image.
  static constexpr int kCutsceneImageBase = 0x8000;
  // Object of `LoadTagBitmap` images (which have none): 0x4000 plus a per-call serial, for the same cache reason.
  static constexpr int kTagBitmapObject = 0x4000;
  // `g_pTurnCdSurface` (0x4e973c, `Images\turncd.bmp`, the "The Nomad Soul" logo): bottom-right loading indicator.
  static constexpr int kTurnCdImage = 0x190;
  struct CutsceneImage {
    int object = -1;
    std::string name;
    bool present = false, freed = false, fromMessage = false;
  };
  const CutsceneImage& cutsceneImage() const { return cutscene_; }
  int cutsceneImageId() const { return kCutsceneImageBase + cutscene_.object; }
  // `ExecuteMdGetObjectCommand` (0x46b380, after the camera): shows the picked object's name (short description of
  // `IAM\OBJECT`) and plays its voice `VOICEOFF\<name>.ADP` (name stored in `messageJingle()`).
  void showPickedObject(int record);
  // Scenario command `DisplayTextMessage(n)` (`ExecuteScenarOpcode` 0x4067d0): `MDPUTSNK` with nothing dropped (n = 0),
  // gesture 0x96 of `TriggerPersoBankMoveCommand` (n = 2).
  void showGlobalMessage(int message);
  // `LoadScptDataScene(name)` (0x41b5a0): scene `SCPTDATA\<name>`, whose sprite table is the object voice one
  // (`g_pObjectVoiceRecordList`): `aventure.SCX` at startup and after a fight, `fight.SCX` for duels, `shoot2.SCX` for shooting.
  // Models are read once per name.
  void loadScptDataScene(const std::string& name);
  const std::string& messageJingle() const { return messageJingle_; }
  bool messageVoiced() const { return messageVoiced_; }
  const std::string& messageImage() const { return messageImage_; }
  // The `DrawTextString` calls of the frame (message, timer): what a renderer would draw over the scene.
  const std::vector<TextCall>& textCalls() const { return textCalls_; }
  const TextMessage& message() const { return message_; }
  // The display host plugs `audio().device()` into the sound card.
  GameAudio& audio() { return audio_; }
  // Makes character `slot` speak (`StartPersoSpeechMorph`) without a dialogue (`--speak`).
  void startSpeech(int slot, const std::string& file) { dialogue_.startSpeechMorph(slot, file); }
  SpeechMorph& speech() { return speech_; }  // for render tests (stream frame)
  // Frame UI (display host only; the windowless engine draws nothing): `enableUiDrawing` writes text into the screen text
  // surface (cleared every frame); `buildUiFrame`, called after a frame, fills the 2D command list (`Flush2DRenderList`) with
  // the text, the HUD and the open I2D screens. Command image ids are those of `screenImage` (screen id + 1;
  // `hud_draw::kImage*` for gauges).
  void enableUiDrawing(bool on);
  void buildUiFrame();
  const render::Ui2dList& uiList() const { return uiList_; }
  // `g_dwScreenResolution` (640 x 480 by default): the whole screen.
  std::pair<int, int> screenResolution() const;
  // UI screen (scaled 640 x 480 frame, text surface, HUD, radar): the whole screen, except in widescreen on a display wider
  // than 4:3, where it is the full-height 4:3 frame, centered (`uiFrameLeft`, `Ui2dList::placeInFrame`).
  std::pair<int, int> logicalScreen() const;
  // Deviation (widescreen): true when a script parks the player outside the 4:3 frame to hide him; his model and shadow are
  // then not drawn. A list of known shots (`kParkedPlayerShots`), not a rule: elsewhere a character entering from the side
  // would pop in at the frame edge.
  bool playerOutsideOriginalFrame() const;
  int uiFrameLeft() const;
  // UI-only 3D scenes (Sneak rotating objects, preview character, active object model): the node tree of a
  // `Ui2dSceneLayer::scene` id (null for other scenes, such as the world `UiScenes::kActive`).
  SceneNodeTree* uiSceneTree(int handle) { return uiScenes_.tree(handle); }
  // The game camera (`g_adwGameCameraState`) as the world view command carries it.
  render::Ui2dSceneLayer::Camera gameCameraState();
  const TextSurface& uiTextSurface() const { return uiText_; }
  std::shared_ptr<const formats::Bitmap> screenImage(int imageId);
  std::shared_ptr<const formats::Bitmap> loadSlotThumbnail(int slot);
  // Cloud surface of the last `buildUiFrame` (640 x 480, null without a cloud command): source of `Ui2dCloud` copies.
  std::shared_ptr<const formats::Bitmap> cloudBitmap() const { return cloudBitmap_; }
  // What the last `buildUiFrame` could not draw, by original function name, with the element count.
  const std::map<std::string, uint32_t>& uiUnported() const { return uiUnported_; }
  // Text screen: `IAM\GAMES` resolution, windowed mode, game fonts (null if `FONTS` is unreadable).
  TextLayoutHost textHost(std::vector<TextCall>* calls);
  GameSettings& settings() { return settings_; }
  // Engine-only settings: read with the game ones (`loadSettings`) from `setEngineSettingsFile`, written back with them
  // (`SaveGamesDataBase`, if `enableSettingsWriteBack`).
  EngineSettings& engineSettings() { return engineSettings_; }
  // Per-object light weights carried across frames (`EngineSettings::smoothLightTransitions`).
  render::LightFade& lightFade() { return lightFade_; }
  // Clones of in-flight projectiles, as rendered.
  ProjectileNodes& projectileNodes() { return projectileNodes_; }
  void setEngineSettingsFile(std::filesystem::path path) { engineSettingsPath_ = std::move(path); }
  void loadSettings();
  void applySettings();
  // The `GameLoop` crowd update (`UpdatePersoList`) with duration `dt`; called by replays that supply their own duration.
  void updateCrowd(float dt);
  // `LoadSceneEffects` (0x41b4e0), the end of `LoadSCXScene`: the sibling effect file (`LoadEffectFile`,
  // `BuildSceneSoundEmitters`) and the scripted scene sprites.
  void loadEffects(uint32_t areaId, const std::string& file, const formats::Scx& scene);
  // `ParseEffectFile(shoot2.sfx)` and the `shoot2.scx` sprites (`InitializeTagSpawnScene`): the global shot effect bank.
  void loadGlobalEffects(const std::vector<uint8_t>& sfx);
  // One frame of `dt` units of 1/30 s.
  void frame(float dt = 1.0f);
  // `GetAsyncKeyState(VK_ESCAPE)`: read at the start of the next frame by `MainLoop`, which opens the pause unless suspended.
  void setEscapeKey(bool down) { updater_.globals.escapeDown = down; }
  // Deviation: the gamepad Start button follows the Dreamcast manual. In game it opens the pause like Escape; with the pause
  // open it closes it like "Resume" from any page; in the start menu it validates like action 4. Read at the next frame.
  void setStartButton(bool down) { startButton_ = down; }
  // `FlushInputBuffers` count (see `CharacterGlobals::inputFlushes`).
  uint32_t inputFlushes() const { return updater_.globals.inputFlushes; }
  // Deviation: right-stick aiming (`EngineSettings::rightStickAiming`) applies this frame when the option is on, the game is
  // not suspended, the controls are the shooting ones (`g_dwInputConfigIndex` = 2) and the player driver has mouse look
  // (bit 0x100, set by shooting). The right stick then aims (`game::stickLookDelta`) and the left one strafes
  // (`game::joystickTwinStickMask`).
  bool rightStickAimActive();
  // `g_flFrameDeltaTime` of the last frame (0 while paused): what rendering advances with (environment map angle and scroll).
  float lastFrameDelta() const { return lastDelta_; }
  FrameClock::Speech speechClock() const;  // the speech the clock is slaved to

  World& world() { return world_; }
  // The test bench forwards `pollInput` / `update` here.
  I2dScreens& i2d() { return i2d_; }
  // Start menu: typed characters and the quit request.
  void typeCharacter(char c) { menuHost_.type(c); }
  // `g_dwKeyboardCharCapture`: new-game name entry is waiting for characters (the window then enables text input).
  bool capturingChars() const { return menuHost_.capturing(); }
  bool quitRequested() const { return menuHost_.quitRequested; }
  const std::map<int, std::string>& savedSlots() const { return menuHost_.saved(); }
  // Settings headers the options screen "saved" (`SaveGamesDataBase`).
  const std::vector<std::vector<uint8_t>>& savedSettings() const { return menuHost_.savedSettings; }
  // Loads save `slot` from the open start menu like the "Load" button (developer tool). False without an open menu.
  bool loadSlotFromStartMenu(int slot) {
    if (!i2d_.closeStartMenu()) return false;
    menuHost_.setPendingScenarioId(slot);
    return true;
  }
  // Scenario commands the UI sent since the last call, in order: (original command number, first argument) — 25
  // `SetObjectListContext`, 26 `ClearActiveObjectSlot`, 29 `GetObjectListCount`, 30 `LoadActiveObjectRecord`,
  // 35 `UseObjectFromList`, 43 `AddZoneToScene`. A test bench compares them frame by frame against the trace.
  std::vector<std::pair<int, int>> takeScreenCommands() { return std::exchange(screenCommands_, {}); }
  // `ExecuteScenarCommand(SetObjectListContext, list)`: what a shop script does before opening the screen (stock, list 3).
  void setObjectListContext(int list) { screenHost_.setObjectListContext(list); }
  // `MoveObjectBetweenLists` (case 0x24 of `ExecuteScenarCommand`) as screens send it (tests).
  ui::Host::Reply moveObjectBetweenListsForTest(int object, int kind) { return screenHost_.moveObjectBetweenLists(object, kind); }
  // `SwitchSceneArea` (0x40e630): slider destination `index`; returns its shortkey reference (-1: none) and its position.
  int switchSceneArea(int index, Vec3* position);
  // The area-change branch of `SwitchSceneArea`, for tests: area `areaId` replaces both slots and the player joins it.
  void loadAreaForTest(uint32_t areaId) { loadDestinationArea(areaId); }
  const formats::Global& global() const { return *global_; }
  vm::TagVm& vm() { return vm_; }
  SceneSlots& slots() { return slots_; }
  AsyncFiles& asyncFiles() { return asyncFiles_; }
  SceneGraph& graph() { return graph_; }
  SceneGraphEffects& scriptEffects() { return effects_; }
  PersoSystem& persos() { return persos_; }
  const Dialogue& dialogue() const { return dialogue_; }
  TagCharacters& tagCharacters() { return tagCharacters_; }  // active character stats (`GetCharacterStat` / `SetCharacterStat`)
  PasserSystem& passers() { return passers_; }
  SliderDrive& sliderDrive() { return *sliderDrive_; }
  // Scene effects (paths, emitters, particles and their sprites).
  EffectSystem& sceneEffects() { return sceneEffects_; }
  const EffectSystem& sceneEffects() const { return sceneEffects_; }
  const std::vector<std::string>& effectErrors() const { return effectErrors_; }
  SceneObjects& objects() { return objects_; }
  AreaTransition& transitions() { return transitions_; }
  ScenarioZones& zones() { return zones_; }
  CharacterUpdater& characters() { return updater_; }
  GameCharacterHost& characterHost() { return characterHost_; }
  GameLoop& loop() { return *loop_; }
  ScenarioEngine& scenario() { return loop_->scenario(); }
  GameRandom& random() { return random_; }
  CharacterPhysics& physics() { return *physics_; }
  Duel& duel() { return duel_; }
  Shooter& shooter() { return shooter_; }
  // HUD state (gauges, particles). `hudDisplay` receives what to draw; the engine draws nothing itself.
  Hud& hud() { return *hud_; }
  Hud::Host* hudDisplay = nullptr;
  // Shooting screen opened by `LoadI2DBitmap` (0x21 or 0x22; 0: none).
  int shootScreenId() const { return shootScreenId_; }
  const Radar& radar() const { return radar_; }
  NavMap& navMap() { return navMap_; }
  RandomSource& navRandom() { return navRandom_; }
  CollisionWorld& collisionWorld() { return collisionWorld_; }
  CameraSystem& camera() { return *camera_; }
  // The camera part of `RenderGameFrame` (scenario camera opcodes, `UpdateCameraAudioSwitch`), for replacement loop hosts.
  GameLoop::Host& cameraLoopHost();
  // Observer of the `CompleteCameraWait(poolSlot)` calls the camera sends to the scenario engine.
  std::function<void(int poolSlot)> cameraWaitTap;

  // `IAM\GAMES`: the save file (the installation one by default; a copy to replay a given save).
  std::filesystem::path saveFilePath() const;  // for writing: `setSaveFile`, else the installation one, else where it would be created
  void setSaveFile(std::filesystem::path path) { savePath_ = std::move(path); }
  // Display hardware (window and GPU), unknown to the engine: the options screen reads display modes and the 3D driver name
  // from it and applies the chosen resolution.
  struct DisplayControl {
    std::function<std::vector<OptionsScreen::Host::DisplayMode>()> modes;
    std::function<void(int width, int height)> apply;
    std::function<void(bool fullscreen)> fullscreen;  // the "Fullscreen" option
    std::function<std::string()> deviceName;
    std::function<bool(int samples)> msaaSupported;
  };
  void setDisplayControl(DisplayControl control) { displayControl_ = std::move(control); }
  // The window entered or left fullscreen (option, F11, window controls): the "Fullscreen" setting follows and, with
  // `enableSettingsWriteBack`, only that key is written to the engine settings file at once.
  void windowFullscreenChanged(bool fullscreen);
  // Input devices, unknown to the engine: the options screen reads the button to bind (`GetFirstPressedButton`).
  struct InputControl {
    std::function<bool(int deviceMask, uint32_t& code)> firstPressedButton;
  };
  void setInputControl(InputControl control) { inputControl_ = std::move(control); }
  // `SaveGamesDataBase`: "save settings" rewrites the settings header (first 0xDA8 bytes) of the save file. Off by default:
  // only the game executable writes it, not tests.
  void enableSettingsWriteBack(bool on) { writeBackSettings_ = on; }
  // `SaveCurrentGameToSlot`, `ClearSaveSlot`, `ClearSaveSlotsByName` and `WriteSaveGameData` write `IAM\GAMES`
  // (`setSaveFile`, else the installation one). Off by default, like settings; when off, writes stay in memory.
  void enableSaveWriteBack(bool on) { writeBackSaves_ = on; }
  // `SaveCurrentGameToSlot` (0x408ef0): the slot image (name, clock, serialized scenario state, thumbnail); with
  // `enableSaveWriteBack` the file is rewritten. False (error in `errors()`) if the file cannot be read or written. As in the
  // original, the live scenario state receives the player's position, heading, area and linked scene (`SaveScenarioState`).
  bool saveCurrentGameToSlot(int slot);
  // `g_dwSaveHeaderDefaults`: the 32-byte name offered to saves (last loaded slot's, or a new game's name copied over it).
  const std::array<uint8_t, formats::kSaveNameSize>& saveHeaderDefaults() const { return saveHeaderDefaults_; }
  // Save thumbnail (`g_wSaveThumbnailPixels` 0x907fe0: 128 x 96, 5-5-5): requested by `ArmThumbnailRefresh` (camera flag
  // 0x2000), supplied by the world renderer (`CaptureSaveThumbnail` 0x4331b0).
  bool saveThumbnailPending() const { return thumbnailPending_; }
  void captureSaveThumbnail(const std::array<uint16_t, 0x3000>& pixels) {
    saveThumbnail_ = pixels;
    thumbnailPending_ = false;
  }
  const std::array<uint16_t, 0x3000>& saveThumbnail() const { return saveThumbnail_; }
  // Game clock (`g_dwGameClockTime`, `g_dwGameTimeMilliseconds`): set at startup and on save load, advanced by `UpdateGameClock`.
  uint32_t gameClockTime() const { return updater_.globals.gameClockTime; }
  uint32_t gameTimeMilliseconds() const { return updater_.globals.gameTimeMs; }
  // Camera was underwater at the last `UpdateAreaSlotObjectColors`: water clear color and far distance.
  bool sceneUnderwater() const { return sceneUnderwater_; }
  // `g_nRenderBackend`, chosen by `SelectRenderBackend` (0x42fa00): 0 normal, 1 grayscale. Opcodes 0x96 / 0x97 change it;
  // `ResetEngineAndReloadAdventureScene` and startup (`ResetRenderBackend` 0x42f9a0) reset it. All 3D scenes and the clear follow it.
  int renderBackend() const { return renderBackend_; }
  // Character shadows of the frame (`UpdateAllCharacters` -> `BuildCharacterShadow`): rebuild after
  // `PersoSystem::prepareRender`, before rendering scenes; `insertedPolygons(entry)` is the geometry added to that entry's scene.
  void buildCharacterShadows();
  const InsertedPolygons& insertedPolygons(int entry) const { return insertedPolygons_[static_cast<size_t>(entry)]; }
  // `LoadScenarioFromSave` immediately, without waiting for the running script (`RunScenarMode` only loads a pending save
  // once no scene context waits; at startup the intro holds it): for tools and tests, which have no menu.
  void loadSaveNow(int slot) { loadScenarioFromSave(slot); }
  // Name of the last loaded slot (`g_dwSaveHeaderDefaults`, offered for the next save).
  const std::string& saveName() const { return saveName_; }

  // Presentation opcodes (message, fades, flash, music, render...) scripts ran, by opcode: forwarded to the display host.
  const std::map<uint16_t, size_t>& presented() const { return presented_; }
  // Screen fades: state, and the quads of the last game frame (those `buildUiFrame` queues).
  const ScreenFade& screenFade() const { return fade_; }
  ScreenFade& screenFade() { return fade_; }
  const std::vector<ScreenFade::Overlay>& fadeOverlays() const { return fadeOverlays_; }
  // UI screen static noise (tests, captures).
  render::ScreenNoise& screenNoise() { return noise_; }
  // The other noise, armed by the mech shooting screen combat log: its state, its effect on the world in the last game frame.
  render::ScreenFadeNoise& screenFadeNoise() { return fadeNoise_; }
  // Weather (`RenderWeatherSnow`): state, and what the passes of the last 2D list flush leave to draw (one per weather-bit
  // world layer, neighbour first).
  Weather& weather() { return weather_; }
  const Weather& weather() const { return weather_; }
  const std::vector<Weather::Drawing>& weatherDrawing() const { return weatherDrawing_; }
  // Streaks and flakes of the last pass, into `list.worldOverlay`, projected for a `width` x `height` screen (logical space).
  void queueWeather(render::Ui2dList& list, int width, int height);
  const std::shared_ptr<const render::ShiftEffect>& worldShift() const { return worldShift_; }
  CombatActionLog& combatLog() { return combatLog_; }
  void armFadeNoise();  // `StartScreenFadeNoise` at game time

  // Errors from every system (loop, scenario engine, loads) and from startup itself.
  std::vector<std::string> errors() const;

 private:
  class StartHost;
  class TrafficHost;
  class SessionCameraHost;
  class LoopHost;
  class ZoneHost;
  class DuelHost;
  class HudHost;

  GameSession(const GameFiles& files, formats::ScenarioState start, std::shared_ptr<const formats::Global> global);

  std::map<uint16_t, size_t> presented_;

  // `SeedScenarioStart` (`first`) / `LoadScenarioStart`: reset scene and tag tables, fresh scenario state, `InitializeScenario`.
  void seedScenario(bool first);
  void initializeScenario();
  // `LoadScenarioFromSave` (0x408fc0, called by `RunScenarMode` when a save is pending and the scene script is done) and
  // `SwapActiveScene` (0x40e260, scene teardown).
  void loadScenarioFromSave(int slot);
  void swapActiveScene();
  // `ResetEngineAndReloadAdventureScene` (0x4193e0, start of `SwapActiveScene`): leaves duel, shooting and screens, resets
  // camera, crowd, fades, timer and reads.
  void resetEngineAndReloadAdventureScene();
  // `DispatchObjectTick` (0x42a340): open screens get their end function called (videophone, shooting screen).
  void dispatchObjectTick();
  // The open shooting screen (0x21, 0x22) draws at the end of the frame (`Flush2DRenderList`).
  void renderShootScreen();
  // Page elements of shooting screen `screen` (`RenderUiElementWithStateCheck` 0x475ce0 past its condition), on the frame list.
  void drawShootScreen(int screen);
  void drawTextMenu();
  void updateSpeech();
  void startTagSpeechMorph(std::span<const int32_t> args, const vm::TagContext& ctx);
  void drawMessage();
  void tagFade(uint16_t opcode, std::span<const int32_t> args, const vm::TagContext& ctx);
  // Opcode 0x8E `InsertTagBestTimeAndShowScores` (0x405cd0).
  bool insertBestTimeAndShowScores(int character, int timeVariable, int page);
  void advanceFades();
  // `SetUiViewport` (0x476290, called by each open page's draw in `Flush2DRenderList`): a page with flag 0x40000800 sets
  // `g_bGameActive` to 1, even while paused (shop, Sneak...).
  void queueWorldLayers();
  void queueTurnCdLogo();
  void applyPageViewports();
  void generateNoise();
  // `ApplyScreenFadeNoise` (0x432f40), called by `RenderSceneLayerCommand` for the world layer (priority 1) on each 2D list flush.
  void applyFadeNoise();
  // `RenderWeatherSnow` for each world layer `RenderSceneLayerCommand` runs on this flush (before `ApplyScreenFadeNoise`).
  void runWeather();
  // Area-change branch of `SwitchSceneArea` (0x40e630): the destination area replaces both slots and the player joins it.
  void loadDestinationArea(uint32_t areaId);
  // The active character part of `InitializeScenario`.
  void createActivePlayer();
  // Scene render list (`g_pSceneRenderList`) walked by collision queries: decors of the active scene chain, in chain order.
  void syncCollisionWorld();
  // `ExitSliderInterfaceMode` (after the Active state).
  void leaveSlider(Perso& player);
  // Scenario command `LoadPersoAnimBank`.
  void loadExplorationBank();
  // Scenario camera opcodes (0x5F, 0x60, 0x7E).
  void cameraCut(const World::Listener::CameraCut& cut);
  // `ExecuteScenarCommand(CameraFromSceneEntity, zone)`: the camera imposed by the zone the player enters.
  void cameraFromZone(const ZoneRef& zone);
  const ObjectLists::Header* objectHeader(int id);
  // `FindScenarioObjectByPair` (0x409650): the `IAM\GLOBAL` combination pair made of `a` and `b`, in either order (nullptr: none).
  const formats::GlobalPair* findScenarioObjectByPair(int a, int b) const;
  // `RegisterZone` (0x4095d0): the first free `g_wObjectSlotIdTable` entry receives the id (-1: table full).
  int registerZone(int objectId);
  // Scenario command `LoadActiveObjectRecord`, not recorded in `screenCommands_` (drawing also calls it through
  // `ResolveActiveObjectRecord`): {scene slot, status}.
  ui::Host::Reply loadActiveObject(int index);
  // `ClearInventorySlot` then `UnloadSceneObjectRecord` of the active object, if a slot is taken.
  void unloadActiveObject();
  // `LoadAnimationFile` (0x4778e0, `ANIMS\<name>`): the player model in the file's first pose, as `UiScenes::kAnimation`.
  void loadAnimationFile(const std::string& name);
  // UI scenes read by the draw hooks (see `game/ui_scene_hooks`).
  void fillSceneHooks(ui::UiHookState& hooks);
  // What `GetObjectName`, `GetObjectField` and `GetVisibleObjectName` read: the current list (`g_pCurrentObjectList`),
  // `IAM\OBJECT` entries, the active character's ammo and visible destinations.
  ui::ObjectTextSource objectTextSource();
  // String table `IAM\<category>` of a screen (loaded once; null without a file).
  const ui::TextObject* textObject(const std::string& category);
  void fail(std::string message) { errors_.push_back(std::move(message)); }

  const GameFiles& files_;
  // Gamepad Start button this frame and the previous one. "Previous" starts pressed (and is again after the menu idle video):
  // the Start that stopped a video must be released first, or it would validate "New Game" when the menu opens.
  bool startButton_ = false, startButtonBefore_ = true;
  GameAudio audio_;
  AsyncFiles asyncFiles_;  // the original's asynchronous file reads: latency of area and music loads
  // `PlayMusicTrack(track, mode)` with async reads: `StopMusicStream` clears the queue if a music read is pending; outside
  // mode 0 the file is queued and the stream starts when the read ends (`LaunchMusicStreamFromPath`).
  void playMusic(int16_t track, int32_t mode);
  // `BuyObject` on list 2 (the advice log): rings (stat 5) are debited by the cost if there are enough.
  bool payAdvice(int cost);
  std::shared_ptr<const formats::Global> global_;
  GameSceneSource sceneSource_;
  GameScxSource scxSource_;
  GameDecorSource decorSource_;
  GameMiscMeshSource miscMeshSource_;
  GamePersoModelSource modelSource_;
  GameObjectModelSource objectSource_;
  UiScenes uiScenes_;
  bool objectCatalogLoaded_ = false;
  std::optional<FontSet> fonts_;
  TextMessage message_;
  std::vector<TextCall> textCalls_;
  bool uiDrawing_ = false;
  bool drawingHud() const { return uiDrawing_ && hudResources_.has_value(); }
  render::Ui2dList uiList_;
  render::Ui2dList hudList_;  // what the HUD queued during the frame (cleared at the start of `frame`)
  ScreenFade fade_;
  // World layers `RenderGameFrame` queued in the last game frame (`g_bGameActive` set: neighbour zone then current zone);
  // `buildUiFrame` puts them back at the head of the list.
  int worldLayers_ = 0;
  // What `RenderScreenFadeOverlays` queued in the last game frame; `buildUiFrame` re-adds it until a new frame runs.
  std::vector<ScreenFade::Overlay> fadeOverlays_;
  render::ScreenNoise noise_;                                                  // globals of `RenderScreenNoiseOverlay`
  Weather weather_;
  std::vector<Weather::Drawing> weatherDrawing_;
  render::ScreenFadeNoise fadeNoise_;                                          // globals of `ApplyScreenFadeNoise`
  std::shared_ptr<const render::ShiftEffect> worldShift_;                      // its effect in the last game frame (null: none)
  CombatActionLog combatLog_;                                                  // combat log history (`DAT_004eb808`)
  uint64_t noiseFrame_ = UINT64_MAX;                                           // game frame `noiseEffects_` was drawn for
  std::vector<render::Ui2dRect> noiseRects_;                                   // rectangles of this frame's noise commands
  std::vector<std::shared_ptr<const render::NoiseEffect>> noiseEffects_;       // drawn once per game frame, even if rendered several times
  std::optional<hud_draw::Resources> hudResources_;
  TextSurface uiText_;
  std::map<int, std::shared_ptr<const formats::Bitmap>> screenImages_;
  ui::ParticleEmitter uiEmitter_;      // `DAT_006a4d20`: cursor sparks of UI screens
  // Deviation: the original draws from the simulation `rand()`; the sparks have their own display stream.
  MsvcrtRandom uiRandom_;
  std::unique_ptr<CloudOverlay> clouds_;                    // `CreateCloudOverlaySurface`: created by the first page that needs it
  bool cloudsFailed_ = false;
  std::shared_ptr<const formats::Bitmap> cloudBitmap_;
  std::map<std::string, ui::TextObject> textObjects_;
  std::map<std::string, uint32_t> uiUnported_;
  std::string messageJingle_, messageImage_;
  bool messageVoiced_ = false;  // voiced (`VOICEOFF`, not a jingle): hidden without subtitles (deviation, "Subtitles" option)
  CutsceneImage cutscene_;
  int tagBitmapSerial_ = 0;  // `LoadTagBitmap`: serial of the next image (see `kTagBitmapObject`)
  std::vector<ObjectLists::Header> objectHeaders_;
  std::vector<std::string> objectMessages_;  // object text (`+0x118`, CP1252): what opcode 0x5C shows
  std::vector<uint16_t> objectTypes_;        // `+0x02`
  std::vector<std::string> objectNames_;  // file name (`MESHES\OBJETS\<name>.3DO`) of each `IAM\OBJECT` object
  std::vector<std::string> objectShortDescriptions_;  // short description (`+0x18`, CP1252): the name lists show (`GetObjectName`)
  World world_;
  vm::TagVm vm_;
  SceneGraphEffects effects_;
  SceneScripts handlers_;
  SceneGraph graph_;
  SceneSlots slots_;
  PersoSystem persos_;
  SceneObjects objects_;
  ProjectileNodes projectileNodes_;
  PasserSystem passers_;
  EffectSystem sceneEffects_;
  std::vector<std::string> effectErrors_;  // unreadable effect files or sprites
  AreaTransition transitions_;
  ScenarioZones zones_;
  GameCharacterHost characterHost_;
  CharacterUpdater updater_;
  TagCharacters tagCharacters_;
  Dialogue dialogue_;
  SpeechMorph speech_;  // speech stream (`.3DM`): skeleton and face of the speaking character
  class ScreenHost : public I2dScreens::Host {
   public:
    explicit ScreenHost(GameSession& s) : session_(s) {}
    void loadUiSounds(const int32_t (&sounds)[12]) override { session_.audio_.loadUiSounds(sounds); }
    void freeUiSounds(const int32_t (&sounds)[12]) override { session_.audio_.freeUiSounds(sounds); }
    void playUiSound(int32_t id) override { session_.audio_.playUiSound(id); }
    void sound(int index) override { session_.audio_.playUiSound(index); }  // `PlaySoundByIndex` of the Sneak and shops
    void resumeGame() override;
    void flushPendingBitmap() override;
    bool cinematicSceneActive() override;
    // Sneak scenario commands and actions.
    void setObjectListContext(int list) override;
    Reply objectListCount() override;
    Reply loadActiveObjectRecord(int index) override;
    Reply objectField(int index) override;
    Reply moveObjectBetweenLists(int object, int kind) override;
    Reply isObjectInList(int object) override;
    int countVisibleObjects() override;
    void loadScenarObjectImage(int index) override;
    void freeScenarObjectImage() override;
    Reply useObjectFromList(int index) override;
    Reply buyObject(int index) override;
    Reply sellObject(int index) override;
    void screenMessage(int screen, int line) override;
    int characterStat(int stat) override;
    void addZoneToScene(int zone, int slot) override;
    void attachObjectToPlayer(int record) override;
    bool combineObjects(int first, int second) override;
    bool playerPosition(Vec3& out) override;
    bool destinationPosition(int rank, Vec3& out) override;
    std::string activeSceneBaseName() override;
    int loadSceneBackgroundImage(const std::string& baseName) override;
    void freeSceneBackgroundImage(int image) override;
    bool callSliderToPosition(const Vec3& target) override;
    int sceneAreaTransitionId() override;
    void setSceneAreaTransitionId(int id) override;
    void clearActiveObjectSlot() override;
    bool startCameraFollow() override;
    void seatPlayerInSlider() override;
    void enableCinematicScene() override;
    void loadCinematicScenes() override;
    void releaseCinematicScenes() override;
    void message(int line) override;
    int objectTypeCode(int object) override;

   private:
    GameSession& session_;
  };
  ScreenHost screenHost_{*this};
  // Start menu: the `IAM\GAMES` save table, the save the game loads, new-game name entry.
  class MenuHost : public StartMenu::Host, public PauseMenu::Host, public OptionsScreen::Host {
   public:
    explicit MenuHost(GameSession& s) : session_(s) {}
    bool loadSlotNames(std::array<std::string, StartMenu::kSlotCount>& names) override;
    void loadSlotDetails(std::array<SaveSlotDetails, StartMenu::kSlotCount>& details) override;
    void clearSlot(int slot) override;
    void clearSlotsByName(const std::string& name) override;
    void setNewGameName(const std::string& name) override { session_.setSaveHeaderName(name); }
    void createSaveFile() override;  // `WriteSaveGameData`: creates the file when missing (with `enableSaveWriteBack`)
    void setPendingScenarioId(int slot) override;
    int addZoneAndGetVariable() override;
    bool buyAdvice(int cost) override;
    // `EnableKeyboardCharCapture` (0x439790) / `DisableKeyboardCharCapture` (0x4397e0): the pending character is dropped.
    void captureChars(bool enable) override {
      capturing_ = enable;
      typed_ = 0;
    }
    char consumeChar() override;
    void quit() override { quitRequested = true; }
    GameSettings& settings() override { return session_.settings_; }
    EngineSettings& engineSettings() override { return session_.engineSettings_; }
    void settingsChanged() override { session_.applySettings(); }
    void testVoiceVolume() override { session_.audio_.startVoice("VOICEOFF\\zvod001.adp"); }
    void setSound3dMode(bool enabled) override { session_.audio_.set3dMode(enabled); }
    void applyInputBindings(int family) override;  // `ApplyInputBindings`: the family, then the player's action queue cleared
    int inputConfigIndex() override { return session_.characterHost_.inputConfigIndex(); }
    void startTimer() override { session_.world_.clock.startTimer(session_.world_.elapsedMs); }
    void stopTimer() override { session_.world_.clock.stopTimer(session_.world_.elapsedMs); }
    void suspendAudio() override { session_.audio_.suspend(); }  // `PauseAllVoices`, `StopStreamSound`, `StopMusicSound`
    void resumeAudio() override { session_.audio_.resume(); }    // `PlayMusicSound`, `PlayStreamSound`, `ResumeAllVoices`
    void sleep(uint32_t ms) override { sleptMs += ms; }
    void resetInputRepeat() override { session_.updater_.inputRepeatCounter = 0; }
    void flushInputBuffers() override { ++session_.updater_.globals.inputFlushes; }
    uint32_t sleptMs = 0;  // requested `Sleep`s (a real wait in the original, which the engine's virtual clock does not live)
    void saveSettings() override;  // `SaveGamesDataBase`: the header is kept; written to `IAM\GAMES` only with `enableSettingsWriteBack`
    std::vector<OptionsScreen::Host::DisplayMode> displayModes() override { return session_.displayControl_.modes ? session_.displayControl_.modes() : std::vector<DisplayMode>{}; }
    void applyDisplayMode(int width, int height) override {
      if (session_.displayControl_.apply) session_.displayControl_.apply(width, height);
    }
    void applyFullscreen(bool fullscreen) override {
      if (session_.displayControl_.fullscreen) session_.displayControl_.fullscreen(fullscreen);
    }
    std::string graphicsDeviceName() override { return session_.displayControl_.deviceName ? session_.displayControl_.deviceName() : std::string(); }
    bool msaaSupported(int samples) override { return !session_.displayControl_.msaaSupported || session_.displayControl_.msaaSupported(samples); }
    bool firstPressedButton(int deviceMask, uint32_t& code) override {
      code = 0;
      return session_.inputControl_.firstPressedButton && session_.inputControl_.firstPressedButton(deviceMask, code);
    }
    std::vector<std::vector<uint8_t>> savedSettings;
    void resetPlayerControl() override;
    void setPlayerControlHidden(bool argument) override;
    void enableCinematicScene() override { session_.loop_->scenario().cinematicSceneActive = true; }
    int characterStat(int stat) override;
    void setCharacterStat(int stat, int value) override;
    std::string saveName() override { return session_.saveName_; }
    void saveToSlot(int slot) override;
    // Slots written by the save screen when `IAM\GAMES` is not rewritten (slot name by number).
    const std::map<int, std::string>& saved() const { return saved_; }

    // `HandleGameWindowMessage` (0x438c00), `WM_CHAR` while capturing: the character replaces the pending one and is not passed
    // to `DefWindowProcA`. Only one waits: of two characters typed between reads, only the second stays.
    void type(char c) {
      if (capturing_) typed_ = c;
    }
    bool capturing() const { return capturing_; }
    bool quitRequested = false;  // `PostQuitMessage`: "Quit" confirmed

   private:
    GameSession& session_;
    bool capturing_ = false;
    char typed_ = 0;  // `DAT_0052dd30`
    std::map<int, std::string> saved_;
    std::map<int, SaveSlotDetails> savedDetails_;  // date and play time of each written slot (`GetGameClockTime`, `GetGameTimeHourOffset`)
    std::set<int> cleared_;  // slots the menu deleted when `IAM\GAMES` is not rewritten (`ClearSaveSlot` rewrites it in the original)
  };
  MenuHost menuHost_{*this};
  I2dScreens i2d_;
  GameSettings settings_;
  EngineSettings engineSettings_;
  render::LightFade lightFade_;
  std::filesystem::path engineSettingsPath_;  // empty: neither read nor written
  std::vector<std::pair<int, int>> screenCommands_;
  float lastDelta_ = 1.0f;
  float frameDelta_ = 1.0f;     // `dt` of the frame before suspension (0x4c30e0), for the UI
  bool zeroNextDelta_ = false;  // `UpdateFrameClock`: `dt` = 0 next frame when the game is suspended at frame end
  MoviePlayer* moviePlayer_ = nullptr;
  bool skipIntro_ = false;         // `g_bSkipIntro` @ 0x009103cd
  bool introMoviePlayed_ = false;  // `g_nIntroMoviePlayed` @ 0x0052dd54
  StartMenuIdle startMenuIdle_;
  void updateStartMenuIdle(float dt);
  // Active object of scenario commands (`LoadActiveObjectRecord`: `g_dwScenarActiveFileId`, `g_nScenarActiveObjectSlot` != -1
  // and the long text copied into `DAT_004e6720`).
  int activeObjectId_ = -1;
  int activeObjectSlot_ = -1;  // `g_nScenarActiveObjectSlot`: scene slot (`RegisterZone`) of the active object model, -1: none
  std::string activeObjectDescription_;
  std::map<std::string, std::vector<EffectSpriteModel>> scptDataSprites_;
  int objectImageId_ = -1;  // object whose image is the global surface `DAT_006a5094` (-1: none)
  // `_DAT_004e6c70`: the current combination is in the sacred bowl (1, set by the `CombineObjects` question), by hand (0) or
  // just succeeded (-1); an `IAM\GLOBAL` pair only combines if its state (+0x06: 1 for a spell recipe) equals it. Never saved
  // nor reset elsewhere.
  int combineInBowl_ = 0;
  int currentObjectList_ = -1;  // `g_pCurrentObjectList` @ 0x004c0b64, read by list commands (-1: none)
  CollisionWorld collisionWorld_;
  std::unique_ptr<CharacterPhysics> physics_;
  GameRandom random_;
  Duel duel_;
  NavMap navMap_;
  RandomSource navRandom_;
  // Map-cell doors: SCX object pairs of the scene of the map area's entry (`g_pMapLayerData`, set by `LoadMap2D`); a door
  // opens when the player enters its type 0x10 cell.
  class NavDoorHost : public NavMap::Host {
   public:
    explicit NavDoorHost(GameSession& s) : session_(s) {}
    int doorPairState(int idA, int idB) override;
    bool ownerLoaded() override { return session_.graph_.findEntry(session_.navMap_.areaId()) >= 0; }  // `FindPlayerSlotByOwnerObject(g_dwTransitionMapHandle)`
    void activateDoorObject(int id) override { session_.graph_.activateSceneObject(id, static_cast<int32_t>(session_.navMap_.areaId()), -1, 0); }

   private:
    GameSession& session_;
  };
  NavDoorHost navDoorHost_{*this};
  Shooter shooter_;
  std::unique_ptr<StartHost> startHost_;
  std::unique_ptr<TrafficHost> trafficHost_;
  std::unique_ptr<SliderDrive> sliderDrive_;  // manual slider driving (`StartCameraFollow`, `UpdateCameraSystem`)
  std::unique_ptr<SessionCameraHost> cameraHost_;
  std::unique_ptr<CameraSystem> camera_;
  std::unique_ptr<LoopHost> loopHost_;
  std::unique_ptr<ZoneHost> zoneHost_;
  std::unique_ptr<DuelHost> duelHost_;
  std::unique_ptr<HudHost> hudHost_;
  std::unique_ptr<Hud> hud_;
  int shootScreenId_ = 0;
  Radar radar_{world_.radarEnabled};  // shooting screen radar; its switch is that of opcodes 0x92 / 0x93
  bool shootDrawn_ = false;           // `renderShootScreen` drew the shooting screen this frame (`buildUiFrame` draws its elements)
  std::string ringsText_;             // static text of element 0x004C4418 (`DAT_004c47f4`) rewritten by `UpdateHudRingsCounterText`
  bool weaponReload_ = false;         // `DAT_0090e104`: the shooting screen weapon model must be reloaded
  std::array<InsertedPolygons, 2> insertedPolygons_;  // per-entry geometry of the frame (`BeginInsertPolygon`)
  int renderBackend_ = 0;             // `g_nRenderBackend`
  bool sceneUnderwater_ = false;      // `g_nCameraAudioSwitchState == 1` at the last `UpdateAreaSlotObjectColors` (frame end)
  // `ReloadSceneObjectForUi` (0x42ea10): the player's held weapon model, reloaded on demand, in the box of element 0x004C4460.
  void drawShootWeapon(ui::UiElementView& element, ui::PagePosition page, ui::UiDrawEnv& env);
  CameraState scenarioCameraState_;  // `DAT_004e6c40`: camera state filled by scenario opcodes
  std::unique_ptr<GameLoop> loop_;
  std::filesystem::path savePath_;
  DisplayControl displayControl_;
  InputControl inputControl_;
  bool writeBackSettings_ = false;
  std::filesystem::path settingsFile() const;  // `IAM\GAMES`: `setSaveFile`, else the installation one (empty if missing)
  std::string saveName_;
  std::array<uint8_t, formats::kSaveNameSize> saveHeaderDefaults_{};  // `g_dwSaveHeaderDefaults` @ 0x006a05c0
  void setSaveHeaderName(const std::string& name);                    // `CreateNewSaveGame`: string and null copied over the 32 bytes
  std::array<uint16_t, 0x3000> saveThumbnail_{};                      // `g_wSaveThumbnailPixels` @ 0x00907fe0
  bool thumbnailPending_ = false;                                     // `g_dwSaveThumbnailCapturePending` @ 0x0052b92c
  bool writeBackSaves_ = false;
  bool editSaveFile(const char* what, const std::function<Result<bool>(std::span<uint8_t>)>& edit);  // rewrites the whole file, as the original
  std::vector<std::string> errors_;
};

}  // namespace omikron::game

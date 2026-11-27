#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "core/result.h"
#include "formats/iam_container.h"
#include "formats/iam_dialog.h"
#include "game/camera.h"
#include "game/character_update.h"
#include "game/perso.h"
#include "game/scene_graph.h"
#include "game/scene_slots.h"
#include "game/text_menu.h"
#include "vm/tag_interpreter.h"

namespace omikron::game {

// Dialogue with a character (`IAM\DIALOG`): `LoadDialogFile` (0x401800, tag opcode 0x3D), `StartDialogueScene`, the text
// menu state machine `UpdateTextMenu` (`g_dwDialogueMenuState`), the dialogue scenario commands, `StopDialogueScene`,
// and the speech side (`StartPersoSpeechMorph`, `ReinitCharacterSceneState`).
//
// States (`globals.dialogueMenuState`): 0 idle, 1 build text, 2 wait (text), 7 / 8 wait on a special voice ("125338":
// any key; "02E19A": end of stream), 3 follow-up line, 5 wait after it, 6 rebuild menu, 4 choice menu. Keys come from
// `UpdateAllCharacters` (0x10 validate, 8 down, 4 up).
//
// The panel (`textMenu()`, drawn by `drawTextMenuPanel`) holds entries, colors, rectangles and long-line scroll. Voice,
// lips and talking skeleton (`game/speech_morph`) and music are wired by the session. Character render flags not ported.
// `HasUnresolvedSceneReferences` (0x44b460) is misnamed: true if the scene object's pass count is -1, or a command of
// one of its steps has an execution limit of -1. Null: false.
bool loopsForever(const formats::ScxObject* object);

class Dialogue {
 public:
  Dialogue(const GameFiles& files, SceneSlots& slots, SceneGraph& graph, PersoSystem& persos, CharacterUpdater& updater, vm::TagVm& vm)
      : files_(files), slots_(slots), graph_(graph), persos_(persos), updater_(updater), vm_(vm) {}

  // `EndDialogue` scenario command: `FreeDialogFile`, `StopDialogueScene`, `g_nScenarioMode = 1`. Wired to
  // `ScenarioEngine::endDialogue`, whose host calls back `finish()`.
  std::function<void()> endCommand;
  // Observer of dialogue scenario commands (original name, four arguments; `SetupDialogCamera`: both cameras, player, character).
  std::function<void(const char* name, int a, int b, int c, int d)> commandTap;
  // Voice audio stream (`StartPersoSpeechMorph` / `StopSecondaryAudioStream` / `CheckStreamTimeout`). Without audio it only
  // stops through `stopSpeech` (a key or the end of the dialogue).
  std::function<bool(int characterSlot, const std::string& morphFile)> startSpeech;
  std::function<void()> stopSpeech;
  // `GetControlledPersoIndex` (0x457030): the character used when a dialogue or speech asks for -1 (owner not in the active area).
  std::function<int()> controlledPersoIndex;
  // `DisplayTextMessage("")` in `LoadDialogFile` (0x401a45): clears the bottom-of-screen message.
  std::function<void()> clearMessage;
  // Text menu layout: `g_dwScreenResolution` and `ConfigureTextRenderer` in measure-only mode (flag 0x40) on the rectangle,
  // returning the text block height. Unset (tests without fonts): 640 x 480 and zero height.
  std::function<std::pair<int, int>()> screenSize;
  std::function<int(int x, int y, int right, int bottom, const std::string& text)> measureText;
  // `g_bAutoCameraPlayer` (dev INI key `autocameraplayer`, read only by dead code: 0 in the shipped game): `StopDialogueScene`
  // returns the camera to the player (mode 0).
  bool autoCameraPlayer = false;
  // Deviation: the Subtitles option (`EngineSettings::subtitles`). Off: a line whose voice started is not drawn (`lineHidden`)
  // and advances at voice end as if validated; unvoiced lines, the follow-up line and the menu stay. Unset or true: original.
  std::function<bool()> subtitles;

  // `LoadDialogFile(index)`: loads dialogue `index` of `IAM\DIALOG` and starts the scene (the caller sets scenario mode 3).
  Status load(int index);
  // `StartDialogueScene(character, entry)`: the player enters the Dead state (scripted pause), the menu state 1.
  Status start(int characterSlot, int entryId);
  // `UpdateTextMenu(phase, keys)` (0x46a200), called by `UpdateAllCharacters` for the player in the Dead state.
  void update(int phase, uint32_t keys);
  // `FreeDialogFile` + `StopDialogueScene` (the part of `EndDialogue` that leaves the scenario mode alone).
  void finish();
  // `ReinitCharacterSceneState` (0x466a60): SceneReinit state of a character that speaks (or spoke).
  void reinitCharacterSceneState(Perso& p);

  // `StartPersoSpeechMorph(character, file)` (0x41afc0): stops the previous voice, enters SceneReinit and starts the `.3dm`
  // stream (opcode 0x90, like dialogue).
  void startSpeechMorph(int characterSlot, const std::string& file);

  bool active() const { return dialog_ != nullptr; }
  const formats::Dialog* dialog() const { return dialog_.get(); }
  int characterSlot() const { return characterIndex_; }
  int currentEntry() const { return entryId_; }
  // Shown menu: choices (index in the entry, label), the one under the cursor, and the line text.
  struct Choice {
    int index = 0;
    std::string text;  // CP1252 bytes (`DialogEntry::textRaw`): the text engine indexes fonts by byte
  };
  const std::vector<Choice>& choices() const { return choices_; }
  int cursor() const { return cursor_; }
  const std::string& line() const { return line_; }
  bool menuActive() const { return menu_.active; }
  // `g_nTextMenuActive = 0` in `ResetEngineAndReloadAdventureScene` (0x4193e0): panel no longer drawn, the rest of its state kept.
  void hideTextMenu() { menu_.active = false; }
  // State read by `DrawTextMenuPanel`: entries, position, scroll, arrows (`game/text_menu`).
  const TextMenu& textMenu() const { return menu_; }
  // The shown line is voiced and Subtitles is off: the panel is not drawn.
  bool lineHidden() const { return lineHidden_; }
  // Errors met (missing entry, failed script...).
  const std::vector<std::string>& errors() const { return errors_; }

 private:
  const formats::DialogEntry* entry(int id) const;
  bool buildChoices();
  // `screen` = `g_dwScreenResolution`.
  std::pair<int, int> screen() const { return screenSize ? screenSize() : std::pair<int, int>{640, 480}; }
  int measure(int x, int y, int right, int bottom, const std::string& text) const { return measureText ? measureText(x, y, right, bottom, text) : 0; }
  void layoutLine(const std::string& text);
  void moveCursor(int from, int to);
  void setupCamera(int first, int second, int playerSlot, int characterSlot);
  void showLine(const formats::DialogEntry& e, bool firstEntry);
  int32_t runScript(uint32_t offset, bool wantValue);
  void tap(const char* name, int a = 0, int b = 0, int c = 0, int d = 0) {
    if (commandTap) commandTap(name, a, b, c, d);
  }
  void fail(std::string message) { errors_.push_back(std::move(message)); }

  const GameFiles& files_;
  SceneSlots& slots_;
  SceneGraph& graph_;
  PersoSystem& persos_;
  CharacterUpdater& updater_;
  vm::TagVm& vm_;

  std::optional<formats::IamContainer> container_;
  std::shared_ptr<formats::Dialog> dialog_;  // `g_pDialogFileData`
  int ownerSlot_ = -1;                       // `g_dwDialogOwnerObjectId`
  int characterIndex_ = -1;                  // `g_nDialogueCharacterIndex`
  int entryId_ = 0;                          // `g_dwDialogueScenarId`: current entry id
  TextMenu menu_;                            // `g_nTextMenuActive` and the rest of the panel state
  std::vector<Choice> choices_;              // `g_wTextMenuItemIds` and labels
  int cursor_ = 0;                           // `g_nTextMenuCursorIndex`
  std::string line_;                         // shown line text (CP1252 bytes)
  bool lineHidden_ = false;                  // `subtitles` off and the line's voice started
  bool speechStarted_ = false;               // the last `startSpeech` started the voice
  CameraState cameraState_;                  // `DAT_004e61a8`: camera state of the dialogue shots
  std::vector<std::string> errors_;
};

}  // namespace omikron::game

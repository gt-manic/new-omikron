#include "game/dialogue.h"

#include "core/orig_addr.h"
#include "formats/iam_container.h"
#include "game/animation_math.h"
#include "game/perso_moves.h"

namespace omikron::game {

namespace {

constexpr uint32_t kKeyValidate = 0x10;
constexpr uint32_t kKeyDown = 0x8;
constexpr uint32_t kKeyUp = 0x4;
constexpr const char* kSkippableVoice = "125338";  // state 7: any key skips the line
constexpr const char* kStreamVoice = "02E19A";     // state 8: the line waits for the end of the audio stream

}  // namespace

// `HasUnresolvedSceneReferences` (0x44b460), misnamed. Object +0x34 = pass count (-1: endless); command +0x10 =
// execution limit (0xFFFFFFFF: unlimited). True for an idle script (a waiting character's sway).
bool loopsForever(const formats::ScxObject* object) {
  if (object == nullptr) return false;
  if (object->loopCount == -1) return true;
  for (const formats::ScxCommand& step : object->steps) {
    const formats::ScxCommand* node = &step;
    for (;;) {
      if (node->limit == 0xFFFFFFFFu) return true;
      if (node->next < 0 || static_cast<size_t>(node->next) >= object->commands.size()) break;
      node = &object->commands[static_cast<size_t>(node->next)];
    }
  }
  return false;
}

// `index` is the record in `IAM\DIALOG`; the owner (`ResolvePersoSlotById` in the active slot's area) is the speaker.
// `g_nScenarioMode` = 3 is written by the caller (`ScenarioEngine::startDialogue`). The bottom message is cleared and
// the scene starts at entry 0.
Status Dialogue::load(int index) {
  ORIG_ADDR(0x00401800);  // LoadDialogFile
  if (!container_) {
    auto bytes = files_.read("IAM/DIALOG");
    if (!bytes.ok()) return Error{"LoadDialogFile: " + bytes.error()};
    auto parsed = formats::IamContainer::parse(std::move(bytes.value()));
    if (!parsed.ok()) return Error{"LoadDialogFile: " + parsed.error()};
    container_.emplace(std::move(parsed.value()));
  }
  if (index < 0 || static_cast<size_t>(index) >= container_->count()) return Error{"LoadDialogFile: dialogue " + std::to_string(index) + " out of IAM\\DIALOG"};
  auto record = container_->record(static_cast<size_t>(index));
  if (!record.ok()) return Error{"LoadDialogFile: " + record.error()};
  auto parsed = formats::parseDialog(record.value());
  if (!parsed.ok()) return Error{"LoadDialogFile: dialogue " + std::to_string(index) + ": " + parsed.error()};
  dialog_ = std::make_shared<formats::Dialog>(std::move(parsed.value()));
  const auto owner = slots_.resolvePersoSlot(dialog_->ownerTagId, slots_.slot(slots_.activeSlot).areaId);
  ownerSlot_ = owner.ok() ? owner.value() : -1;
  if (clearMessage) clearMessage();  // `DisplayTextMessage(&DAT_004e61dc)`, an empty string
  return start(ownerSlot_, 0);
}

// Character -1 is the controlled one (`GetControlledPersoIndex`: the class-1 perso resolved by the area's crowd). The
// player enters the Dead state, loses velocity, X rotation, move state and fall accumulators; the menu goes to state 1.
// Deviation: the original indexes the perso table with a controlled index still -1 (area without passers); an error here.
Status Dialogue::start(int characterSlot, int entryId) {
  ORIG_ADDR(0x0041b280);  // StartDialogueScene
  if (characterSlot == -1 && controlledPersoIndex) characterSlot = controlledPersoIndex();
  if (characterSlot < 0 || characterSlot >= PersoSystem::kCount) return Error{"StartDialogueScene: no dialogue character (owner not in the area, no controlled character)"};
  Perso* player = persos_.player();
  if (player == nullptr) return Error{"StartDialogueScene: no player"};
  startPersoDeathState(*player, updater_.host(), updater_.globals);
  player->rotX = 0;
  player->velocity = {0, 0, 0};
  player->moveState = 0;
  player->fallAccum = player->fallPeak = 0;
  updater_.md.positionInterpolating = 0;
  player->worldMatrix = orientationMatrix(player->rotX, player->yaw, player->rotZ);
  persos_.rootWorldRotation(persos_.activeSceneIndex);  // `ApplyToObjectChildren(racine)`
  characterIndex_ = characterSlot;
  entryId_ = entryId;
  updater_.globals.dialogueMenuState = 1;
  return std::nullopt;
}

// The player leaves the Dead state, the menu goes off, the camera returns to the player if `autocameraplayer` is set.
void Dialogue::finish() {
  ORIG_ADDR(0x0041b390);  // StopDialogueScene
  ORIG_ADDR(0x00401000);  // FreeDialogFile
  dialog_.reset();
  ownerSlot_ = -1;
  menu_.active = false;
  menu_.items.clear();
  lineHidden_ = false;
  if (Perso* player = persos_.player()) endPersoDeathState(*player, updater_.host(), updater_.globals);
  if (autoCameraPlayer) {
    CameraModeRequest& d = updater_.globals.cameraDescriptor;
    d.persoIndex = d.persoIndex2 = persos_.activeSceneIndex;
    d.transitionDuration = 0.0f;
    d.field10 = -1;
    d.mode = 0;
    updater_.host().setCameraMode(d);
  }
  characterIndex_ = -1;
  choices_.clear();
  line_.clear();
}

// `GetDialogEntryTextPtr` & co. (0x401070..0x401390): first entry with `id`, nullptr if none (the original then reads from address 0).
const formats::DialogEntry* Dialogue::entry(int id) const {
  if (!dialog_) return nullptr;
  for (const formats::DialogEntry& e : dialog_->entries) {
    if (e.id == static_cast<int16_t>(id)) return &e;
  }
  return nullptr;
}

// Also `RunDialogEntryScript` (a validated choice's script, no result). Choice visibility condition = script result, 1
// without script. Runs in a fresh context of the active scene slot, freed afterwards.
// Deviation: on an empty stack at the end of a condition the original reads past its stack; 0 here.
int32_t Dialogue::runScript(uint32_t offset, bool wantValue) {
  ORIG_ADDR(0x004012f0);  // ExecuteDialogCommand
  vm::TagContext* ctx = vm_.createContext(static_cast<uint8_t>(slots_.activeSlot), dialog_->scriptFrom(offset), 0);
  if (ctx == nullptr) {
    fail("Dialogue script: context pool is full");
    return 1;
  }
  ctx->cursor = 0;
  ctx->state = vm::kTagStateRunning;
  auto run = vm_.run(*ctx);
  if (!run.ok()) fail("Dialogue script: " + run.error());
  const int32_t value = wantValue && ctx->depth > 0 ? ctx->stack[ctx->depth - 1u] : 0;
  vm_.freeContext(ctx);
  return value;
}

namespace {
struct AimBinding {
  int index;
  int field;
};
// Binding of a dialogue camera's aim point: 0/1 player, 2/3 character, 6 player with the character as second field, else none.
AimBinding bindingFor(int type, int player, int character) {
  switch (type) {
    case 0:
    case 1: return {player, -1};
    case 2:
    case 3: return {character, -1};
    case 6: return {player, character};
    default: return {-1, -1};
  }
}
}  // namespace

// First shot: transition -1 (immediate); second shot, if any: 160 frames. Both: mode 0xC, then current camera flag 2
// set and flag 4 cleared. Id -1 does nothing. The copied state is assumed to convert like scene cameras.
void Dialogue::setupCamera(int first, int second, int playerSlot, int characterSlot) {
  ORIG_ADDR(0x004013b0);  // SetupDialogCamera
  tap("SetupDialogCamera", first, second, playerSlot, characterSlot);
  if (first == -1 || !dialog_) return;
  const auto find = [&](int id) -> const formats::DialogCamera* {
    for (const formats::DialogCamera& c : dialog_->cameras) {
      if (c.tag == static_cast<int16_t>(id)) return &c;
    }
    fail("SetupDialogCamera: camera " + std::to_string(id) + " missing from the dialogue");
    return nullptr;
  };
  const auto apply = [&](const formats::DialogCamera& cam, float transition) {
    CameraModeRequest& d = updater_.globals.cameraDescriptor;
    const AimBinding aim = bindingFor(cam.aimBindMode, playerSlot, characterSlot);
    const AimBinding pivot = bindingFor(cam.pivotBindMode, playerSlot, characterSlot);
    d.persoIndex = aim.index;
    d.field60 = aim.field;
    d.persoIndex2 = pivot.index;
    d.field94 = pivot.field;
    cameraState_ = cameraStateFromRecord(cam);
    d.state = &cameraState_;
    d.transitionDuration = transition;
    d.easing = 1;
    d.field10 = -1;
    d.mode = kCameraCustomState;
    updater_.host().setCameraMode(d);
    updater_.host().setCameraFlag(2, true);
    updater_.host().setCameraFlag(4, false);
  };
  const formats::DialogCamera* a = find(first);
  if (a == nullptr) return;
  apply(*a, -1.0f);
  if (second == -1) return;
  const formats::DialogCamera* b = find(second);
  if (b == nullptr) return;
  apply(*b, 160.0f);
}

// Character-state part. The previous voice stream stops. A ScriptControlled character is released from its script
// (`ResetSceneObjectFlags`), kept as pending if it loops forever (an idle script), and goes to state 0; then it enters
// SceneReinit until the stream ends (`ReinitCharacterSceneState`). Character -1 is the controlled one.
void Dialogue::startSpeechMorph(int characterSlot, const std::string& file) {
  ORIG_ADDR(0x0041afc0);  // StartPersoSpeechMorph
  if (characterSlot == -1 && controlledPersoIndex) characterSlot = controlledPersoIndex();  // `GetControlledPersoIndex`
  updater_.globals.speechStopped = true;  // `StopSecondaryAudioStream`
  if (stopSpeech) stopSpeech();
  if (characterSlot < 0 || characterSlot >= PersoSystem::kCount) return;
  Perso& c = persos_.at(characterSlot);
  if (c.state == PersoState::ScriptControlled) {
    const bool resumes = loopsForever(graph_.findObject(c.scriptObject, c.scriptArea));  // an idle (endless) script resumes after speech
    c.pendingScriptArea = resumes ? c.scriptArea : -1;
    c.pendingScriptObject = resumes ? c.scriptObject : -1;
    persos_.resetScript(characterSlot);
    c.state = PersoState::Idle;
  }
  speechStarted_ = startSpeech && startSpeech(characterSlot, file);
  updater_.globals.speechStopped = false;  // `StartSecondaryAudioStream`
  c.state = PersoState::SceneReinit;
}

// Nothing while the voice plays. Once it ends (or after 5 s of inactivity) it stops; a character with a pending script
// resumes it (object restarted, ScriptControlled), others return to state 0. `SetOtherScene(FindOtherSceneEntry(..))`
// is not ported.
void Dialogue::reinitCharacterSceneState(Perso& p) {
  ORIG_ADDR(0x00466a60);  // ReinitCharacterSceneState
  if (!updater_.globals.speechStopped) return;
  if (stopSpeech) stopSpeech();  // already stopped: `StopSecondaryAudioStream`
  if (p.pendingScriptObject != -1) {
    graph_.currentScene = static_cast<uint32_t>(p.pendingScriptArea);
    if (formats::Scx* scene = graph_.entryScene(graph_.findEntry(static_cast<uint32_t>(p.pendingScriptArea)))) {
      if (formats::ScxObject* object = graph_.findObject(p.pendingScriptObject, p.pendingScriptArea)) graph_.reinit(*scene, *object);
    }
    p.scriptArea = p.pendingScriptArea;
    p.scriptObject = p.pendingScriptObject;
    p.pendingScriptArea = p.pendingScriptObject = -1;
    p.state = PersoState::ScriptControlled;
    return;
  }
  p.state = PersoState::Idle;
}

// Shows a line (state 1 with text, or a validated choice): line cameras (+0x3C / +0x3E), text, voice (`GetDialogEntryData`:
// the morph file name; "125338" and "02E19A" change the wait state), then starts the voice. A voice that fails to start
// (never in this version) would lead to state 3.
void Dialogue::showLine(const formats::DialogEntry& e, bool textFirst) {
  tap("GetDialogEntryFields3C3E", entryId_);
  if (e.lineCameras[0] != -1) setupCamera(e.lineCameras[0], e.lineCameras[1], persos_.activeSceneIndex, characterIndex_);
  line_ = e.textRaw[0];
  if (!textFirst) tap("GetDialogEntryText", entryId_);  // on entry, the text was read before the camera shot
  layoutLine(line_);
  tap("GetDialogEntryData", entryId_);
  int state = 2;
  if (e.voice == kSkippableVoice) state = 7;
  if (e.voice == kStreamVoice) state = 8;
  updater_.globals.dialogueMenuState = state;
  speechStarted_ = false;
  if (!e.voice.empty()) startSpeechMorph(characterIndex_, e.voice + ".3dm");
  lineHidden_ = subtitles && !subtitles() && speechStarted_;  // the deviation: without a started voice the text stays shown
}

// Line layout (in `UpdateTextMenu`): one block, screen width - 0x40 wide and height x 0x40 / 480 high, at the bottom
// (subtractive background, white entry). Max scroll = how far the text overflows it (measured with the default font;
// the panel draws in font `D`).
void Dialogue::layoutLine(const std::string& text) {
  const auto [width, height] = screen();
  const int h = static_cast<int>((static_cast<uint32_t>(height) * 0x40) / 0x1e0);
  TextMenuItem item;
  item.selected = false;
  item.color = 0xFFFFFF;
  item.text = text;
  item.x = 0x20;
  item.y = 0;
  item.w = width - 0x40;
  item.h = h;
  menu_.items.assign(1, item);
  menu_.baseY = height - h;
  menu_.palette = kTextMenuPaletteLine;
  menu_.active = true;
  menu_.selectedItem = 0;
  menu_.lineHeight = measure(0x20, 0, width - 0x20, h, text) - h;
  menu_.displayState = 0;
}

// Choice cursor moves from `from` to `to` (state 4): old entry turns gray, new one white and selected.
void Dialogue::moveCursor(int from, int to) {
  if (from >= 0 && static_cast<size_t>(from) < menu_.items.size()) {
    menu_.items[static_cast<size_t>(from)].selected = false;
    menu_.items[static_cast<size_t>(from)].color = 0x808080;
  }
  if (to >= 0 && static_cast<size_t>(to) < menu_.items.size()) {
    menu_.items[static_cast<size_t>(to)].selected = true;
    menu_.items[static_cast<size_t>(to)].color = 0xFFFFFF;
  }
}

// Builds the choice list (state 1 without main text, and state 6): each of the four non-empty choices runs its
// visibility condition; a shown choice sets the menu camera shot (+0x38 / +0x3A). True if there is at least one choice.
bool Dialogue::buildChoices() {
  lineHidden_ = false;
  choices_.clear();
  menu_.palette = kTextMenuPaletteChoices;
  menu_.items.clear();
  const formats::DialogEntry* e = entry(entryId_);
  if (e == nullptr) {
    fail("UpdateTextMenu: entry " + std::to_string(entryId_) + " missing from the dialogue");
    return false;
  }
  const auto [width, height] = screen();
  int total = 0;  // height of the text blocks end to end
  for (int i = 0; i < 4; ++i) {
    tap("AdvanceDialogStringPtr", entryId_, i);
    if (e->textRaw[1 + i].empty()) continue;
    tap("ExecuteDialogCommand", entryId_, i);
    const int32_t shown = e->visibilityScript[i] != 0 ? runScript(e->visibilityScript[i], true) : 1;
    if (shown == 0) continue;
    tap("GetDialogEntryFields383A", entryId_);
    if (e->menuCameras[0] != -1) setupCamera(e->menuCameras[0], e->menuCameras[1], persos_.activeSceneIndex, characterIndex_);
    TextMenuItem item;  // first entry white and selected, others gray; block 0x60 high, 0x20 margin
    item.selected = choices_.empty();
    item.color = choices_.empty() ? 0xFFFFFF : 0x808080;
    item.text = e->textRaw[1 + i];
    item.x = 0x20;
    item.y = 0;
    item.w = width - 0x40;
    item.h = 0x60;
    total += measure(item.x, item.y, item.w + item.x, item.h + item.y, item.text);
    menu_.items.push_back(std::move(item));
    choices_.push_back({i, e->textRaw[1 + i]});
  }
  menu_.selectedItem = 0;
  menu_.baseY = height - total;
  cursor_ = 0;
  return !choices_.empty();
}

// The panel layout (long-line scroll, colors) fills `menu_`; the voice starts through `startSpeechMorph`.
void Dialogue::update(int phase, uint32_t keys) {
  ORIG_ADDR(0x0046a200);  // UpdateTextMenu
  int& state = updater_.globals.dialogueMenuState;
  switch (phase) {
    case 1: {
      const formats::DialogEntry* e = entry(entryId_);
      if (e == nullptr) {
        fail("UpdateTextMenu: entry " + std::to_string(entryId_) + " missing from the dialogue");
        state = 0;
        return;
      }
      tap("GetDialogEntryText", entryId_);
      if (e->textRaw[0].empty()) {  // no line: straight to the menu
        buildChoices();
        menu_.active = true;
        state = 4;
        return;
      }
      menu_.active = true;
      showLine(*e, true);
      return;
    }
    case 2:  // 2, 7 and 8. Deviation: a hidden line (Subtitles off) also advances at the end of its voice
      if ((keys & kKeyValidate) != 0 || (state == 7 && (keys & 0xfffffff3u) != 0) || ((state == 8 || lineHidden_) && updater_.globals.speechStopped)) {
        updater_.globals.speechStopped = true;  // `StopSecondaryAudioStream`
        if (stopSpeech) stopSpeech();
        state = 3;
      }
      // Long-line scroll (down / up keys) and panel arrows: 1 = up arrow, 2 = down arrow.
      if ((keys & kKeyDown) != 0 && menu_.selectedItem < menu_.lineHeight) ++menu_.selectedItem;
      if ((keys & kKeyUp) != 0 && 0 < menu_.selectedItem) --menu_.selectedItem;
      if (0 < menu_.lineHeight) menu_.displayState = menu_.selectedItem != 0 ? (menu_.selectedItem != menu_.lineHeight ? 2u : 0u) + 1u : 2u;
      return;
    case 3: {
      const formats::DialogEntry* e = entry(entryId_);
      if (e == nullptr) {
        fail("UpdateTextMenu: entry " + std::to_string(entryId_) + " missing from the dialogue");
        state = 0;
        return;
      }
      choices_.clear();
      lineHidden_ = false;
      menu_.displayState = 0;
      menu_.items.clear();
      tap("SkipDialogChoiceStrings", entryId_);
      if (e->textRaw[5].empty()) {  // no follow-up line: the menu
        state = 6;
        return;
      }
      line_ = e->textRaw[5];
      {  // follow-up line: a gray-blue block at the bottom, not measured
        const auto [width, height] = screen();
        const int h = static_cast<int>((static_cast<uint32_t>(height) * 0x40) / 0x1e0);
        menu_.selectedItem = 0;
        TextMenuItem item;
        item.color = 0x8080C0;
        item.text = line_;
        item.x = 0x20;
        item.w = width - 0x40;
        item.h = h;
        menu_.items.assign(1, item);
        menu_.baseY = height - h;
      }
      state = 5;
      return;
    }
    case 4: {
      if ((keys & kKeyDown) != 0 && cursor_ < static_cast<int>(choices_.size()) - 1) {
        ++cursor_;
        moveCursor(cursor_ - 1, cursor_);
      }
      if ((keys & kKeyUp) != 0 && 0 < cursor_) {
        --cursor_;
        moveCursor(cursor_ + 1, cursor_);
      }
      if ((keys & kKeyValidate) == 0) return;
      if (choices_.empty()) {
        fail("UpdateTextMenu: validation without a choice");
        return;
      }
      const int choice = choices_[static_cast<size_t>(cursor_)].index;
      const formats::DialogEntry* e = entry(entryId_);
      if (e == nullptr) {
        fail("UpdateTextMenu: entry " + std::to_string(entryId_) + " missing from the dialogue");
        return;
      }
      tap("RunDialogEntryScript", entryId_, choice);
      if (e->choiceScript[choice] != 0) runScript(e->choiceScript[choice], false);
      tap("GetDialogEntryValuePtr", entryId_, choice);
      const int next = e->nextEntryId[choice];
      if (next < 0) {
        menu_.active = false;
        tap("EndDialogue");
        if (endCommand) endCommand();
        else finish();
        state = 0;
        return;
      }
      entryId_ = next;
      tap("ResetDialogParam");
      const formats::DialogEntry* n = entry(entryId_);
      if (n == nullptr) {
        fail("UpdateTextMenu: entry " + std::to_string(entryId_) + " missing from the dialogue");
        state = 0;
        return;
      }
      choices_.clear();
      showLine(*n, false);
      return;
    }
    case 5:
      if ((keys & kKeyValidate) != 0) state = 6;
      return;
    case 6:
      if (buildChoices()) {
        state = 4;
        return;
      }
      menu_.active = false;
      state = 0;
      tap("EndDialogue");
      if (endCommand) endCommand();
      else finish();
      return;
    default:
      return;
  }
}

}  // namespace omikron::game

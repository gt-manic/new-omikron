#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/result.h"
#include "formats/animation.h"

namespace omikron::formats {

// `SCPTDATA\*.SCX`, read by `LoadSCXScene` (0x449750): a scripted scene (sounds, animation banks, scene objects and their command
// sequences, sprites, message names, edited cameras). The payload is fully decoded; in the block area after it, 3DP paths, 3DA banks
// and the camera are decoded too, WAV and sprite blocks are only located (offset and size).
// File pointers are indices; the original relocates them into addresses.

// Step (head of a command chain) or command, 0x18 bytes.
struct ScxCommand {
  uint32_t code = 0;        // +0x00 command code
  uint32_t paramCount = 0;  // +0x04
  uint32_t firstParam = 0;  // +0x08 index into `Scx::params`
  int32_t next = -1;        // +0x0C index into `ScxObject::commands`, -1: end of chain
  uint32_t limit = 0;       // +0x10 run limit (0xFFFFFFFF: unlimited)
  uint32_t counter = 0;     // +0x14 run count
};

// Scene object: persistent 0x64-byte sequence instance, in its state right after `LoadSCXScene`.
struct ScxObject {
  std::string name;               // +0x04, 0x14 bytes
  int16_t id = 0;                 // +0x1A unique in the file (`FindObjectById`)
  uint16_t layer = 0;             // +0x1C 0 after load (`ResetSceneObjectFlags`), 1 once the sequence is (re)initialized; 0 = inactive
  uint16_t flags = 0;             // +0x1E bits 0..3 = activity, cleared on load; bits 0x10 / 0x20 set on disk (doors), never read
  uint32_t currentStep = 0;       // +0x24
  int32_t loopCount = 1;          // +0x34 (-1: loops forever)
  uint32_t iteration = 0;         // +0x38
  float time = 0;                 // +0x58
  uint8_t active = 0;             // +0x5C bit 0: active member of a linked pair, bit 2: set by `ActivateSceneObjectById`
  uint8_t lock = 0;               // +0x5D linked pair run lock (1: this member plays, 0: it waits)
  uint8_t cameraKeys[4] = {};     // +0x5E camera editing keys, cleared by the loader
  bool hasLink = false;           // the file names a parent object
  std::string linkName;           // 0x15 bytes
  int32_t partner = -1;           // index of the linked object, -1 if none
  std::vector<ScxCommand> steps;
  std::vector<ScxCommand> commands;
  std::vector<std::string> nodeNames;    // table 1: 3D objects that commands refer to by index (0x15 bytes)
  std::vector<std::string> cameraNames;  // table 2: script cameras (always empty)
  // Runtime state, not from the file: node handle of each table 1 name, resolved once then kept (`GetScriptObjectHandleAt` /
  // `SetScriptObjectHandleAt`, table at instance+0x3C). Index in the object's scene node tree, -1 until resolved.
  std::vector<int32_t> nodeHandles;
};

struct ScxSound3d {  // 0x20
  std::string name;          // +0x00, 0x18
  uint32_t pathCount = 0;    // +0x1C, path count of the 3DP block
};
struct ScxAnim {  // 0x24
  std::string name;          // +0x00, 0x18
  uint32_t editorNumber = 0; // +0x20, unused by the engine
};
struct ScxWav {  // 0x1A
  std::string name;          // +0x00, 0x16
  uint16_t shortId = 0;      // +0x18 short sound id
};
struct ScxSprite {  // 0x24
  std::string name;          // +0x00, 0x17
  uint16_t type = 0;         // +0x20
};

// 3DP path key (0x20 bytes): time in frames, position, quaternion.
struct ScxKey {
  uint32_t time = 0;
  float position[3] = {};
  float rotation[4] = {};
};
// 3DP path (`Load3DSoundParameterFile`, 0x49fca0), traversed by `Script_MoveObjectOnPath` in `duration` game frames.
// `duration` is the time of the last key, which `GetPathDuration` returns; it is not the key count.
struct ScxPath {
  std::string name;  // 0x14 bytes
  uint32_t duration = 0;
  std::vector<ScxKey> keys;
};
using ScxPathFile = std::vector<ScxPath>;

// Embedded 3DA bank header (`ReadAnimationBank`, 0x46e880); the tracks are decoded by `parseAnimBank` into `Scx::animBanks`.
struct ScxAnimInfo {
  uint32_t frameCount = 0;  // +0x00, `GetAnimationFrameCount`
  uint32_t nodeCount = 0;   // +0x04, tracks of 0x28 bytes
};

// Block after the payload: prefix `{offset, size}` (`{offset, model size, texture size}` for a sprite), then data.
struct ScxBlock {
  enum class Kind : uint8_t { Path3dp, Anim3da, Wav, Sprite, Model, Camera } kind = Kind::Path3dp;
  uint32_t offset = 0;      // prefix position in the file (the loader ignores the prefix's own offset field, which matches it)
  uint32_t size = 0;        // main block size
  uint32_t extra = 0;       // sprites and models: texture stream size
  size_t dataOffset = 0;    // data position in the file
};

// SCX camera file (`CAM` block, `ParseCameraFile`, 0x49eef0): camera states, keys (a state at a time), takes (key sequences) and
// editings (take sequences, triggered by a one-byte key that `LinkCameraEditingToScript` stores in the target scene object).
// File ids are resolved to indices, to the first element with that id as in the original.
struct ScxCameraState {  // 0x34
  float position[3] = {};  // +0x10
  float target[3] = {};    // +0x1C
  float roll = 0;          // +0x28, degrees
  float fov = 0;           // +0x2C, degrees
};
struct ScxCameraKey {  // 0x1C
  uint32_t state = 0;  // index into `states`
  float time = 0;      // +0x08, frames
};
struct ScxCameraTake {  // 0x18
  std::vector<uint32_t> keys;  // indices into `keys`
};
struct ScxCameraEditing {  // 0x20
  uint8_t key = 0;             // +0x00
  uint32_t duration = 0;       // +0x18
  uint16_t objectId = 0;       // +0x1C scene object (`FindObjectById`) whose sequence plays this editing
  std::vector<uint32_t> takes; // indices into `takes`
};
struct ScxCameraFile {
  std::vector<ScxCameraState> states;
  std::vector<ScxCameraKey> keys;
  std::vector<ScxCameraTake> takes;
  std::vector<ScxCameraEditing> editings;
  // `FindCameraEditingByKey`: first editing with this key, or nullptr.
  const ScxCameraEditing* findEditing(uint8_t key) const;
};

struct Scx {
  std::vector<ScxObject> objects;
  std::vector<uint32_t> params;  // parameters of all commands
  std::vector<ScxSound3d> sounds3d;
  std::vector<ScxAnim> anims;
  std::vector<ScxWav> wavs;
  std::vector<ScxSprite> sprites;
  std::vector<std::string> models;        // 0xDEAD0005 (always empty)
  uint32_t nodeCount = 0;                 // 0xDEAD0006: count of 0x318-byte nodes (always 0)
  std::vector<std::string> messageNames;  // 0xDEAD0007 (32 bytes each)
  bool hasCamera = false;                 // 0xDEAD000A: the camera file is in the block area
  std::shared_ptr<const ScxCameraFile> camera;  // shared by scene copies (immutable), nullptr without a `CAM` block
  uint32_t payloadSize = 0;
  std::vector<ScxBlock> blocks;      // block area, in file order
  size_t blocksEnd = 0;              // end of the last block (the file size when complete)
  // One path file per `sounds3d` entry, shared by scene copies (immutable).
  std::shared_ptr<const std::vector<ScxPathFile>> pathFiles = std::make_shared<const std::vector<ScxPathFile>>();
  std::vector<ScxAnimInfo> animInfo;  // one per `anims` entry
  // Decoded banks, one per `anims` entry, shared by scene copies (immutable).
  std::vector<std::shared_ptr<const AnimBank>> animBanks;
  uint32_t skippedDwords = 0;             // unknown-tag dwords skipped one by one (editor junk after sprites)

  // `FindSceneObjectByName` (0x44b1b0): first object with this name, or nullptr.
  const ScxObject* findByName(const std::string& name) const;
  // `FindObjectById` (0x44cd10): first object with this id, or nullptr.
  const ScxObject* findById(int16_t id) const;
};

Result<Scx> parseScx(std::span<const uint8_t> file);

}  // namespace omikron::formats

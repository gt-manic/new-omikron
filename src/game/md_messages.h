#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "formats/animation.h"
#include "game/character_host.h"
#include "game/perso.h"
#include "game/player_controller.h"

namespace omikron::game {

// Move messages (`MD*`, `I2DM*`, `RST*`): the `g_aMdMessageTable` table (0x4cb168, 66 entries of 12 bytes: 8-byte name +
// handler address) and the handlers. A `.CTL` move carrying a message queues it (`QueueScriptCommand`); `UpdateAllCharacters`
// runs the player's queue.

// The 66 messages in table order (the index is the one trace files record).
enum class Md : int {
  Sneak0, Head00, Head01, Action, GetObj, LetObj, PutSnk, NoTake, Shoot0, CamAdv, CamSht, CamFgt, SlidIn, SlidOu, Jump0A, Jump0B, Jump01,
  Rg, Rd, Ar, Av, Co, Ra, Dt, Dg, Dd, Up, Do, Lup, Ldo, Gun, Rdp, Rdm,
  I2dmU, I2dmD, I2dmL, I2dmR, I2dm0, I2dm1, I2dm2, I2dm3, I2dm4, I2dm5, I2dm6, I2dm7, I2dm8, I2dm9,
  Tr, Jp, Jump02, Jump03, Raise0, HeadAlt, Head02, DiveEnd, Sw2Sd, Stand, RstAvnt, RstNage, Run, Walk, StopR, StopW, AdjStp, Rot000, DiveBeg,
  Count
};
inline constexpr int kMdCount = static_cast<int>(Md::Count);

struct MdMessageEntry {
  const char* name;       // `szName`, 8 significant bytes
  uint32_t handlerAddr;   // handler address in `Runtime.exe`
  const char* handler;    // original name
};
// `MDHEAD01` appears twice (entries 2 and 52); `QueueScriptCommand` takes the first.
const std::array<MdMessageEntry, kMdCount>& mdMessageTable();

// Globals only the handlers read or write.
struct MdState {
  int positionInterpolating = 0;                       // `g_nPersoPositionInterpolating` @ 0x006a52cc: 1 during a scripted jump impulse
  formats::Vec3 jumpStart = {0, 0, 0};                 // `g_flJumpStartX/Y/Z` @ 0x0053ae40
  formats::Vec3 jumpVel = {0, 0, 0};                   // `g_flJumpVelX/Y/Z` @ 0x0053ae50
  uint32_t interpFrameCount = 0;                       // `g_dwPersoInterpFrameCount` @ 0x0053ae4c
  float walkJumpDistance = 98.42519f;                  // @ 0x00910348 (2.5 m), `InitializeSaveDefaults` value
  float runJumpDistance = 137.79527f;                  // @ 0x0091034c (3.5 m)
  float softLandingHeight = 59.05512f;                 // @ 0x00910350 (1.5 m)
  int runTimer = 0, walkTimer = 0;                     // `g_nRunControlTimer` @ 0x0053b07c, `g_nWalkControlTimer` @ 0x0053b080
  int idleAnimation = 0;                               // @ 0x0053ae60: last idle animation started (0x2b or 0x2c)
  int idleCount = 0;                                   // @ 0x0053af68
  int putHeightClass = 0;                              // `g_nPutHeightClass` @ 0x0053ae5c
  int nearestRecord = 0;                               // @ 0x0053af6c: object record targeted by the last `MDACTION` / `MDADJSTP`
  int nearestObjectId = 0;                             // `g_nNearestSceneObjectId` @ 0x006a50b0
  int scaleMovement = 0;                               // `g_nPersoScaleMovement` @ 0x0053ae1c
  // `_DAT_006a5380`: `ScaleVectorXZ` factor on player animation motion while `scaleMovement` is set.
  float moveScale = 0;
  float nearestScratch = 0;                            // @ 0x0053b078: `FindNearestSceneObject` scratch (set to -1 by `MDPUTSNK`)
  bool mouseLook = true;                               // `g_nMouseLookFlag` @ 0x004cb164
  bool shootAnimUpdate = false;                        // `g_bShootAnimUpdateFlag`: shoot animation update request
};

struct MdContext {
  PersoSystem& persos;
  CharacterHost& host;
  CharacterGlobals& globals;
  PlayerController& controller;
  MdState& state;
};

// Runs the handler of message `id` on `perso` (`handler(Perso *)`).
void runMdHandler(Md id, MdContext& ctx, Perso& perso);

// The player's handler queue (`g_nScriptCommandCount`, `DAT_006a50c0`).
class MdQueue {
 public:
  static constexpr int kMax = 10;
  // Message `name` of a move of `persoAtIndex` (`GetPersoByIndex(pOwner)`): queued only for the player, if the queue is not
  // full, the name is neither empty nor "none" and is in the table (8 bytes). A name missing from the table is recorded
  // ("Message %s not found..."). True if a handler was queued.
  bool queue(const Perso* persoAtIndex, const Perso* player, const std::string& name);
  // Table index of the first message with this name (-1: none).
  static int find(const std::string& name);
  const std::vector<Md>& pending() const { return pending_; }
  void clear() { pending_.clear(); }
  const std::vector<std::string>& notFound() const { return notFound_; }

 private:
  std::vector<Md> pending_;
  std::vector<std::string> notFound_;
};

}  // namespace omikron::game

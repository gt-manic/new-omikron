#include "game/md_messages.h"

#include <cstring>

#include "core/orig_addr.h"
#include "game/perso_moves.h"

namespace omikron::game {

using formats::Vec3;

// `g_aMdMessageTable` as read from `Runtime.exe` (golden: tests/data/md_table_golden.tsv).
const std::array<MdMessageEntry, kMdCount>& mdMessageTable() {
  static const std::array<MdMessageEntry, kMdCount> table = {{
    {"MDSNEAK0", 0x0046adf0, "ExecuteSneakModeCommand"},
    {"MDHEAD00", 0x0046ae70, "ExecuteMdHead00Command"},
    {"MDHEAD01", 0x0046aea0, "ExecuteMdHead01Command"},
    {"MDACTION", 0x0046aec0, "ExecuteMdActionCommand"},
    {"MDGETOBJ", 0x0046b380, "ExecuteMdGetObjectCommand"},
    {"MDLETOBJ", 0x0046b460, "ExecuteMdLetObjectCommand"},
    {"MDPUTSNK", 0x0046b4b0, "ExecuteMdPutSinkCommand"},
    {"MDNOTAKE", 0x0046b530, "StartPersoPutAnimation"},
    {"MDSHOOT0", 0x0046b610, "ExecuteMdShoot0Command"},
    {"MDCAMADV", 0x0046b7c0, "ExecuteMdCamAdvCommand"},
    {"MDCAMSHT", 0x0046b7d0, "ExecuteMdCamShtCommand"},
    {"MDCAMFGT", 0x0046b7e0, "ExecuteMdCamFgtCommand"},
    {"MDSLIDIN", 0x0046b7f0, "EnterSliderInterfaceMode"},
    {"MDSLIDOU", 0x0046b890, "ExitSliderInterfaceMode"},
    {"MDJUMP0A", 0x0046bb50, "ExecuteMdJump0ACommand"},
    {"MDJUMP0B", 0x0046bc50, "ExecuteMdJump0BCommand"},
    {"MDJUMP01", 0x0046bd50, "ExecuteMdJump01Command"},
    {"MDRG", 0x0046b630, "ExecuteMdRgCommand"},
    {"MDRD", 0x0046b640, "ExecuteMdRdCommand"},
    {"MDAR", 0x0046b650, "ExecuteMdArCommand"},
    {"MDAV", 0x0046b660, "ExecuteMdAvCommand"},
    {"MDCO", 0x0046b670, "ExecuteMdCoCommand"},
    {"MDRA", 0x0046b680, "ExecuteMdRaCommand"},
    {"MDDT", 0x0046b690, "ExecuteMdDtCommand"},
    {"MDDG", 0x0046b6a0, "ExecuteMdDgCommand"},
    {"MDDD", 0x0046b6b0, "ExecuteMdDdCommand"},
    {"MDUP", 0x0046b6c0, "ExecuteMdUpCommand"},
    {"MDDO", 0x0046b6d0, "ExecuteMdDoCommand"},
    {"MDLUP", 0x0046b6e0, "ExecuteMdLupCommand"},
    {"MDLDO", 0x0046b6f0, "ExecuteMdLdoCommand"},
    {"MDGUN", 0x0046b740, "SpawnAttachedScenarioObject"},
    {"MDRDP", 0x0046b7a0, "ExecuteMdRdpCommand"},
    {"MDRDM", 0x0046b7b0, "ExecuteMdRdmCommand"},
    {"I2DMU", 0x0042b950, "ExecuteI2dMenuUpCommand"},
    {"I2DMD", 0x0042b960, "ExecuteI2dMenuDownCommand"},
    {"I2DML", 0x0042b970, "ExecuteI2dMenuLeftCommand"},
    {"I2DMR", 0x0042b980, "ExecuteI2dMenuRightCommand"},
    {"I2DM0", 0x0042b990, "ExecuteI2dMenuKey0Command"},
    {"I2DM1", 0x0042b9a0, "ExecuteI2dMenuKey1Command"},
    {"I2DM2", 0x0042b9b0, "ExecuteI2dMenuKey2Command"},
    {"I2DM3", 0x0042b9c0, "ExecuteI2dMenuKey3Command"},
    {"I2DM4", 0x0042b9d0, "ExecuteI2dMenuKey4Command"},
    {"I2DM5", 0x0042b9e0, "ExecuteI2dMenuKey5Command"},
    {"I2DM6", 0x0042b9f0, "ExecuteI2dMenuKey6Command"},
    {"I2DM7", 0x0042ba00, "ExecuteI2dMenuKey7Command"},
    {"I2DM8", 0x0042ba10, "ExecuteI2dMenuKey8Command"},
    {"I2DM9", 0x0042ba20, "ExecuteI2dMenuKey9Command"},
    {"MDTR", 0x0046b700, "ExecuteMdTrCommand"},
    {"MDJP", 0x0046b710, "ExecuteMdJpCommand"},
    {"MDJUMP02", 0x0046bd90, "ExecuteMdJump02Command"},
    {"MDJUMP03", 0x0046be40, "ExecuteMdJump03Command"},
    {"MDRAISE0", 0x0046bed0, "ExecuteMdRaise0Command"},
    {"MDHEAD01", 0x0046b720, "ExecuteMdHeadAltCommand"},
    {"MDHEAD02", 0x0046b730, "ExecuteMdHead02Command"},
    {"MDDIVEND", 0x0046bef0, "ExecuteMdDiveEndCommand"},
    {"MDSW2SD", 0x0046bf20, "ExecuteMdSw2SdCommand"},
    {"MDSTAND", 0x0046bf90, "UpdatePersoIdleAnimation"},
    {"RSTAVNT", 0x0046c120, "ExecuteRstAvntCommand"},
    {"RSTNAGE", 0x0046c150, "ExecuteRstNageCommand"},
    {"MDRUN", 0x0046c0c0, "ExecuteMdRunCommand"},
    {"MDWALK", 0x0046c050, "ExecuteMdWalkCommand"},
    {"MDSTOPR", 0x0046c0e0, "ExecuteMdStopRun"},
    {"MDSTOPW", 0x0046c070, "ExecuteMdStopWalk"},
    {"MDADJSTP", 0x0046b2d0, "ExecuteMdAdjustStepCommand"},
    {"MDROT000", 0x0046c170, "ExecuteMdRot000Command"},
    {"MDDIVBEG", 0x0046c180, "ExecuteMdDiveBeginCommand"},
  }};
  return table;
}

// The name is compared to "none" on 5 bytes (so exactly "none"), then to the table on 8 bytes; the queue is capped at 10
// BEFORE the lookup.
int MdQueue::find(const std::string& name) {
  const std::string key = name.substr(0, 8);
  const auto& table = mdMessageTable();
  for (int i = 0; i < kMdCount; ++i) {
    if (key == table[static_cast<size_t>(i)].name) return i;
  }
  return -1;
}

bool MdQueue::queue(const Perso* persoAtIndex, const Perso* player, const std::string& name) {
  ORIG_ADDR(0x0045d0e0);  // QueueScriptCommand
  if (name.empty() || name == "none") return false;
  if (static_cast<int>(pending_.size()) >= kMax) return false;
  if (persoAtIndex == nullptr || persoAtIndex != player) return false;
  const int id = find(name);
  if (id < 0) {
    notFound_.push_back(name);  // "Message %s not found in table" (OutputDebugStringA)
    return false;
  }
  pending_.push_back(static_cast<Md>(id));
  return true;
}

namespace {

// Scripted jump start (`MDJUMP0A`: `distance` = 2.5 m; `MDJUMP0B`: 3.5 m). `N` is word +0x0C of the current move
// (`GetPersoControlFrameCount`: 14 for every jump move of `H1Avnt.CTL` and `F1Avnt.CTL`); the blend duration of the next
// transition node becomes `N / 2`. Horizontal speed per frame = distance in the character frame / `N`; the initial vertical
// speed cancels gravity over `N / 2` frames.
void jumpStart(MdContext& c, Perso& p, float distance) {
  MdState& s = c.state;
  s.positionInterpolating = 1;
  s.jumpStart = p.position;
  uint32_t frames = 0;
  if (p.control) {
    frames = p.control->move(p.control->clip()).combat;
    p.control->setInterpolationFrames(static_cast<uint16_t>(frames >> 1));
  }
  s.interpFrameCount = frames;
  const Vec3 v = transform({0.0f, 0.0f, -distance}, p.worldMatrix);
  const float n = static_cast<float>(frames);
  s.jumpVel[0] = v[0] / n;
  s.jumpVel[1] = static_cast<float>(-(static_cast<double>(p.gravity) * static_cast<double>(static_cast<float>(frames >> 1)) * static_cast<double>(0.033333335f)));
  s.jumpVel[2] = v[2] / n;
}

void dialogueKey(MdContext& c, uint32_t bit) { c.globals.dialogueInputOverride |= bit; }

// Camera block of `MDLETOBJ` and `MDPUTSNK`: from mode 1 (object in hand), back to the "keep" mode (0x10).
void releaseObjectCamera(MdContext& c) {
  if (c.host.cameraMode() == 1) {
    CameraModeRequest& d = c.globals.cameraDescriptor;
    d.transitionDuration = 30.0f;
    d.easing = 1;
    d.mode = 0x10;
    c.host.setCameraMode(d);
  }
}

}  // namespace

// The 66 handlers: each original `Execute…Command` is a `case`; addresses and names are in `mdMessageTable()`.
void runMdHandler(Md id, MdContext& c, Perso& p) {
  MdState& s = c.state;
  switch (id) {
    case Md::Sneak0:  // 0x0046adf0 ExecuteSneakModeCommand: inventory and Sneak screen
      c.host.sneakMode(p);
      break;
    case Md::Head00:  // 0x0046ae70 ExecuteMdHead00Command
      if (s.mouseLook) {
        int dx, dy;
        c.host.mouseDeltas(dx, dy);  // GetMouseDeltas(0, 0): flush
        s.mouseLook = false;
      }
      p.headLook = 1;
      break;
    case Md::Head01:  // 0x0046aea0 ExecuteMdHead01Command
      s.mouseLook = true;
      p.headLook = 0;
      break;
    case Md::Action:  // 0x0046aec0 ExecuteMdActionCommand
      switch (p.state) {
        case PersoState::ScriptControlled:
        case PersoState::KnockedDown:
          break;
        case PersoState::Falling:
          c.host.climbLedge(p);
          break;
        case PersoState::Swimming:
          c.host.scenarioActive4();
          break;
        default: {
          s.scaleMovement = 0;
          // Nearest scene object branch (aim, walk to it or, holding an object already, start gesture 0x2D): it takes the
          // action whenever an object is within 59.055 units and the player is not shooting. `g_nNearestSceneObjectId` keeps
          // the object found even when too far.
          int index = -1;
          float distance = -1.0f;
          c.host.findNearestSceneObject(p, index, distance, s.nearestScratch, s.nearestObjectId);
          if (index != -1 && p.state != PersoState::Shooting) {
            s.nearestObjectId = index;
            if (distance <= 59.05512f) {
              s.putHeightClass = -1;
              if (p.objectRecord >= 0) {
                configureBankMove(p, 0x2d);
                break;
              }
              const int result = c.host.moveTowardSceneObject(p, index, 0);
              if (result == 0) {
                s.putHeightClass = -1;
                break;
              }
              s.nearestRecord = index;
              s.putHeightClass = result != 2 ? 0 : 3;
              break;
            }
          }
          if (!c.host.actionNearby(p)) tryStartPersoMove(c.persos, c.host, c.globals, p);  // 0x00467950 TryStartPersoMove
          break;
        }
      }
      break;
    case Md::GetObj: {  // 0x0046b380 ExecuteMdGetObjectCommand
      c.host.attachObjectRecord(p, s.nearestRecord);
      CameraModeRequest& d = c.globals.cameraDescriptor;
      d.persoIndex = c.persos.indexOf(p);
      d.persoIndex2 = d.persoIndex;
      d.transitionDuration = 30.0f;
      d.easing = 1;
      d.field10 = -1;
      d.mode = 1;
      c.host.setCameraMode(d);
      c.host.showObjectDescription(s.nearestRecord);
      break;
    }
    case Md::LetObj:  // 0x0046b460 ExecuteMdLetObjectCommand
      releaseObjectCamera(c);
      c.host.detachObjectRecord(p, 0);
      break;
    case Md::PutSnk:  // 0x0046b4b0 ExecuteMdPutSinkCommand
      releaseObjectCamera(c);
      if (c.host.putSink(p)) {
        s.nearestScratch = -1.0f;
      } else {
        c.host.detachObjectRecord(p, 0);
        c.host.displayTextMessage(0);
      }
      break;
    case Md::NoTake:  // 0x0046b530 StartPersoPutAnimation
      if (p.state != PersoState::Shooting) {
        switch (s.putHeightClass) {
          case 0: configureBankMove(p, 0x8c); break;
          case 1: configureBankMove(p, 6); break;
          case 2: configureBankMove(p, 7); break;
          case 3: configureBankMove(p, 9); break;
          default:
            // The original's default case: `ConfigurePersoBankMove(slot, perso)` passes the Perso itself as the table (its word +4
            // is null: no start move). The action queue is reset, then the call fails.
            if (p.control) p.control->startTable(-1);
            break;
        }
      }
      break;
    case Md::Shoot0:  // 0x0046b610 ExecuteMdShoot0Command
      if (p.state == PersoState::Shooting) s.shootAnimUpdate = true;
      break;
    case Md::CamAdv: p.cameraCategory = 0; break;  // 0x0046b7c0
    case Md::CamSht: p.cameraCategory = 1; break;  // 0x0046b7d0
    case Md::CamFgt: p.cameraCategory = 2; break;  // 0x0046b7e0
    case Md::SlidIn:  // 0x0046b7f0 EnterSliderInterfaceMode
      if (p.state != PersoState::GotoMovement) {
        c.host.showError("bad mode getting in slider !");
        break;
      }
      if (!c.host.prepareSlider(p)) break;
      p.state = PersoState::CameraFollow;
      c.host.openSliderScreen(p);
      break;
    case Md::SlidOu:  // 0x0046b890 ExitSliderInterfaceMode
      if (p.state != PersoState::PathMove) {
        c.host.showError("bad mode getting out of the slider !");
        break;
      }
      p.state = PersoState::Active;
      c.host.exitSlider(p);
      break;
    case Md::Jump0A: jumpStart(c, p, s.walkJumpDistance); break;  // 0x0046bb50 ExecuteMdJump0ACommand
    case Md::Jump0B: jumpStart(c, p, s.runJumpDistance); break;   // 0x0046bc50 ExecuteMdJump0BCommand
    case Md::Jump01:  // 0x0046bd50 ExecuteMdJump01Command: applies the speed (vertical part per second)
      p.velocity = {s.jumpVel[0], s.jumpVel[1] * 30.0f, s.jumpVel[2]};
      break;
    case Md::Rg: c.controller.rotateByMouse(-50, 0, c.globals.dt, c.globals.gameplaySuspended); break;  // 0x0046b630
    case Md::Rd: c.controller.rotateByMouse(50, 0, c.globals.dt, c.globals.gameplaySuspended); break;   // 0x0046b640
    case Md::Ar: c.controller.viewPitchInput(0, c.globals.dt); break;                                   // 0x0046b650
    case Md::Av: c.controller.viewPitchInput(1, c.globals.dt); break;                                   // 0x0046b660
    case Md::Co: c.controller.flags |= PlayerController::kRun; break;                                   // 0x0046b670
    case Md::Ra:
    case Md::Dt:
    case Md::Rdp:
    case Md::Rdm:
      break;  // 0x0046b680, 0x0046b690, 0x0046b7a0, 0x0046b7b0: a bare `ret`
    case Md::Dg: c.controller.strafeInput(0); break;  // 0x0046b6a0
    case Md::Dd: c.controller.strafeInput(1); break;  // 0x0046b6b0
    case Md::Up: c.controller.flags &= ~(PlayerController::kSlow | PlayerController::kNoBob); break;  // 0x0046b6c0
    case Md::Do: c.controller.flags = (c.controller.flags & ~PlayerController::kNoBob) | PlayerController::kSlow; break;  // 0x0046b6d0
    case Md::Lup: c.controller.rotateByMouse(0, -25, c.globals.dt, c.globals.gameplaySuspended); break;  // 0x0046b6e0
    case Md::Ldo: c.controller.rotateByMouse(0, 25, c.globals.dt, c.globals.gameplaySuspended); break;   // 0x0046b6f0
    case Md::Gun: c.host.spawnAttachedObject(p); break;  // 0x0046b740 SpawnAttachedScenarioObject
    case Md::I2dmU: dialogueKey(c, 0x4); break;     // 0x0042b950
    case Md::I2dmD: dialogueKey(c, 0x8); break;     // 0x0042b960
    case Md::I2dmL: dialogueKey(c, 0x1); break;     // 0x0042b970
    case Md::I2dmR: dialogueKey(c, 0x2); break;     // 0x0042b980
    case Md::I2dm0: dialogueKey(c, 0x10); break;    // 0x0042b990
    case Md::I2dm1: dialogueKey(c, 0x20); break;    // 0x0042b9a0
    case Md::I2dm2: dialogueKey(c, 0x40); break;    // 0x0042b9b0
    case Md::I2dm3: dialogueKey(c, 0x80); break;    // 0x0042b9c0
    case Md::I2dm4: dialogueKey(c, 0x100); break;   // 0x0042b9d0
    case Md::I2dm5: dialogueKey(c, 0x200); break;   // 0x0042b9e0
    case Md::I2dm6: dialogueKey(c, 0x400); break;   // 0x0042b9f0
    case Md::I2dm7: dialogueKey(c, 0x800); break;   // 0x0042ba00
    case Md::I2dm8: dialogueKey(c, 0x1000); break;  // 0x0042ba10
    case Md::I2dm9: dialogueKey(c, 0x2000); break;  // 0x0042ba20
    case Md::Tr: c.controller.flags |= PlayerController::kNoBob; break;  // 0x0046b700
    case Md::Jp:  // 0x0046b710 ExecuteMdJpCommand
      s.positionInterpolating = 0;
      c.controller.startJump();
      break;
    case Md::Jump02:  // 0x0046bd90 ExecuteMdJump02Command: only the blend duration; the preceding fall loop is unused (result never read)
      if (p.control) p.control->setInterpolationFrames(static_cast<uint16_t>(s.interpFrameCount >> 1));
      break;
    case Md::Jump03: {  // 0x0046be40 ExecuteMdJump03Command: jump landing
      s.positionInterpolating = 0;
      const float fall = p.capsuleTop - p.boundMax;
      if (fall < 196.85039f) {
        if (fall < 118.11024f) {
          if (fall < s.softLandingHeight) {
            p.moveState = 2;
            break;
          }
          p.moveState = 1;
        } else {
          p.moveState = 3;
        }
      } else {
        p.moveState = 4;
      }
      applyBankMoveFromAnimation(p, 2);
      startCameraMode(c.persos, c.host, c.globals, p, 0x12, 1);
      break;
    }
    case Md::Raise0: startCameraMode(c.persos, c.host, c.globals, p, 0, 0); break;  // 0x0046bed0
    case Md::HeadAlt: c.controller.setTargetMode(true); break;   // 0x0046b720 (unreachable duplicate of MDHEAD01)
    case Md::Head02: c.controller.setTargetMode(false); break;   // 0x0046b730
    case Md::DiveEnd:  // 0x0046bef0 ExecuteMdDiveEndCommand
      p.state = PersoState::Swimming;
      c.host.addZoneToScene(0x16);
      break;
    case Md::Sw2Sd:  // 0x0046bf20 ExecuteMdSw2SdCommand
      p.state = PersoState::Active;
      if (c.host.cameraMode() != 0) {
        CameraModeRequest& d = c.globals.cameraDescriptor;
        d.persoIndex = c.persos.activeSceneIndex;
        d.persoIndex2 = c.persos.activeSceneIndex;
        d.transitionDuration = 50.0f;
        d.easing = 1;
        d.field10 = -1;
        d.mode = 0;
        c.host.setCameraMode(d);
      }
      break;
    case Md::Stand:  // 0x0046bf90 UpdatePersoIdleAnimation: standing still (over 10 idle loops) alternates animations 0x2b and 0x2c
      if (p.control && (p.control->flags & CharacterControl::kDisabled) == 0 && p.state == PersoState::Active) {
        s.idleCount = static_cast<int>(p.control->repeatCount());
        if (10 < s.idleCount) {
          if (s.idleAnimation == 0x2b) {
            configureBankMove(p, 0x2c);
            s.idleAnimation = 0x2c;
            s.runTimer = 0;
            s.walkTimer = 0;
            break;
          }
          configureBankMove(p, 0x2b);
          s.idleAnimation = 0x2b;
        }
      }
      s.runTimer = 0;
      s.walkTimer = 0;
      break;
    case Md::RstAvnt: {  // 0x0046c120 ExecuteRstAvntCommand: ApplyInputBindings(0) then resets the player control slot
      p.state = PersoState::Active;
      p.rotX = 0.0f;
      c.host.applyDefaultInputBindings();
      if (Perso* player = c.persos.player(); player != nullptr && player->control) player->control->resetControlSlot();
      break;
    }
    case Md::RstNage:  // 0x0046c150 ExecuteRstNageCommand
      p.state = PersoState::Swimming;
      p.rotX = 0.0f;
      break;
    case Md::Run:  // 0x0046c0c0 ExecuteMdRunCommand: repeat count of the current move
      s.runTimer = p.control ? static_cast<int>(p.control->repeatCount()) : 0;
      break;
    case Md::Walk:  // 0x0046c050 ExecuteMdWalkCommand
      s.walkTimer = p.control ? static_cast<int>(p.control->repeatCount()) : 0;
      break;
    case Md::StopR:  // 0x0046c0e0 ExecuteMdStopRun
      if (0x1e < s.runTimer) configureBankMove(p, 0xa4);
      s.runTimer = 0;
      break;
    case Md::StopW:  // 0x0046c070 ExecuteMdStopWalk
      if (0x1e < s.runTimer && s.walkTimer < 3) configureBankMove(p, 0xa6);
      s.runTimer = 0;
      s.walkTimer = 0;
      break;
    case Md::AdjStp: {  // 0x0046b2d0 ExecuteMdAdjustStepCommand
      // Adjustment step toward the nearest scene object (sent only by `F1Avnt.CTL` and `H1Avnt.CTL`): the `MDACTION` branch
      // with a 47.244095 threshold (not 59.055), mode 1 of `MoveCharacterTowardTarget`, nothing while holding an object, and a
      // failure leaves `g_nPutHeightClass` at 0 (`MDACTION` sets it to -1).
      int index = -1;
      float distance = -1.0f;
      c.host.findNearestSceneObject(p, index, distance, s.nearestScratch, s.nearestObjectId);
      if (index == -1 || p.state == PersoState::Shooting) break;
      s.nearestObjectId = index;
      if (!(distance <= 47.244095f)) break;
      s.putHeightClass = -1;
      if (p.objectRecord >= 0) break;
      const int result = c.host.moveTowardSceneObject(p, index, 1) & 0xFF;
      s.putHeightClass = result;
      if (result != 0) {
        s.nearestRecord = index;
        s.putHeightClass = result != 2 ? 0 : 3;
      }
      s.scaleMovement = 0;
      break;
    }
    case Md::Rot000: p.flags |= 1; break;          // 0x0046c170 ExecuteMdRot000Command
    case Md::DiveBeg: p.flags |= 2; break;         // 0x0046c180 ExecuteMdDiveBeginCommand
    case Md::Count: break;
  }
}

}  // namespace omikron::game

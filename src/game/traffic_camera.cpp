#include <algorithm>
#include <cmath>
#include <limits>

#include "core/orig_addr.h"
#include "formats/animation.h"
#include "game/animation_math.h"
#include "game/collision_math.h"
#include "game/passers.h"
#include "game/perso_moves.h"

namespace omikron::game {

// Camera states of traffic objects: the slider (`g_pCameraObject`), traffic object 0, which the player calls from the Sneak
// screen and rides.

#define PROBE(addr) \
  do {            \
    if (probe) probe(addr); \
  } while (0)

namespace {

float f(double v) { return static_cast<float>(v); }

constexpr float kFloatMax = 3.4028235e+38f;
constexpr double kDegrees = 0.017453292519943295;

float norm3(const formats::Vec3& v) { return f(std::sqrt(static_cast<double>(v[2]) * v[2] + static_cast<double>(v[1]) * v[1] + static_cast<double>(v[0]) * v[0])); }

// Point of segment `[start, start + seg]` closest to `base`: returns its distance and stores it in `out`, or -1 (`out`
// untouched) if a per-axis gap exceeds 3900 or the distance is not below `limit` (-1: no limit).
float closestPointOnSegment(const formats::Vec3& base, const formats::Vec3& start, const formats::Vec3& seg, float limit, formats::Vec3& out) {
  ORIG_ADDR(0x00452a80);  // ComputeClosestPointOnSegment
  const float dx = f(static_cast<double>(start[0]) - base[0]);
  const float dy = f(static_cast<double>(start[1]) - base[1]);
  const float dz = f(static_cast<double>(start[2]) - base[2]);
  if (!(std::fabs(dx) <= 3900.0f && std::fabs(dy) <= 3900.0f && std::fabs(dz) <= 3900.0f)) return -1.0f;
  const double dot = static_cast<double>(dx) * seg[0] + static_cast<double>(dy) * seg[1] + static_cast<double>(dz) * seg[2];
  const double lengthSquared = static_cast<double>(seg[2]) * seg[2] + static_cast<double>(seg[1]) * seg[1] + static_cast<double>(seg[0]) * seg[0];
  const float t = f(-(dot / lengthSquared));
  if (t < 0.0f || 1.0f <= t) {
    float best = norm3({dx, dy, dz});
    formats::Vec3 offset = {dx, dy, dz};
    const formats::Vec3 end = {f(static_cast<double>(dx) + seg[0]), f(static_cast<double>(dy) + seg[1]), f(static_cast<double>(dz) + seg[2])};
    const float endDistance = norm3(end);
    if (endDistance < best) {
      best = endDistance;
      offset = end;
    }
    if (best < limit || limit == -1.0f) {
      out = {f(static_cast<double>(base[0]) + offset[0]), f(static_cast<double>(base[1]) + offset[1]), f(static_cast<double>(base[2]) + offset[2])};
      return best;
    }
  } else {
    const formats::Vec3 offset = {f(static_cast<double>(f(static_cast<double>(seg[0]) * t + start[0])) - base[0]), f(static_cast<double>(f(static_cast<double>(seg[1]) * t + start[1])) - base[1]),
                                  f(static_cast<double>(f(static_cast<double>(seg[2]) * t + start[2])) - base[2])};
    const float distance = norm3(offset);
    if (distance < limit || limit == -1.0f) {
      out = {f(static_cast<double>(base[0]) + offset[0]), f(static_cast<double>(base[1]) + offset[1]), f(static_cast<double>(base[2]) + offset[2])};
      return distance;
    }
  }
  return -1.0f;
}

}  // namespace

// --- The camera object ----------------------------------------------------------------------------------------------------------------

const PasserSystem::TrafficObject* PasserSystem::cameraObject() const {
  if (cameraObject_ == kSavedCamera) return saved_ ? &saved_->traffic : nullptr;
  if (cameraObject_ >= 0 && cameraObject_ < kTrafficCount) return &traffic_[static_cast<size_t>(cameraObject_)];
  return nullptr;
}

PasserSystem::TrafficObject* PasserSystem::cameraTraffic() { return const_cast<TrafficObject*>(std::as_const(*this).cameraObject()); }

const PasserSystem::Slot* PasserSystem::cameraSlot() const {
  if (cameraObject_ == kSavedCamera) return saved_ ? &saved_->slot : nullptr;
  const TrafficObject* t = cameraObject();
  if (!t || t->slot < 0 || static_cast<size_t>(t->slot) >= slots_.size()) return nullptr;
  return &slots_[static_cast<size_t>(t->slot)];
}

PasserSystem::Slot* PasserSystem::cameraSlotMutable() { return const_cast<Slot*>(std::as_const(*this).cameraSlot()); }

// `GetInstanceState` (0x438410) / `SetInstanceState` (0x438420): word +0x08 of the traffic object.
int PasserSystem::cameraState() const {
  const TrafficObject* t = cameraObject();
  return t ? t->state : 0;
}

void PasserSystem::setCameraState(int state) {
  if (TrafficObject* t = cameraTraffic()) t->state = state;
}

// `MarkInstanceCameraFollow` (0x438200) / `SetSceneObjectInstanceActive` (0x438260): slot bits 0x200 and 0x4 (+0xB4).
void PasserSystem::markCameraFollow(bool on) {
  if (Slot* s = cameraSlotMutable()) s->flags = on ? (s->flags | CameraMarked) : (s->flags & ~static_cast<uint32_t>(CameraMarked));
}

void PasserSystem::setInstanceActive(bool on) {
  if (Slot* s = cameraSlotMutable()) s->flags = on ? (s->flags | InstanceActive) : (s->flags & ~static_cast<uint32_t>(InstanceActive));
}

// The two models are fields +0x04 and +0x08 of the slider bank (`g_pSlideControlBank`, filled by `LoadPerso3DObject`:
// `g_pSlideControlBankObject1` / `g_pSlideControlBankObject2`). An instance carrying object 2 takes object 1 and loses its LOD
// chain (instance+0x20 = 0); otherwise it takes object 2 back with the bank's chain (`g_abSlideControlBankLodChain`, +0x14).
void PasserSystem::toggleCameraTarget() {
  ORIG_ADDR(0x004521e0);  // MarkObjectAsCameraTarget
  if (Slot* s = cameraSlotMutable()) s->cameraModel = !s->cameraModel;
}

// Objects without flag 1 or 8 do nothing. States 0, 2 and 6 end with `UpdateTrafficMovement` and copying the instance position
// into the collision entry; the others return earlier. In states 1 to 7 the follow countdown (`_DAT_00536c28`) stays at 90:
// the object pushes back the end of camera follow every frame. The meaning of states 3 to 5 is less certain.
void PasserSystem::updateTrafficObject(int index) {
  ORIG_ADDR(0x00456530);  // UpdateTrafficObject
  PROBE(0x00456530);
  TrafficObject& t = traffic_[static_cast<size_t>(index)];
  if (t.slot < 0) return;
  Slot& s = slots_[static_cast<size_t>(t.slot)];
  if ((s.flags & (Contact | Active)) == 0) return;
  const bool isCamera = cameraObject_ == index;
  Perso* player = host().player();
  const auto delta = [&] {  // distance from the object's path to the reference point (`_DAT_008f5e74`)
    return norm3({f(static_cast<double>(s.position[0]) - reference_[0]), f(static_cast<double>(s.position[1]) - reference_[1]), f(static_cast<double>(s.position[2]) - reference_[2])});
  };
  const auto followCamera = [&] {  // the camera follows the object (mode 8) without transition
    if (host().cameraMode() == 8) return;
    CameraModeRequest& d = desc();
    d.persoIndex = d.persoIndex2 = kObjectRef + index;
    d.transitionDuration = 0.0f;
    d.easing = 1;
    d.field10 = -1;
    d.mode = 8;
    host().setCameraMode(d);
  };
  switch (t.state) {
    case Parked: {
      cameraTimer_ = f(static_cast<double>(cameraTimer_) - dt_);
      cameraFollowTimer_ = 90.0f;
      if (0.0f < cameraTimer_) return;
      t.state = Free;
      s.flags &= ~static_cast<uint32_t>(InstanceActive);
      if (!isCamera) return;
      s.flags &= ~static_cast<uint32_t>(CameraMarked);
      cameraObject_ = -1;
      return;
    }
    case Called: {
      cameraFollowTimer_ = 90.0f;
      followCamera();
      if (delta() < 117.0f || (s.flags & Arrived)) {
        if (!(s.flags & Backward)) {
          // Arrived: the slider waits 600 frames, the camera returns to the player, fade in, the player vanishes (inside the slider).
          t.state = Parked;
          s.flags &= ~static_cast<uint32_t>(Arrived);
          cameraTimer_ = 600.0f;
          s.flags |= InstanceActive;
          const int active = host().activeSceneIndex();
          if (active != -1) {
            const int mode = host().cameraMode();
            if (mode != 0 && mode != 0x11) {
              CameraModeRequest& d = desc();
              d.transitionDuration = 60.0f;
              d.easing = 1;
              d.field10 = -1;
              d.persoIndex = d.persoIndex2 = active;
              d.mode = 0;
              host().setCameraMode(d);
              host().setScreenFadeMode(0);
              host().setPlayerVisible(false);
            }
          }
        } else {
          s.flags |= Arrived;
        }
      }
      break;
    }
    case DoorOpen:
      cameraFollowTimer_ = 90.0f;
      cameraFollow_ = cameraObject_;
      return;
    case Boarded:
    case Seated:
      cameraFollowTimer_ = 90.0f;
      return;
    case Driving: {
      cameraFollowTimer_ = 90.0f;
      s.flags &= ~static_cast<uint32_t>(InstanceActive);
      if (delta() < 117.0f || (s.flags & Arrived)) {
        if (!(s.flags & Backward)) {
          // At the destination: the player is seated in the slider (states 4 then 5), the camera changes area (mode 10).
          s.flags &= ~static_cast<uint32_t>(Arrived);
          t.state = Boarded;
          if (player) {
            attachCameraToObject(*player);
            host().movePlayerWithCollision();
          }
          CameraModeRequest& d = desc();
          d.transitionDuration = host().cameraMode() != 8 ? 0.0f : 60.0f;
          d.persoIndex = host().switchSceneArea(areaTransitionId, nullptr);
          d.persoIndex2 = kObjectRef + index;
          d.easing = 1;
          d.field10 = -1;
          d.mode = 10;
          host().setCameraMode(d);
          break;
        }
        s.flags |= Arrived;
      }
      followCamera();
      break;
    }
    case Leaving: {
      cameraFollowTimer_ = 90.0f;
      if (!(s.flags & CameraMarked)) {
        t.state = Free;
        s.flags &= ~static_cast<uint32_t>(InstanceActive);
        cameraObject_ = -1;
      } else {
        s.flags |= InstanceActive;
        if (player) {
          const float dx = f(static_cast<double>(player->position[0]) - s.visual[0]);
          const float dz = f(static_cast<double>(player->position[2]) - s.visual[2]);
          if (f(std::sqrt(static_cast<double>(dz) * dz + static_cast<double>(dx) * dx)) > 300.0f) {
            const float sine = f(std::sin(static_cast<double>(player->yaw) * kDegrees));
            const float cosine = f(std::cos(static_cast<double>(player->yaw) * kDegrees));
            if (sine * dx + -dz * cosine > 0.0f) {
              // The player walked away with their back to the slider: hidden, put back where `InitCameraFollow` took them.
              s.visual = followPosition;
              s.flags &= ~static_cast<uint32_t>(CameraMarked | InstanceActive);
              cameraTimer_ = 0.0f;
              t.state = Free;
              s.localPosition = followPosition;
              cameraObject_ = -1;
            }
          }
        }
      }
      setEntryPosition(s);
      return;
    }
    default:
      break;
  }
  updateTrafficMovement(index);
  setEntryPosition(s);
  if (trafficSound) trafficSound(traffic_[static_cast<size_t>(index)], s, index);  // `UpdateTrafficMotorSound`
}

// Camera-object copy in `ReleasePasserControlScene` (0x4541e0) / `FreePersoControl` (0x4548c0). If a camera object exists when
// traffic is freed, the object and its slot are copied to `g_CameraSceneNode` / `DAT_00537748` and `g_pCameraObject` points to
// the copy; its instance is attached to the active scene and registered in the collision table (id `kInstanceBase + kSlotCount`).
void PasserSystem::saveCameraObject() {
  if (cameraObject_ < 0 || cameraObject_ == kSavedCamera) return;
  const TrafficObject& t = traffic_[static_cast<size_t>(cameraObject_)];
  if (t.slot < 0 || static_cast<size_t>(t.slot) >= slots_.size()) {
    cameraObject_ = -1;
    return;
  }
  saved_.emplace();
  saved_->traffic = t;
  saved_->traffic.slot = -1;
  saved_->slot = slots_[static_cast<size_t>(t.slot)];
  if (saved_->slot.skin) {
    saved_->skin = *saved_->slot.skin;
    saved_->slot.skin = &saved_->skin;
  }
  saved_->slot.collisionIndex = collisions_.addDynamic(kInstanceBase + kSlotCount);
  saved_->slot.hostArea = host().activeSceneArea();  // `AttachObjectInstance(g_pActiveScene, &DAT_00537798)`
  saved_->slot.attachSeq = ++attachCounter_;
  cameraObject_ = kSavedCamera;
}

// Object-0 branch of `CreatePasserObject` (0x4544b0) when the camera object exists. Object and slot are restored from the static
// copy (the slot's list link is kept); the slot keeps only the taken and camera-followed (0x200) flags; `BuildPathObjects` then
// places it on a path of the new area. Model: object 2 of the slider bank with its chain (`InitObjectInstance` acts, the copy
// having been detached and emptied), then, unless camera-followed (`TEST AH,0x2` / `JNZ` at 0x4545fd), the
// `MarkObjectAsCameraTarget` toggle: object 1 without chain.
int PasserSystem::restoreCameraObject(int index, int slotIndex) {
  if (!saved_) {
    cameraObject_ = -1;
    return index;
  }
  Slot& s = slots_[static_cast<size_t>(slotIndex)];
  const int listNode = s.listNode;
  TrafficObject& t = traffic_[static_cast<size_t>(index)];
  t = saved_->traffic;
  collisions_.remove(kInstanceBase + kSlotCount);
  cameraObject_ = index;
  s = saved_->slot;
  s.listNode = listNode;
  s.skin = &slide_.front();
  s.object = 2;
  s.hostArea = kCrowdScene;  // `AttachObjectInstance(g_pPersoControlSceneHandle, …)`
  s.attachSeq = ++attachCounter_;
  s.collisionIndex = collisions_.addDynamic(kInstanceBase + slotIndex);
  t.slot = slotIndex;
  s.kind = 2;
  s.owner = index;
  const bool marked = (s.flags & CameraMarked) != 0;
  s.flags = InUse | (marked ? CameraMarked : 0u);
  s.cameraModel = !marked;
  saved_.reset();
  return index;
}

// --- Area transitions -----------------------------------------------------------------------------------------------------------------

// Without a camera object, the crowd scene must be the active one. Without loaded traffic, the player is placed there (the slider
// that brought them vanishes). Otherwise the slider (object 0, active) is put on the slider-path point nearest the target
// (`PlaceSliderOnPathNode`): it drives to the player (state 2) or, already carrying them, to the new destination (state 6, only
// from state 4).
bool PasserSystem::performSceneAreaTransition(const Vec3& target) {
  ORIG_ADDR(0x00452570);  // CallSliderToPosition
  PROBE(0x00452570);
  if (cameraObject_ == -1 && !host().pathSceneActive()) return false;
  Perso* player = host().player();
  if (!trafficBuilt_) {
    if (cameraObject_ == -1) return false;
    cameraObject_ = -1;
    if (!player) return false;
    const int active = host().activeSceneIndex();
    if (active != -1) {
      const int mode = host().cameraMode();
      if (mode != 0 && mode != 0x11) {
        CameraModeRequest& d = desc();
        d.transitionDuration = 0.0f;
        d.field10 = -1;
        d.persoIndex = d.persoIndex2 = active;
        d.mode = 0;
        host().setCameraMode(d);
        host().setScreenFadeMode(0);
        host().setPlayerVisible(false);
      }
    }
    host().showPlayerModel();
    const Vec3 old = player->position;
    const float y = f(static_cast<double>(target[1]) - player->boundMax);
    player->saved = {target[0], y, target[2]};
    player->clamp = kFloatMax;
    player->position = {target[0], y, target[2]};
    host().offsetPlayerNode({f(static_cast<double>(target[0]) - old[0]), f(static_cast<double>(y) - old[1]), f(static_cast<double>(target[2]) - old[2])});
    player->rotX = 0.0f;
    player->velocity = {0, 0, 0};
    player->moveState = 0;
    player->fallAccum = 0.0f;
    player->fallPeak = 0.0f;
    host().resetPositionInterpolation();
    player->worldMatrix = orientationMatrix(player->rotX, player->yaw, player->rotZ);
    host().movePlayerWithCollision();
    player->state = PersoState::Active;
    player->prevState = PersoState::Active;
    player->needsUpdate = 1;
    host().setPlayerNodeMatrix(player->worldMatrix);
    return true;
  }
  if (const TrafficObject* camera = cameraObject(); camera && camera->state != Boarded) return false;
  if (!player || !file_) return false;
  formats::OptFile& opt = *file_;
  target_ = target;
  float best = -1.0f;
  int bestNode = -1;
  int bestPoint = 0;
  for (size_t n = opt.slidersBegin; n < opt.nodes.size(); ++n) {
    const formats::OptNode& node = opt.nodes[n];
    Vec3 start = node.position;
    float limit = best;
    float nodeBest = -1.0f;
    for (int j = 0; j < static_cast<int8_t>(node.pointCount); ++j) {
      const Vec3& seg = opt.points[static_cast<size_t>(node.firstPoint + j)].vector;
      const float d = closestPointOnSegment(target_, start, seg, limit, reference_);
      if (d != -1.0f) {
        limit = d;
        nodeBest = d;
        bestPoint = j;
      }
      start = {f(static_cast<double>(start[0]) + seg[0]), f(static_cast<double>(start[1]) + seg[1]), f(static_cast<double>(start[2]) + seg[2])};
    }
    if (nodeBest != -1.0f) {
      bestNode = static_cast<int>(n);
      best = nodeBest;
    }
  }
  if (best == -1.0f) return false;
  formats::OptNode& node = opt.nodes[static_cast<size_t>(bestNode)];
  if (node.laneCount == 0) node.laneCount = 1;
  pathCounter = (pathCounter + 1) & 0x7FFFFFFFu;  // this function's lane draw is unused, but the counter advances
  int object = cameraObject_;
  if (object == -1) {
    for (int i = 0; i < kTrafficCount; ++i) {
      const TrafficObject& t = traffic_[static_cast<size_t>(i)];
      if (t.isSlider == 1 && t.slot >= 0 && (slots_[static_cast<size_t>(t.slot)].flags & Active)) {
        object = i;
        break;
      }
    }
    if (object == -1) return false;
  } else if (object == kSavedCamera) {
    return false;  // the camera object was not given back to this area's traffic
  }
  placeCameraObject(object, bestNode, bestPoint);
  if (cameraObject_ == -1) {
    cameraObject_ = object;
    traffic_[static_cast<size_t>(object)].state = Called;
  } else {
    traffic_[static_cast<size_t>(cameraObject_)].state = Driving;
  }
  slots_[static_cast<size_t>(traffic_[static_cast<size_t>(cameraObject_)].slot)].speed = 256.0f;
  host().setScreenFadeMode(1);
  host().setPlayerVisible(true);
  return true;
}

// `areaId` -1: the player's position; otherwise `SwitchSceneArea` loads the area and gives its position. The screen state
// (+8 = 3) and the failure message (text 0x2A) belong to the UI, not ported.
bool PasserSystem::startSceneAreaTransition(int areaId) {
  ORIG_ADDR(0x0049d350);  // StartSliderCall
  Vec3 position = {};
  if (areaId == -1) {
    Perso* player = host().player();
    if (!player) return false;
    position = player->position;
  } else if (host().switchSceneArea(areaId, &position) < 0) {
    return false;
  }
  return performSceneAreaTransition(position);
}

// Puts the slider at the start of path `nodeIndex` (the first point of target `point`). If another traffic car is within both
// radii on that path (its own or its lane's): if it has not passed the point, the slider TAKES ITS SLOT (the two objects swap
// slots, models and collision entries); otherwise it gets behind it. With no car in range, the slider leaves its segment list
// for the head of the path's list, on a lane drawn with `g_dwPathObjectCounter`. Not ported: render instance blocks (copied,
// reset with their models) and slot word +0xBC (zeroed, no reader found).
void PasserSystem::placeCameraObject(int objectIndex, int nodeIndex, int point) {
  ORIG_ADDR(0x00452cc0);  // PlaceSliderOnPathNode
  PROBE(0x00452cc0);
  formats::OptFile& opt = *file_;
  TrafficObject& camera = traffic_[static_cast<size_t>(objectIndex)];
  Slot& cs = slots_[static_cast<size_t>(camera.slot)];
  const formats::OptNode& target = opt.nodes[static_cast<size_t>(nodeIndex)];
  const Vec3 first = opt.points[static_cast<size_t>(target.firstPoint)].vector;
  const float horizontal = f(std::sqrt(static_cast<double>(first[2]) * first[2] + static_cast<double>(first[0]) * first[0]));
  const float ux = f(static_cast<double>(first[0]) / horizontal);
  const float uz = f(static_cast<double>(first[2]) / horizontal);
  Vec3 spot = target.position;
  bool shifted = false;
  int found = kTrafficCount;
  for (int i = 0; i < kTrafficCount; ++i) {
    if (i == objectIndex) continue;
    const TrafficObject& other = traffic_[static_cast<size_t>(i)];
    if (other.slot < 0) continue;
    const Slot& os = slots_[static_cast<size_t>(other.slot)];
    const float distance = norm3({f(static_cast<double>(os.visual[0]) - spot[0]), f(static_cast<double>(os.visual[1]) - spot[1]), f(static_cast<double>(os.visual[2]) - spot[2])});
    if (distance <= f(static_cast<double>(cs.radius) + os.radius)) {
      const int laneNode = os.lane >= 0 && static_cast<size_t>(os.lane) < opt.lanes.size() ? opt.lanes[static_cast<size_t>(os.lane)].node : -1;
      if (os.node == nodeIndex || laneNode == nodeIndex) {
        if (os.pointIndex <= point) {
          found = i;
          break;
        }
        if (laneNode == nodeIndex) {
          shifted = true;
          spot[0] = f(static_cast<double>(spot[0]) - static_cast<double>(os.radius) * ux);
          spot[2] = f(static_cast<double>(spot[2]) - static_cast<double>(os.radius) * uz);
        }
      }
    }
  }
  if (found != kTrafficCount) {
    // Swap: the slider takes the car's slot and vice versa; models follow their object.
    TrafficObject& other = traffic_[static_cast<size_t>(found)];
    const int slotA = camera.slot;
    const int slotB = other.slot;
    Slot& a = slots_[static_cast<size_t>(slotA)];
    Slot& b = slots_[static_cast<size_t>(slotB)];
    camera.slot = slotB;
    other.slot = slotA;
    std::swap(a.skin, b.skin);
    std::swap(a.object, b.object);
    std::swap(a.cameraModel, b.cameraModel);
    a.owner = found;
    b.owner = objectIndex;
    collisions_.remove(kInstanceBase + slotA);
    collisions_.remove(kInstanceBase + slotB);
    a.collisionIndex = collisions_.addDynamic(kInstanceBase + slotA);
    b.collisionIndex = collisions_.addDynamic(kInstanceBase + slotB);
    b.localPosition = {b.visual[0], f(static_cast<double>(b.visual[1]) - 30.75), b.visual[2]};
    return;
  }
  // No car in range: the slider leaves its segment list for the head of the path's list.
  const int k = cs.pointIndex;
  if (cs.node >= 0) {  // Deviation: a never-placed slot is in no list; the original would read a null pointer
    int* source;
    if (!(cs.flags & Backward)) {
      const formats::OptNode& current = opt.nodes[static_cast<size_t>(cs.node)];
      source = k == 1 ? &nodeHeads_[static_cast<size_t>(cs.node)] : &pointHeads_[static_cast<size_t>(current.firstPoint + k - 2)];
    } else {
      source = &laneHeads_[static_cast<size_t>(cs.lane)];
      updateBankRefCounts(cs.lane, k, -1);
    }
    removeFromList(*source, cs.listNode);
  }
  cs.flags &= ~static_cast<uint32_t>(Backward | Active);
  formats::OptNode& node = opt.nodes[static_cast<size_t>(nodeIndex)];
  cs.node = nodeIndex;
  if (node.laneCount == 0) node.laneCount = 1;
  cs.width = 0.0f;
  pathCounter = (pathCounter + 1) & 0x7FFFFFFFu;
  cs.speed = 256.0f;
  cs.lane = node.laneBase + static_cast<int>(pathCounter % static_cast<uint32_t>(static_cast<int8_t>(node.laneCount)));
  const float length = norm3(first);
  const Vec3 direction = {f(static_cast<double>(first[0]) / length), f(static_cast<double>(first[1]) / length), f(static_cast<double>(first[2]) / length)};
  const Vec3 start = node.position;
  cs.visual[1] = start[1];
  cs.position = start;
  cs.visual[0] = f(static_cast<double>(start[0]) - static_cast<double>(direction[0]) * 39.0);
  cs.visual[2] = f(static_cast<double>(start[2]) - static_cast<double>(direction[2]) * 39.0);
  cs.direction = direction;
  cs.from = start;
  cs.pointIndex = 1;
  pushFront(nodeHeads_[static_cast<size_t>(nodeIndex)], cs.listNode);
  cs.remaining = f(static_cast<double>(length) * 256.0);
  cs.flags |= Active;
  cs.matrix = buildOrientationMatrix(first[0], 0.0f, first[2], 0.0f);
  if (shifted) {
    cs.visual[0] = spot[0];
    cs.visual[2] = spot[2];
  }
  cs.localPosition = {cs.visual[0], f(static_cast<double>(cs.visual[1]) - 30.75), cs.visual[2]};
}

// --- The player in the slider ---------------------------------------------------------------------------------------------------------

// `g_pCameraAnimationBank` = `ANIMS\slf_113.3da` (name at 0x4c3590), `g_pPersoAnimationBank` = `ANIMS\slf_112.3da` (0x4c357c),
// loaded by `Initialize3DEngine` (0x41fa00). Here loaded on first use.
const formats::AnimBank* PasserSystem::cameraAnimationBank() {
  if (!cameraBankTried_) {
    cameraBankTried_ = true;
    if (auto bytes = files_.read("ANIMS/slf_113.3da"); bytes.ok()) {
      if (auto parsed = formats::parse3da(bytes.value()); parsed.ok()) cameraBank_ = std::move(parsed.value());
    }
  }
  return cameraBank_ ? &*cameraBank_ : nullptr;
}

const formats::AnimBank* PasserSystem::persoAnimationBank() {
  if (!persoBankTried_) {
    persoBankTried_ = true;
    if (auto bytes = files_.read("ANIMS/slf_112.3da"); bytes.ok()) {
      if (auto parsed = formats::parse3da(bytes.value()); parsed.ok()) persoBank_ = std::move(parsed.value());
    }
  }
  return persoBank_ ? &*persoBank_ : nullptr;
}

namespace {

// Start position (key 0) of the first track with position keys.
bool firstKeyPosition(const formats::AnimBank& bank, formats::Vec3& out) {
  ORIG_ADDR(0x00471100);  // GetTrackKeyPosition
  for (const formats::AnimTrack& track : bank.tracks) {
    if (!track.positionKeys.empty()) {
      out = track.positionKeys.front();
      return true;
    }
  }
  return false;
}

}  // namespace

// Places the player in the slider: the slider position plus the offset between the start position of the track of table 0x3D
// of the player's graph and that of the camera bank, rotated by the slider matrix (and 33.15 lower). State and previous state
// become PathMove, table 0x3D starts. The camera object goes to state 5, view distance 0, its instance to the slider.
void PasserSystem::attachCameraToObject(Perso& p) {
  ORIG_ADDR(0x00468fa0);  // SeatPlayerInSlider
  PROBE(0x00468fa0);
  host().showPlayerModel();
  TrafficObject* camera = cameraTraffic();
  Slot* cs = cameraSlotMutable();
  if (!camera || !cs) {
    cameraFail("AttachCameraToObject: no camera object");
    return;
  }
  camera->state = Boarded;
  cs->width = 0.0f;  // `SetObjectViewDistance(objet, 0)`
  cs->localPosition = cs->visual;
  camera->state = Seated;
  formats::Vec3 key = {0, 0, 0};
  formats::Vec3 reference = {0, 0, 0};
  const formats::CtlTable* table = p.ctl ? p.ctl->findTable(0x3d) : nullptr;
  if (table) {
    const formats::CtlRef start = p.ctl->startMove(static_cast<int>(table - p.ctl->tables.data()));
    if (start.valid()) {
      const formats::CtlMove& move = p.ctl->move(start);
      if (move.bank >= 0 && static_cast<size_t>(move.bank) < p.ctl->banks.size()) firstKeyPosition(p.ctl->banks[static_cast<size_t>(move.bank)], key);
    }
  } else {
    cameraFail("AttachCameraToObject: player graph has no table 0x3D");
  }
  if (const formats::AnimBank* bank = cameraAnimationBank()) firstKeyPosition(*bank, reference);
  const Vec3 offset = collision::transformVector({f(static_cast<double>(key[0]) - reference[0]), f(static_cast<double>(key[1]) - reference[1]), f(static_cast<double>(key[2]) - reference[2])}, cs->matrix);
  const Vec3 position = {f(static_cast<double>(cs->visual[0]) + offset[0]), f((static_cast<double>(cs->visual[1]) - 33.149605) + offset[1]), f(static_cast<double>(cs->visual[2]) + offset[2])};
  p.clamp = kFloatMax;
  const Vec3 move = {f(static_cast<double>(position[0]) - p.position[0]), f(static_cast<double>(position[1]) - p.position[1]), f(static_cast<double>(position[2]) - p.position[2])};
  p.saved = position;
  p.position = position;
  host().offsetPlayerNode(move);
  host().setPlayerNodeMatrix(cs->matrix);
  p.prevState = PersoState::PathMove;
  p.state = PersoState::PathMove;
  if (table) configureBankMove(p, 0x3d);
}

const PasserSystem::Slot* PasserSystem::slotOfObjectRef(int ref) const {
  if (ref < kObjectRef || ref >= kObjectRef + kTrafficCount) return nullptr;
  const TrafficObject& t = traffic_[static_cast<size_t>(ref - kObjectRef)];
  if (t.slot < 0 || static_cast<size_t>(t.slot) >= slots_.size()) return nullptr;
  return &slots_[static_cast<size_t>(t.slot)];
}

bool PasserSystem::objectPosition(int ref, Vec3& out) const {
  const Slot* s = slotOfObjectRef(ref);
  if (s == nullptr) return false;
  out = s->visual;
  return true;
}

bool PasserSystem::objectDirection(int ref, Vec3& out) const {
  const Slot* s = slotOfObjectRef(ref);
  if (s == nullptr) return false;
  out = s->direction;
  return true;
}

// Slider branch. When the slider waits (`InstanceActive` bit) and the player is in front of it (positive dot product with its
// matrix's first axis) within 157.48, the player boards: slider state 3 (the state-7 camera follow is lifted), the player is
// placed where table 0x3C of their graph starts (relative to bank `slf_112`) and goes GotoMovement, table 0x3C starts, the
// camera turns to the slider (mode 9). Returns true when the player boards. Neighbor branches (nearest scene object,
// character to talk to) belong to the host.
bool PasserSystem::boardSlider(Perso& p) {
  ORIG_ADDR(0x0046aec0);  // ExecuteMdActionCommand
  PROBE(0x0046aec0);
  TrafficObject* camera = cameraTraffic();
  Slot* cs = cameraSlotMutable();
  if (!camera || !cs || p.state == PersoState::Shooting || !(cs->flags & InstanceActive)) return false;
  const Vec3 pos = cs->visual;
  const Vec3 d = {f(static_cast<double>(pos[0]) - p.position[0]), f((static_cast<double>(pos[1]) - -33.149605) - p.position[1]), f(static_cast<double>(pos[2]) - p.position[2])};
  const Vec3 axis = collision::transformVector({1.0f, 0.0f, 0.0f}, cs->matrix);
  if (!(0.0f <= f(static_cast<double>(d[2]) * axis[2] + static_cast<double>(d[1]) * axis[1] + static_cast<double>(d[0]) * axis[0]) && norm3(d) < 157.48032f)) return false;
  if (camera->state == Leaving) cs->flags &= ~static_cast<uint32_t>(CameraMarked);
  camera->state = DoorOpen;
  formats::Vec3 key = {0, 0, 0};
  formats::Vec3 reference = {0, 0, 0};
  const formats::CtlTable* table = p.ctl ? p.ctl->findTable(0x3c) : nullptr;
  if (table) {
    const formats::CtlRef start = p.ctl->startMove(static_cast<int>(table - p.ctl->tables.data()));
    if (start.valid()) {
      const formats::CtlMove& move = p.ctl->move(start);
      if (move.bank >= 0 && static_cast<size_t>(move.bank) < p.ctl->banks.size()) firstKeyPosition(p.ctl->banks[static_cast<size_t>(move.bank)], key);
    }
  } else {
    cameraFail("ExecuteMdActionCommand: player graph has no table 0x3C");
  }
  if (const formats::AnimBank* bank = persoAnimationBank()) firstKeyPosition(*bank, reference);
  const Vec3 offset = collision::transformVector({f(static_cast<double>(key[0]) - reference[0]), f(static_cast<double>(key[1]) - reference[1]), f(static_cast<double>(key[2]) - reference[2])}, cs->matrix);
  const Vec3 position = {f(static_cast<double>(pos[0]) + offset[0]), f((static_cast<double>(pos[1]) - 33.149605) + offset[1]), f(static_cast<double>(pos[2]) + offset[2])};
  const Vec3 move = {f(static_cast<double>(position[0]) - p.position[0]), f(static_cast<double>(position[1]) - p.position[1]), f(static_cast<double>(position[2]) - p.position[2])};
  p.position = position;
  p.saved = position;
  p.clamp = kFloatMax;
  host().offsetPlayerNode(move);
  host().setPlayerNodeMatrix(cs->matrix);
  toggleCameraTarget();
  p.state = PersoState::GotoMovement;
  if (table) configureBankMove(p, 0x3c);
  CameraModeRequest& desc = this->desc();
  desc.transitionDuration = 60.0f;
  desc.easing = 1;
  desc.field10 = -1;
  desc.persoIndex = desc.persoIndex2 = kObjectRef + std::max(cameraObject_, 0);
  desc.mode = 9;
  host().setCameraMode(desc);
  return true;
}

// Camera-object part of the GotoMovement and PathMove cases of `UpdateObjectAnimation` (0x45c680). `g_pPersoAnimationBank`
// (`slf_112`) and `g_pCameraAnimationBank` (`slf_113`) animate the slider itself (its door), read at the player's anim time.
void PasserSystem::animateCameraObject(bool seated, float time) {
  Slot* s = cameraSlotMutable();
  if (!s) return;
  const formats::AnimBank* bank = seated ? cameraAnimationBank() : persoAnimationBank();
  s->animation = bank;
  s->animationTime = time;
  const Vec3 motion = animationMotion(*s, 0.0f, time);
  s->localPosition = {f(static_cast<double>(s->visual[0]) + motion[0]), f((static_cast<double>(s->visual[1]) - 33.149605) + motion[1]), f(static_cast<double>(s->visual[2]) + motion[2])};
}

// The slider I2D screen (`SetGlobalI2DBitmapSlot(7)`) and the player state belong to the message handler.
bool PasserSystem::enterSlider() {
  ORIG_ADDR(0x0046b7f0);  // EnterSliderInterfaceMode
  TrafficObject* camera = cameraTraffic();
  if (!camera) {
    cameraFail("no active slider !");
    return false;
  }
  if (camera->state != DoorOpen) {
    cameraFail("slider is not in open mode !");
    return false;
  }
  camera->state = Boarded;
  return true;
}

// Camera-object part. State 7 goes back to 5; other states read the slider position into `followPosition`. A state other than 5
// is an error. Then state 7, camera target toggled, and the player faces the slider's direction (heading from the player
// node matrix: left to the host).
bool PasserSystem::exitSliderCamera(Perso& player) {
  ORIG_ADDR(0x0046b890);  // ExitSliderInterfaceMode
  (void)player;
  TrafficObject* camera = cameraTraffic();
  Slot* cs = cameraSlotMutable();
  if (!camera || !cs) {
    cameraFail("no active slider !");
    return false;
  }
  int state = camera->state;
  if (state == Leaving) {
    state = Seated;
    camera->state = Seated;
  } else {
    followPosition = cs->visual;
  }
  if (state != Seated) {
    cameraFail("bad mode for slider !");
    return false;
  }
  camera->state = Leaving;
  toggleCameraTarget();
  return true;
}

}  // namespace omikron::game

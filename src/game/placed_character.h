#pragma once

#include <string>
#include <vector>

#include "game/animation_math.h"
#include "game/animation_state.h"
#include "game/character_control.h"

namespace omikron::game {

// Driver host for a lone character (tests and viewer): position, angles, simulated input, received messages. Not an original
// system: it gathers the `Perso` fields the driver changes (`flPosX/Y/Z`, `flRotX`, `flYaw`, `flRotZ`) and `ApplyPersoTranslation`,
// `AddObjectRotation`, `ApplyObjectRotation` (0x45c2f0 / 0x45c1b0 / 0x45c080).
class PlacedCharacter : public ControlHost {
 public:
  // Simulated input: current hardware bits (`pollInput`); 1 = logical input k active by default (see `CharacterControl::controlFlags`).
  uint32_t device = 0;
  float dt = 1.0f;  // `g_flFrameDeltaTime`

  formats::Vec3 position = {0, 0, 0};    // flPosX / flPosY / flPosZ: Y untouched by an active character's animation
  formats::Vec3 nodeOffset = {0, 0, 0};  // sum of root displacements (X, Y, Z) applied to the scene node (`OffsetObjectPosition`)
  float rotX = 0, yaw = 0, rotZ = 0;     // degrees, wrapped to [0, 360]
  std::vector<std::string> messages;     // `QueueScriptCommand`, in order

  uint32_t pollInput() override { return device; }
  float frameDelta() override { return dt; }
  void translate(const formats::Vec3& v) override;
  void addRotation(const formats::Vec3& degrees) override;
  void rotatePerFrame(const formats::Vec3& degrees) override;
  void script(const std::string& message) override { messages.push_back(message); }
  void moved(const formats::Vec3& delta) override;

  Mat3 orientation() const { return orientationMatrix(rotX, yaw, rotZ); }
  // `UpdateAllCharacters` rebuilds the orientation matrix every frame, before the driver.
  void syncOrientation(AnimationState& anim) const { anim.setOrientation(orientation()); }

 private:
  void wrap();
};

}  // namespace omikron::game

#include <cmath>
#include <cstdint>

#include "core/orig_addr.h"
#include "game/animation_math.h"
#include "game/ui_hooks.h"

// UI 3D scene layers: a 3D object rendered in an element's box. Each hook sets a camera framing the scene's main node
// (`CalculateCameraFitDistance`), spins it by timer 4's angle (`BuildTimerAngleMatrix`) and queues the scene
// (`QueueUiElementSprite` -> `QueueSceneLayerCommand`); the display host renders it in list order (see `render/ui_command_list`).
// x87 math is done in `double`, rounded to float wherever the original stores to memory.

namespace omikron::game::ui {

namespace {

using Camera = render::Ui2dSceneLayer::Camera;

constexpr double kDegreesToRadians = 0.017453292519943295;  // the `double` constant at 0x004bcaa8
constexpr float kFitFieldOfView = 50.0f;                    // `*(camera + 0x30) = 0x42480000`
constexpr float kAnimationDistance = 118.11023712158203f;  // 0x42ec3871: 3 m in inches, `DrawAnimationScenePreview`

}  // namespace

// Deviation: without a node the original leaves the camera as uninitialized stack; we return a default camera.
// Of the box's three extents, the largest wins; the first stays in extended precision when compared to the second.
Camera calculateCameraFitDistance(const UiScene& node, float distance) {
  ORIG_ADDR(0x00478de0);  // CalculateCameraFitDistance
  Camera camera;
  if (!node.hasNode) return camera;
  camera.position = node.position;
  camera.target = node.position;
  camera.roll = 0.0f;
  camera.fov = kFitFieldOfView;
  if (!(distance > 0.0f)) {
    const double dx = static_cast<double>(node.boxMax[0]) - static_cast<double>(node.boxMin[0]);
    const float dy = static_cast<float>(static_cast<double>(node.boxMax[1]) - static_cast<double>(node.boxMin[1]));
    const float dz = static_cast<float>(static_cast<double>(node.boxMax[2]) - static_cast<double>(node.boxMin[2]));
    float extent = dx > static_cast<double>(dy) ? static_cast<float>(dx) : dy;
    if (dz > extent) extent = dz;
    const double tangent = std::tan(static_cast<double>(camera.fov) * kDegreesToRadians);
    const float quotient = static_cast<float>(static_cast<double>(extent) / tangent);
    distance = static_cast<float>(static_cast<double>(extent) + static_cast<double>(quotient));
  }
  camera.position[2] = static_cast<float>(static_cast<double>(distance) + static_cast<double>(camera.position[2]));
  return camera;
}

// `BuildRotationMatrix(0, angle, 0)` with the angle rounded to float.
void buildTimerAngleMatrix(const UiScene& node, int32_t angle) {
  ORIG_ADDR(0x00478ec0);  // BuildTimerAngleMatrix
  if (!node.hasNode || !node.setRotation) return;
  node.setRotation(buildRotationMatrix(0.0f, static_cast<float>(static_cast<double>(angle) * kDegreesToRadians), 0.0f));
}

// Rect = page + element position and element size, scaled to the screen; priority = layer - 1.
void queueUiElementSprite(const UiElementView& e, PagePosition page, UiDrawEnv& env, int scene, const Camera& camera) {
  ORIG_ADDR(0x00478360);  // QueueUiElementSprite
  if (scene == 0 || env.list == nullptr) return;
  const TextScreen& s = env.text.screen;
  render::Ui2dSceneLayer layer;
  layer.rect = {scaleWidth(s, elementScreenX(page, e)), scaleHeight(s, elementScreenY(page, e)), scaleWidth(s, e.display.w), scaleHeight(s, e.display.h)};
  layer.scene = scene;
  layer.camera = camera;
  layer.flags = 0;
  env.list->queueSceneLayer(layer, static_cast<int>(e.display.layer) - 1);
}

// Also `DrawAnneauSceneSprite` (0x49dee0) and `DrawImagerSceneSprite` (0x49df80).
void drawCinematicSceneSprite(int scene, const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x0049df30);  // DrawSetekSceneSprite
  const UiScene& s = h.cinematicScenes[static_cast<size_t>(scene)];
  const Camera camera = calculateCameraFitDistance(s, 0.0f);
  buildTimerAngleMatrix(s, env.timer4);
  queueUiElementSprite(e, page, env, s.handle, camera);
}

// Despite its name, this is the ring of the human shoot screen (`anneau.3do`, loaded by `InitializeShootHumanScreen`), not a mech screen.
void drawShootRingSprite(const UiScene& ring, const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x0042e980);  // QueueShootMecaOverlaySprite
  const Camera camera = calculateCameraFitDistance(ring, 10.0f);
  buildTimerAngleMatrix(ring, env.timer4);
  queueUiElementSprite(e, page, env, ring.handle, camera);
}

// Like `DrawAnimationScenePreview` but at 393.70 units (10 m), then the field of view is forced to 20 degrees
// (`MOV [ESP + 0x30], 0x41a00000`, only visible in the disassembly). The original also stores the angle in `_DAT_006a48e4`, never read.
void drawMecaAnimationSprite(const UiScene& animation, const UiElementView& e, PagePosition page, UiDrawEnv& env) {
  ORIG_ADDR(0x0042e600);  // QueueAnimationTrackSprite
  Camera camera = calculateCameraFitDistance(animation, 393.70078f);
  camera.fov = 20.0f;
  buildTimerAngleMatrix(animation, env.timer4);
  queueUiElementSprite(e, page, env, animation.handle, camera);
}

// Fixed 3 m distance. The original also stores the angle in the float `_DAT_006a48e4`, never read.
void drawAnimationScenePreview(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x004779c0);  // DrawAnimationScenePreview
  const Camera camera = calculateCameraFitDistance(h.animationScene, kAnimationDistance);
  buildTimerAngleMatrix(h.animationScene, env.timer4);
  queueUiElementSprite(e, page, env, h.animationScene.handle, camera);
}

// Also type 2 of `RenderUiElementByType` (0x4780a0). `ResolveActiveObjectRecord` reloads the listed object if needed
// (the `LoadActiveObjectRecord` script command); `GetSceneRecordAt` returns its record.
void drawObjectScenePreview(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x00477ad0);  // DrawActiveScenePreview
  const int slot = h.resolveActiveObject ? h.resolveActiveObject(e.listIndex) : -1;
  if (slot == -1 || !h.objectScene) return;
  const UiScene scene = h.objectScene(slot);
  const Camera camera = calculateCameraFitDistance(scene, 0.0f);
  buildTimerAngleMatrix(scene, env.timer4);
  queueUiElementSprite(e, page, env, scene.handle, camera);
}

// The active scene with `g_adwGameCameraState`, no rotation.
void drawActiveSceneSprite(const UiElementView& e, PagePosition page, UiDrawEnv& env, const UiHookState& h) {
  ORIG_ADDR(0x004782b0);  // DrawActiveSceneSprite
  if (h.activeSceneHandle == 0) return;
  queueUiElementSprite(e, page, env, h.activeSceneHandle, h.gameCamera);
}

}  // namespace omikron::game::ui

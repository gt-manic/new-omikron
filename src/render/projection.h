#pragma once

#include <array>
#include <cstdint>

#include "formats/animation.h"
#include "game/skeleton_pose.h"

namespace omikron::render {

// Per-frame setup of the original CPU projection ("o3de": transform, lighting, projection and fog on the CPU; the GPU only
// rasterizes projected vertices): camera, view matrix, projection scale, clip distances, frustum planes. Values are `float`
// like the original; its x87 intermediates (64-bit mantissa) are `double` here, rounded where the original stores to memory.

// What `SetupCameraProjection` reads: the active camera (`g_pActiveCameraView`, a `CameraObject`: +0x14 position, +0x20 target,
// +0x2C roll, +0x30 fov in degrees) and the scene (`Scene`, stride 0x1A8).
struct SceneView {
  float cameraPosition[3] = {0, 0, 0};
  float cameraTarget[3] = {0, 0, 1};
  float roll = 0;           // degrees
  float fov = 80;           // degrees (+0x30)
  uint16_t viewportWidth = 1280, viewportHeight = 720;  // scene+0x19C / +0x19E
  float nearClip = 2.0f;    // scene+0x144 (`SetSceneNearClip`, 2.0 for the game scene)
  float nearBand = 0;       // scene+0x148: nearer triangles get bucket bit 0x80 (a quarter of far)
  float fadeStart = 0;      // scene+0x14C: far fade start (95 % of far)
  float farClip = 0;        // scene+0x154: far distance (default 200 m = 7874 units, meters x 39.37008)
  // Deviation (`EngineSettings::widescreen`, Hor+): the original keeps the 4:3 fields of view and stretches the image; here the
  // horizontal scale equals the vertical one (square pixels). No effect at 4:3.
  bool widescreen = false;

  // `SetSceneClipDistances(scene, d, 1)`.
  void setClipDistances(float distance) {
    farClip = distance;
    nearBand = static_cast<float>(static_cast<double>(distance) * 0.25);   // the original constants are `double`
    fadeStart = static_cast<float>(static_cast<double>(distance) * 0.95);
  }
};

constexpr float kZFixedScale = 16384.0f;  // projected vertex +0x10: ftol(z x 16384)

struct Projection {
  float scaleX = 0, scaleY = 0;       // scene+0xE4 / +0xE8: halfW / tan(fov/2), halfH x 4/3 / tan(fov/2)
  game::Mat3 view = game::kIdentity3;  // scene+0x11C (`BuildDirectionMatrix`), row vector: view = v . M + translation
  formats::Vec3 translation = {};      // scene+0xEC / +0xF0 / +0xF4: -(camera position . M)
  float halfWidth = 0, halfHeight = 0;  // 0x006A2B90 / 0x006A2B94
  float screenWidth = 0, screenHeight = 0;  // 0x006A2BA0 / 0x006A2BA4
  float nearClip = 0, invNearClip = 0;  // g_flNearClipZ / g_flInvNearClipZ
  float farClip = 0;                    // g_flProjectionScale (far distance, also the object distance-test radius)
  float nearScaleX = 0, nearScaleY = 0;  // 0x006A2BC8 / 0x006A2BCC: 1/near x scale
  float nearBand = 0;                    // 0x006A2BB0: copy of scene+0x148
  int32_t nearClipZ = 0;       // g_nCameraNearClipZ        = ftol(near x 16384)
  int32_t nearBandZ = 0;       // g_nProjectionNearClipZ    = ftol(+0x148 x 16384): below, bucket bit 0x80
  int32_t fadeZ = 0;           // g_nCameraFarClipZ         = ftol(+0x14C x 16384): beyond, bucket bit 0x1000
  int32_t screenClipZ = 0;     // g_nCameraScreenClipZ      = ftol(+0x154 x 16384): beyond, triangle rejected
  formats::Vec3 cameraPosition = {};
};

// `BuildEulerMatrixXYZ`: Ry(ay) . Rx(ax) . Rz(az), row-major.
game::Mat3 buildEulerMatrixXYZ(float ax, float ay, float az);
// `BuildDirectionMatrix`: view matrix of a camera looking along (dx, dy, dz) with roll `rollDegrees`.
game::Mat3 buildDirectionMatrix(float dx, float dy, float dz, float rollDegrees);
Projection setupCameraProjection(const SceneView& view);

// A frustum side: `a x + b y + c z + d <= radius` for a visible object (`CalculateBillboardQuad`).
struct Plane {
  float a = 0, b = 0, c = 0, d = 0;
};
using Frustum = std::array<Plane, 4>;
Frustum computeFrustum(const SceneView& view, const Projection& projection);

// Is a sphere outside the frustum (`CullAndRenderSceneObjects`)?
bool outsideFrustum(const Frustum& frustum, float x, float y, float z, float radius);

}  // namespace omikron::render

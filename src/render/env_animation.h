#pragma once

namespace omikron::render {

// Counters that `RenderGameFrame` (0x4200f0) advances each frame after handing them to the renderer
// (`SetEnvironmentMapAngle`, `SetEnvironmentMapCenter`). All start at 0; `dt` is `g_flFrameDeltaTime` in 1/30 s.
//  - `angle` (`g_flEnvMapAngle`): phase of the animated-color wave, + 2 x dt, modulo 256.
//  - `centerU` / `centerV` (`g_flEnvMapCenterU`, 0x4e9754): texture scrolling (sky clouds, node flags 0x01000000 in U,
//    0x02000000 in V) and environment map center; + 0.0004 x dt, minus 1 when strictly above 1.
struct EnvironmentAnimation {
  float angle = 0, centerU = 0, centerV = 0;
  void advance(float dt);
};

}  // namespace omikron::render

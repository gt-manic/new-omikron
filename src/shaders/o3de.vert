#version 450
// Original engine rendering (`debug/o3de_renderer`): vertices arrive already projected by the CPU pipeline.
layout(location = 0) in vec4 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;
layout(location = 3) in float inDepth;
layout(location = 4) in vec2 inUv2;
layout(location = 5) in vec3 inViewPos;
layout(location = 6) in vec3 inNormal;
layout(location = 7) in vec4 inAmbient;
layout(location = 8) in vec2 inLight;
layout(location = 0) out vec2 outUv;
layout(location = 1) out vec2 outUv2;
layout(location = 2) out vec4 outColor;
layout(location = 3) out float outDepth;
layout(location = 4) out vec3 outViewPos;
layout(location = 5) out vec3 outNormal;
layout(location = 6) out vec4 outAmbient;
layout(location = 7) flat out vec2 outLight;

void main() {
  gl_Position = inPosition;
  outUv = inUv;
  outUv2 = inUv2;
  outColor = inColor;
  outDepth = inDepth;
  outViewPos = inViewPos;
  outNormal = inNormal;
  outAmbient = inAmbient;
  outLight = inLight;
}

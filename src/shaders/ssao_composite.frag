#version 450
#extension GL_GOOGLE_include_directive : require
// Occlusion blur over 4 x 4 whole texels (one full rotation tile), weighted by relative depth difference (which also upscales
// when supersampled), multiplied into the target color (blend ZERO / SRC_COLOR).
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D occlusion;
layout(set = 2, binding = 1) uniform sampler2D depth;

#include "ssao_common.glsl"

void main() {
  ivec2 c = ivec2(gl_FragCoord.xy);
  float d0 = depthAt(c);
  if (!(d0 > 0.0)) {
    outColor = vec4(1.0);
    return;
  }
  int f = max(1, int(floor(float(textureSize(depth, 0).x) / float(textureSize(occlusion, 0).x) + 0.5)));
  ivec2 cell = c / f;
  ivec2 occlusionSize = textureSize(occlusion, 0);
  float sum = 0.0, weight = 0.0;
  for (int y = -2; y < 2; ++y) {
    for (int x = -2; x < 2; ++x) {
      ivec2 o = clamp(cell + ivec2(x, y), ivec2(0), occlusionSize - 1);
      float d = depthAt(o * f + f / 2);
      float w = d > 0.0 ? exp(-abs(d - d0) / (0.05 * d0)) : 0.0;
      sum += texelFetch(occlusion, o, 0).r * w;
      weight += w;
    }
  }
  float ao = weight > 0.0 ? sum / weight : 1.0;
  outColor = vec4(ao, ao, ao, 1.0);
}

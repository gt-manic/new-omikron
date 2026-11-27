#version 450
#extension GL_GOOGLE_include_directive : require
// Ambient occlusion (`debug/ssao_renderer`), first pass: occlusion per window pixel from view depth.
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D depth;
layout(set = 3, binding = 0) uniform Uniforms {
  vec4 frame;       // vertex-space width and height, hemisphere radius (world units), intensity
  vec4 projection;  // X scale, Y scale, half width, half height
  vec4 fade;        // depth fade start and end, bias (constant, then per depth unit)
} u;

#include "ssao_common.glsl"

vec3 viewAt(vec2 uv, float d) {
  vec2 screen = uv * u.frame.xy;
  return vec3((screen - u.projection.zw) * d / u.projection.xy, d);
}

vec2 uvOf(vec3 p) {
  return (p.xy * u.projection.xy / p.z + u.projection.zw) / u.frame.xy;
}

const int kSamples = 16;

vec3 viewAtTexel(ivec2 c, float d) {
  return viewAt((vec2(c) + 0.5) / vec2(textureSize(depth, 0)), d);
}

void main() {
  // Depth texel at the center of the occlusion pixel (window, `frame.xy`): integer supersampling factor.
  int f = max(1, int(floor(float(textureSize(depth, 0).x) / u.frame.x + 0.5)));
  ivec2 c = ivec2(gl_FragCoord.xy) * f + f / 2;
  float d = depthAt(c);
  if (!(d > 0.0) || d >= u.fade.y) {
    outColor = vec4(1.0);
    return;
  }
  vec3 p = viewAtTexel(c, d);
  // Normal from the neighbours on the side where depth varies least (never across an edge).
  float dr = depthAt(c + ivec2(1, 0)), dl = depthAt(c - ivec2(1, 0));
  float dd = depthAt(c + ivec2(0, 1)), du = depthAt(c - ivec2(0, 1));
  vec3 ex = abs(dr - d) < abs(d - dl) ? viewAtTexel(c + ivec2(1, 0), dr) - p : p - viewAtTexel(c - ivec2(1, 0), dl);
  vec3 ey = abs(dd - d) < abs(d - du) ? viewAtTexel(c + ivec2(0, 1), dd) - p : p - viewAtTexel(c - ivec2(0, 1), du);
  vec3 n = cross(ex, ey);
  float len = length(n);
  if (!(len > 0.0)) {
    outColor = vec4(1.0);
    return;
  }
  n /= len;
  if (dot(n, p) > 0.0) n = -n;  // facing the camera
  // Per-pixel hemisphere rotation over a 4 x 4 Bayer tile; the second-pass blur covers exactly one tile and removes it.
  const int bayer[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);
  uvec2 cell = uvec2(gl_FragCoord.xy) & 3u;
  float angle = 6.2831853 * (float(bayer[cell.y * 4u + cell.x]) + 0.5) / 16.0;
  vec3 r = vec3(cos(angle), sin(angle), 0.3);
  vec3 t = normalize(r - n * dot(r, n));
  vec3 b = cross(n, t);
  float radius = u.frame.z;
  // Bias: constant, growing with depth, plus one texel of depth slope (on oblique surfaces the depth at a sample's texel
  // center differs by that much).
  float slope = min(abs(dr - d), abs(d - dl)) + min(abs(dd - d), abs(d - du));
  float bias = u.fade.z + u.fade.w * d + 1.5 * slope;
  vec2 size = vec2(textureSize(depth, 0));
  float occluded = 0.0;
  for (int i = 0; i < kSamples; ++i) {
    // Fibonacci spiral hemisphere, denser near the center.
    float fi = float(i) + 0.5;
    float z = mix(0.15, 1.0, 1.0 - fi / float(kSamples));  // no grazing samples
    float ring = sqrt(1.0 - z * z);
    float phi = fi * 2.3999632;
    float scale = mix(0.15, 1.0, (fi / float(kSamples)) * (fi / float(kSamples)));
    vec3 k = vec3(cos(phi) * ring, sin(phi) * ring, z) * scale;
    vec3 s = p + (t * k.x + b * k.y + n * k.z) * radius;
    if (s.z < 2.0) continue;
    vec2 suv = uvOf(s);
    if (any(lessThan(suv, vec2(0.0))) || any(greaterThanEqual(suv, vec2(1.0)))) continue;
    float sd = depthAt(ivec2(suv * size));
    if (!(sd > 0.0)) continue;
    float range = smoothstep(0.0, 1.0, radius / abs(p.z - sd));
    occluded += (sd <= s.z - bias ? 1.0 : 0.0) * range;
  }
  float ao = clamp(1.0 - u.frame.w * occluded / float(kSamples), 0.0, 1.0);
  outColor = vec4(mix(1.0, ao, 1.0 - smoothstep(u.fade.x, u.fade.y, d)));
}

#version 450
// Film grain (`debug/film_grain_renderer`), applied to the world only.
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D scene;
layout(set = 3, binding = 0) uniform Uniforms {
  float strength;  // maximum offset added to midtones (0..1)
  float cell;      // grain size in pixels (1: one sample per pixel)
  uint seed;       // frame
  uint pad;
} u;

// PCG 3D hash (Jarzynski and Olano 2020).
uvec3 pcg3d(uvec3 v) {
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  return v;
}

// Triangular distribution in [-1, 1] (sum of two uniforms), closer to film grain than uniform noise.
float grainAt(ivec2 c, uint seed) {
  uvec3 h = pcg3d(uvec3(uint(c.x), uint(c.y), seed));
  return float(h.x >> 8u) / 16777216.0 + float(h.y >> 8u) / 16777216.0 - 1.0;
}

void main() {
  vec4 color = texelFetch(scene, ivec2(gl_FragCoord.xy), 0);
  float n;
  if (u.cell <= 1.0) {
    n = grainAt(ivec2(gl_FragCoord.xy), u.seed);
  } else {  // multi-pixel grains (high resolutions): interpolated coarser lattice
    vec2 g = gl_FragCoord.xy / u.cell;
    ivec2 i = ivec2(floor(g));
    vec2 f = fract(g);
    f = f * f * (3.0 - 2.0 * f);
    float a = grainAt(i, u.seed), b = grainAt(i + ivec2(1, 0), u.seed), c = grainAt(i + ivec2(0, 1), u.seed), d = grainAt(i + ivec2(1, 1), u.seed);
    n = mix(mix(a, b, f.x), mix(c, d, f.x), f.y) * 1.4;  // restores roughly the variance lost to interpolation
  }
  // Film response: grain shows mostly in midtones, less in shadows, barely in highlights.
  float luma = dot(color.rgb, vec3(0.299, 0.587, 0.114));
  float response = mix(0.25, 1.0, clamp(4.0 * luma * (1.0 - luma), 0.0, 1.0));
  outColor = vec4(clamp(color.rgb + n * u.strength * response, 0.0, 1.0), color.a);
}

#version 450
// Original engine rendering, per pixel. Built as `fs_main` (one color target) and, with `TWO_TARGETS`, `fs_depth` (plus view
// depth for ambient occlusion, written only by opaque depth-writing draws via the pipeline mask). With `MULTISAMPLE`
// (`EngineSettings::msaa`): inputs are `centroid` (at the pixel center they may fall outside the triangle and the UVs read the
// atlas neighbour) and the color key is tested per sample (`keyedTexel`).
#ifdef MULTISAMPLE
#define INPUT centroid in
#else
#define INPUT in
#endif
layout(location = 0) INPUT vec2 inUv;
layout(location = 1) INPUT vec2 inUv2;
layout(location = 2) INPUT vec4 inColor;
layout(location = 3) INPUT float inDepth;
layout(location = 4) INPUT vec3 inViewPos;
layout(location = 5) INPUT vec3 inNormal;
layout(location = 6) INPUT vec4 inAmbient;
layout(location = 7) flat in vec2 inLight;
layout(location = 0) out vec4 outColor;
#ifdef TWO_TARGETS
layout(location = 1) out float outViewDepth;
#endif

layout(set = 2, binding = 0) uniform sampler2D tex;
layout(set = 2, binding = 1) uniform sampler2D env;
layout(set = 3, binding = 0) uniform FragmentUniforms {
  vec4 fog;       // x: start, y: end, z: 1 = fog on, w: sample count (`MULTISAMPLE`)
  vec4 fogColor;  // w: 1 = un-premultiply keyed texel color (`MULTISAMPLE`, opaque and alpha blend)
  vec4 flags;     // x: 1 = alpha test (color key), y: 1 = alpha = texture * diffuse, z: 1 = env map stage, w: 1 = grayscale (render set 1)
} u;

// Enhanced-lighting light in view space: `ViewLight` (`render/lighting.h`).
struct Light {
  vec4 position;   // xyz; w: outer radius squared
  vec4 direction;  // xyz; w: inner radius squared
  vec4 color;      // rgb (0..1); w: intensity
  vec4 radii;      // x: outer radius, y: inner radius
};
// SDL puts storage buffers after textures in SPIR-V (2), after uniform buffers in MSL (1); `tools/gen_shaders.py` sets `LIGHTS_BINDING`.
layout(std430, set = 2, binding = LIGHTS_BINDING) readonly buffer Lights {
  Light lights[];
};

// Identity up to the knee, then an exponential approach to 1 (same slope at the knee).
// Deviation: the original clamps at 255.
vec3 softSaturate(vec3 x) {
  const float knee = 0.75;
  vec3 over = max(x - knee, 0.0);
  return min(x, knee) + (1.0 - knee) * (1.0 - exp(-over / (1.0 - knee)));
}

// `ComputeVertexLighting` (`render/lighting`) per pixel, added to the object base color: max(0, -(n . d)) * intensity *
// attenuation * color. Deviation: the light distance is the pixel's; the original uses the node origin.
vec3 enhancedLighting() {
  vec3 n = inNormal;
  float len = length(n);
  if (len > 1e-6) n /= len;
  vec3 sum = inAmbient.rgb;
  uint first = uint(inLight.x), count = uint(inLight.y);
  for (uint i = 0u; i < count; ++i) {
    Light l = lights[first + i];
    vec3 d = inViewPos - l.position.xyz;
    float dist2 = dot(d, d);
    if (!(dist2 <= l.position.w)) continue;
    float att = 1.0;
    if (l.direction.w < dist2) att = 1.0 - (sqrt(dist2) - l.radii.y) / (l.radii.x - l.radii.y);
    float s = -dot(n, l.direction.xyz) * l.color.w * att;
    if (s > 0.0) sum += s * l.color.rgb;
  }
  return softSaturate(sum);
}

// Render set 1 luminance, (299 R + 587 G + 114 B) / 1000, in all three channels (`render/grayscale.h`).
vec3 gray(vec3 c) {
  return vec3(dot(c, vec3(0.299, 0.587, 0.114)));
}

#ifdef MULTISAMPLE
// Color-keyed texel: alpha test at each covered sample into the coverage mask (same threshold as without MSAA, no GPU
// alpha-to-coverage dithering, blend alpha untouched). Color is computed once: at the covered center if it passes, else the
// mean of passing samples. Transparent texels are black with alpha 0 (`ModelPages`), so filtered colors are premultiplied
// and the division restores them.
vec4 keyedTexel(vec4 t, int covered, out int mask) {
  mask = 0;
  vec4 sum = vec4(0.0);
  float passed = 0.0;
  int samples = int(u.fog.w);
  for (int i = 0; i < samples; ++i) {
    if ((covered & (1 << i)) == 0) continue;
    vec4 s = textureLod(tex, interpolateAtSample(inUv, i), 0.0);
    if (s.a < 0.5) continue;
    mask |= 1 << i;
    sum += s;
    passed += 1.0;
  }
  if (mask == 0) discard;
  if (t.a < 0.5) t = sum / max(passed, 1.0);
  if (u.fogColor.w > 0.5) t.rgb = min(t.rgb / max(t.a, 0.5), vec3(1.0));
  return t;
}
#endif

// `coverage` (`MULTISAMPLE`): covered samples in, samples kept by the key test out. `main` reads and writes them: in MSL,
// SPIRV-Cross cannot pass `gl_SampleMaskIn` or an `interpolateAtSample` input to a function (hence `uv` too).
#ifdef MULTISAMPLE
vec4 shade(vec2 uv, inout int coverage) {
  vec4 t = texture(tex, uv);
#else
vec4 shade() {
  vec4 t = texture(tex, inUv);
#endif
#ifdef MULTISAMPLE
  if (u.flags.x > 0.5) {
    int kept;
    t = keyedTexel(t, coverage, kept);
    coverage = kept;
  }
#else
  if (u.flags.x > 0.5 && t.a < 0.5) discard;
#endif
  bool grayscale = u.flags.w > 0.5;
  vec3 diffuse = inLight.y > 0.5 ? enhancedLighting() : inColor.rgb;
  if (grayscale) {                                            // texels as `Create3DTextureSurfaceBackend1`; diffuse already gray except enhanced lighting
    t.rgb = gray(t.rgb);
    diffuse = gray(diffuse);
  }
  vec3 rgb = t.rgb * diffuse;                                 // COLOROP = MODULATE (texture * diffuse)
  if (u.flags.z > 0.5) {                                      // stage 1: COLOROP = MODULATE (sky texture * current), ALPHAOP = DISABLE
    vec3 e = texture(env, inUv2).rgb;
    rgb *= grayscale ? gray(e) : e;
  }
  float a = (u.flags.y > 0.5) ? t.a * inColor.a : inColor.a;  // ALPHAOP = MODULATE or SELECTARG2
  if (u.fog.z > 0.5) {                                        // linear table fog in W
    float f = clamp((u.fog.y - inDepth) / (u.fog.y - u.fog.x), 0.0, 1.0);
    rgb = mix(u.fogColor.rgb, rgb, f);
  }
  return vec4(rgb, a);
}

// Pixel depth (1 / W) rounded to 24-bit Z-buffer steps (`O3deRenderer::kOriginalDepthFormat`); `roundEven` = MSL `rint`.
float zBuffer24(float z) {
  return roundEven(z * 16777216.0) * (1.0 / 16777216.0);
}

void main() {
#ifdef MULTISAMPLE
  int coverage = gl_SampleMaskIn[0];
  outColor = shade(inUv, coverage);
  gl_SampleMask[0] = coverage;
#else
  outColor = shade();
#endif
#ifdef TWO_TARGETS
  outViewDepth = inDepth;
#endif
  gl_FragDepth = zBuffer24(gl_FragCoord.z);
}

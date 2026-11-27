#version 450
// Screen noise (`render/screen_fade_noise`): `color` holds up to four segments, one per float (exact below 24 bits),
// `mask + 65536 * (shift + 32 + 64 * leftNeighbour)`; mask 0 is empty. Output = OR of the source (or left) pixel's 5-6-5
// bits, shifted and masked, expanded back to 8 bits.
layout(location = 0) in vec2 inUv;
layout(location = 1) flat in vec4 inColor;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D tex;
layout(set = 3, binding = 0) uniform ShiftUniforms {
  vec2 texel;  // one logical pixel in texture space
} u;

uint roundUp(float x) { return uint(floor(x + 0.5)); }

void main() {
  uint value = 0u;
  for (int k = 0; k < 4; ++k) {
    uint code = roundUp(inColor[k]);
    uint mask = code & 0xFFFFu;
    if (mask == 0u) continue;
    int shift = int((code >> 16) & 63u) - 32;
    bool left = ((code >> 22) & 1u) != 0u;
    vec4 t = texture(tex, inUv - (left ? vec2(u.texel.x, 0.0) : vec2(0.0)));
    uvec3 b = uvec3(roundUp(t.r * 255.0), roundUp(t.g * 255.0), roundUp(t.b * 255.0));
    uint v = ((b.r >> 3) << 11) | ((b.g >> 2) << 5) | (b.b >> 3);
    v = shift >= 0 ? (v << uint(shift)) : (v >> uint(-shift));
    value |= v & mask;
  }
  uint r5 = (value >> 11) & 31u, g6 = (value >> 5) & 63u, b5 = value & 31u;
  uint r8 = (r5 << 3) | (r5 >> 2);
  uint g8 = (g6 << 2) | (g6 >> 4);
  uint b8 = (b5 << 3) | (b5 >> 2);
  outColor = vec4(vec3(float(r8), float(g8), float(b8)) / 255.0, 1.0);
}

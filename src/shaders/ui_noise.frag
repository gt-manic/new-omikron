#version 450
// Screen noise. `color.a` 0: plain color (`color.rgb`, already expanded). 1: the target copy's pixel at `uv`, quantized to 5-6-5,
// ORed with the 5/6/5-bit mask in `color.rgb`, then expanded to 8 bits, as the original's 16-bit surface does.
// Rounding matches MSL `round` (half up, positive values).
layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D tex;

uint roundUp(float x) { return uint(floor(x + 0.5)); }

void main() {
  if (inColor.a < 0.5) {
    outColor = vec4(inColor.rgb, 1.0);
    return;
  }
  vec4 t = texture(tex, inUv);
  uvec3 b = uvec3(roundUp(t.r * 255.0), roundUp(t.g * 255.0), roundUp(t.b * 255.0));
  uint r5 = (b.r >> 3) | roundUp(inColor.r);
  uint g6 = (b.g >> 2) | roundUp(inColor.g);
  uint b5 = (b.b >> 3) | roundUp(inColor.b);
  uint r8 = (r5 << 3) | (r5 >> 2);
  uint g8 = (g6 << 2) | (g6 >> 4);
  uint b8 = (b5 << 3) | (b5 >> 2);
  outColor = vec4(vec3(float(r8), float(g8), float(b8)) / 255.0, 1.0);
}

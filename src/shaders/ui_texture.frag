#version 450
// Color-keyed copy: alpha-0 pixels are skipped.
layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D tex;

void main() {
  vec4 t = texture(tex, inUv);
  if (t.a < 0.5) discard;
  outColor = vec4(t.rgb, 1.0);
}

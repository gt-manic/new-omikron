#version 450
layout(location = 0) in vec2 inUv;
layout(location = 1) in float inLight;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D tex;
layout(set = 3, binding = 0) uniform FragmentUniforms {
  vec4 params;  // x: 1 = discard alpha < 0.5
} u;

void main() {
  vec4 c = texture(tex, inUv);
  if (u.params.x > 0.5 && c.a < 0.5) discard;
  outColor = vec4(c.rgb * inLight, 1.0);
}

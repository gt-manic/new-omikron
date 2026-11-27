#version 450
// 2D UI quads (`debug/ui_renderer`), positions in the original's logical space.
layout(location = 0) in vec2 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;
layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;
layout(set = 1, binding = 0) uniform VertexUniforms {
  vec2 size;  // the original's logical space
} u;

void main() {
  gl_Position = vec4(inPosition.x / u.size.x * 2.0 - 1.0, 1.0 - inPosition.y / u.size.y * 2.0, 0.0, 1.0);
  outUv = inUv;
  outColor = inColor;
}

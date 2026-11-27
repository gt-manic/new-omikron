#version 450
// Model viewer (`debug/model_viewer`): simple directional light, not the original's rendering.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 0) out vec2 outUv;
layout(location = 1) out float outLight;
layout(set = 1, binding = 0) uniform VertexUniforms {
  mat4 mvp;
  vec4 lightDir;  // toward the light, model space
  vec4 params;    // x: light floor
} u;

void main() {
  gl_Position = u.mvp * vec4(inPosition, 1.0);
  outUv = inUv;
  float d = max(dot(normalize(inNormal), normalize(u.lightDir.xyz)), 0.0);
  outLight = clamp(u.params.x + (1.0 - u.params.x) * d, 0.0, 1.0);
}

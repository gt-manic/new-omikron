#pragma once

#include <cstdint>
#include <span>

#include "formats/three_do.h"
#include "game/skeleton_pose.h"

namespace omikron::render {

// A `.3DO` light in view space, with the radii of `ComputeDirectionVector` (squares included: the `.3DO` `Light` already has them).
struct ViewLight {
  float position[3] = {0, 0, 0};   // +0x3C
  float direction[3] = {0, 0, 1};  // +0x7C
  float outerRadius = 0, innerRadius = 0;  // +0x18 / +0x1C
  float outerRadiusSquared = 0, innerRadiusSquared = 0;  // +0xF0 / +0xF4
  float intensity = 0;             // +0x20
  uint8_t colorBlue = 0, colorGreen = 0, colorRed = 0;   // +0x2C / +0x2D / +0x2E
};

// `TransformPointsByMatrix` (0x493ce0): `view` is the row-vector view matrix, `translation` the view translation.
ViewLight transformLight(const formats::Light& light, const game::Mat3& view, const formats::Vec3& translation);

// `ComputeVertexLighting` (0x493e40): adds one light to a node's 0x00RRGGBB vertex colors, in place. `nodeTranslation` /
// `nodeMatrix` are the node's view-space position and matrix (node+0x2C, +0x5C); only the normals of `normals` are used.
// Node flag 0x3000000 disables lighting.
void computeVertexLighting(const ViewLight& light, const formats::Vec3& nodeTranslation, const game::Mat3& nodeMatrix, uint32_t nodeFlags, std::span<const formats::Vertex> normals, std::span<uint32_t> colors);

}  // namespace omikron::render

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

inline constexpr uint32_t kThreeDoMagic = 0x5833444F;  // "OD3X"
inline constexpr uint32_t kThreeDoVersion = 4;

// `.3DO` texture descriptor (`TextureEntry`, 0x50 bytes on disk). Palette and pixels live in the companion `.3DT`.
// Fields the engine fills at load time (material and palette indices, atlas offsets) depend on global state and are left out.
struct TextureDescriptor {
  std::string name;         // +0x00
  std::string textureName;  // +0x14, editor source name
  std::string paletteName;  // +0x28, editor source name
  uint32_t dataSize = 0;    // +0x3C, texture bytes in the `.3DT`
  uint8_t formatCode = 0;   // +0x48, the palette has 1 << formatCode colors
  uint16_t width = 0;       // +0x4C
  uint16_t height = 0;      // +0x4E

  size_t paletteBytes() const { return (size_t{1} << formatCode) * 3; }
  size_t pixelCount() const { return static_cast<size_t>(width) * height; }
  // Raw data (one byte per texel); LZSS-compressed otherwise.
  bool isRaw() const { return dataSize == pixelCount(); }
};

// Reads the `.3DO` header and texture table. Rejects a bad magic or version, like `Parse3DOScene`.
Result<std::vector<TextureDescriptor>> parseTextureTable(std::span<const uint8_t> file);

// --- Full model ---------------------------------------------------------------------------
// Runtime structures hold indices into the model arrays, no pointers (the disk format stores 32-bit file offsets).

struct Vertex {  // 0x20 bytes on disk
  float x = 0, y = 0, z = 0;
  float nx = 0, ny = 0, nz = 0;
  float w = 0;           // +0x18, 1.0 in practice
  uint32_t color = 0;    // +0x1C, packed color or intensity
};

// Vertex index: bit 0x8000 selects a vertex of the linked object, not resolved here.
constexpr uint16_t kLinkedVertexBit = 0x8000;
constexpr uint32_t kNoTexture = 0xFFFFFFFF;

struct Triangle {  // 0x1C bytes
  uint16_t v[3] = {};
  uint8_t uv[3][2] = {};   // UVs relative to the sub-material (atlas offsets not applied)
  uint32_t texture = 0;    // index into `textures`, or kNoTexture
  float normal[3] = {};
};

struct Quad {  // 0x20 bytes
  uint16_t v[4] = {};
  uint8_t uv[4][2] = {};
  uint32_t texture = 0;
  float normal[3] = {};
};

struct Node {  // 0x8C bytes on disk; only decoded fields are kept
  uint32_t flags = 0;       // +0x00
  uint32_t flags2 = 0;      // +0x04: bits 0x10/0x20/0x40/0x80: floor pushes the character +X/-X/+Z/-Z (`ApplyCharacterGravity`)
  uint32_t id = 0;          // +0x08, matching key for hierarchy and materials
  uint32_t trackId = 0;     // +0x0C, animation track
  std::string name;         // +0x10, 0x14 bytes
  float pivot[3] = {};      // +0x24, rest position of the pivot
  uint32_t parentId = 0;    // +0x30 (0xFFFFFFFF: root)
  uint32_t firstChildId = 0;   // +0x34
  uint32_t nextSiblingId = 0;  // +0x38
  float boundsCenter[3] = {};  // +0x4C, local bounding sphere
  float boundsRadius = 0;      // +0x58
  float boxMin[3] = {}, boxMax[3] = {};  // +0x5C / +0x68, local bounding box (collisions, `GetObjectBoundingBox`)
  float restOffset[3] = {};    // +0x80, local offset from the parent

  // Slices of the model arrays; nodes' slices follow each other in node order.
  uint32_t vertexStart = 0, vertexCount = 0;
  uint32_t triangleStart = 0, triangleCount = 0;
  uint32_t quadStart = 0, quadCount = 0;

  // Links resolved by id comparison, like `Parse3DOScene` (-1: none).
  int parent = -1, firstChild = -1, nextSibling = -1;
  int material = -1;

  // What `Parse3DOScene` derives from flag 0x20000000: the runtime object factor (1.0; 0.5 if 0x1000; 0.7 if 0x20000000)
  // and the flags after load (0x1000 set, 0x2000 and 0x4000 cleared). The factor is the node's MAXIMUM ALPHA (node+0xAC):
  // `SubmitMeshGeometry` caps each vertex alpha at ftol(factor x 255).
  float sizeFactor = 1.0f;
  uint32_t flagsAfterLoad = 0;
};

struct Material {  // 0x1C bytes
  std::string name;                // +0x00, 0x14 bytes
  std::vector<uint32_t> nodeIds;   // ids of the nodes using it
};

struct TouchSphere {  // 16 bytes, model local space
  float x = 0, y = 0, z = 0, radius = 0;
};

// A `.3DO` light (0x130 bytes on disk): an emitting rectangle (base point and four corners) with two radii.
// Only the disk fields and the two results of `ComputeDirectionVector` (0x493c30) are kept: the world center (+0x3C),
// world direction (+0x7C) and the rest of the `AllocateObjectLight` slot are computed by the renderer every frame.
struct Light {
  uint32_t flags = 0;         // +0x00: low byte 0x02 or 0x12; bit 0x40000000 on some lights
  std::string name;           // +0x04, 0x14 bytes (`LIGHT<n>`)
  float outerRadius = 0;      // +0x18: range (zero beyond)
  float innerRadius = 0;      // +0x1C: full intensity within
  float intensity = 0;        // +0x20: >= 1 adds directly, otherwise through the shade table (`ComputeVertexLighting`)
  float extent[2] = {};       // +0x24 / +0x28: X and Z half-extents of the emitter (not checked against the code)
  uint8_t color[3] = {};      // +0x2C / +0x2D / +0x2E: blue, green, red
  float center[3] = {};       // +0x30: center (model local space)
  float base[3] = {};         // +0x50: base point (center projected on the emitter plane)
  float corners[4][3] = {};   // +0x70 / +0x90 / +0xB0 / +0xD0: rectangle corners as stored on disk

  // `ComputeDirectionVector` results: unit direction `base - center` and squared radii.
  // The original writes the direction AT +0x70, over the first corner: after load corner 0 is gone (see `bounds()`).
  float direction[3] = {};
  float outerRadiusSquared = 0, innerRadiusSquared = 0;  // +0xF0 / +0xF4

  // Bounding box computed by `AllocateObjectLight` (0x48dea0): the center, the base point, the DIRECTION VECTOR
  // (in place of the overwritten corner 0) and the three other corners.
  void bounds(float outMin[3], float outMax[3]) const;
};

// A named `.3DO` camera ("table E", 0x34 bytes on disk, header +0x24, count at root+0xDC). `FindSceneCameraByName`
// (0x446aa0) looks it up by name, case-sensitive, for `Script_InterpolateCameras`, `SetScriptActiveCameraByName` and the
// free camera; its bounds (`GetObjectBounds`, 0x446bc0: +0x14 .. +0x28) are position then target, its two angles
// (`GetCameraStateAngle` 0x446c10 / `GetCameraStateAngle2` 0x446c30) roll and field of view.
struct SceneCamera {
  std::string name;         // +0x00, up to the first null byte (16 bytes at most in the game files)
  uint32_t word10 = 0;      // +0x10: always 0, role unknown
  float position[3] = {};   // +0x14
  float target[3] = {};     // +0x20
  float roll = 0;           // +0x2C, `GetCameraStateAngle`
  float fov = 0;            // +0x30, `GetCameraStateAngle2` (degrees, always 80)
};

// `enable_shared_from_this`: the texture cache (`render/ModelPages`) keeps a `weak_ptr` to know when the game freed the model
// (the counterpart of `ReleaseSceneHandle`, which returns its materials to the pool).
struct ThreeDoModel : std::enable_shared_from_this<ThreeDoModel> {
  // `.3DT` stream when it is not a sibling file: `SCX` sprites (`SPRn` blocks, `Load3DOFileHandle`) carry it after their
  // model. Null: the one next to `path`.
  std::shared_ptr<const std::vector<uint8_t>> embeddedTextures;
  std::string label;  // diagnostics only, for a model without `path` (an `SCX` sprite: "Grid.SCX, sprite 2 (name)")
  // Set by the engine model sources (`DECORS/ABar06.3DO`, `PERSOS/…`, `OBJETS/…`, relative to `MESHES/`); names the
  // companion `.3DT`. Empty otherwise.
  std::string path;
  std::vector<TextureDescriptor> textures;
  std::vector<Node> nodes;
  std::vector<Vertex> vertices;
  std::vector<Triangle> triangles;
  std::vector<Quad> quads;
  std::vector<Material> materials;
  std::vector<TouchSphere> touchSpheres;
  std::vector<Light> lights;           // root+0xF0 records of 0x130 bytes (header +0x28)
  std::vector<SceneCamera> cameras;    // root+0xDC records of 0x34 bytes (header +0x24)
  int topNode = -1;            // node whose id is the root's (root+0xB4)
  float minBrightness = 0;     // root+0xB8
  // root+0x104: radius of the first touch sphere if any (else whatever follows); `LoadPersoModel` reads it unchecked as the
  // character shadow scale.
  float shadowRadius = 0;
  uint32_t lightCount = 0;     // root+0xF0 (== lights.size())
  // Unique per parse (not in the file): renderer caches keyed by model address use it to spot another model at the same address.
  uint64_t serial = 0;
};

// Loads a `.3DO` (geometry, hierarchy, materials, texture descriptors, lights, cameras).
// UV atlas offsets, palette index rewriting and the by-name texture cache belong to the material pool (`game/material_pool.h`).
Result<ThreeDoModel> parseThreeDo(std::span<const uint8_t> file);

// `Parse3DOScene` patch for `MESHES\DECORS\AAPKAYL.3DO` (end of 0x44df10): when the display mode is not 0 (windowed,
// `GameSettings::windowMode`), every node with one of these exact names gets its subtree hidden (`SetObjectSubtreeInvisible`,
// bit 0x2). The names contain a SPACE ("eclair c01").
bool isAapkaylPath(std::string_view path);
// Indices of the model nodes the patch hides (node order; each node listed once).
std::vector<int> aapkaylHiddenNodes(const ThreeDoModel& model);

}  // namespace omikron::formats

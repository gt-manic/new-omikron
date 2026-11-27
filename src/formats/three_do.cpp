#include "formats/three_do.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>

#include "core/orig_addr.h"

namespace omikron::formats {

static_assert(std::endian::native == std::endian::little, "Omikron formats are little-endian");

namespace {

// On-disk `TextureEntry`.
#pragma pack(push, 1)
struct TextureEntryDisk {
  char name[0x14];         // +0x00
  char textureName[0x14];  // +0x14
  char paletteName[0x13];  // +0x28
  uint8_t pad3B;           // +0x3B
  uint32_t dataSize;       // +0x3C
  int16_t materialIndex;   // +0x40, -1 on disk
  int16_t subMaterialIndex;
  int16_t paletteIndex;
  int16_t paletteSubIndex;
  uint8_t formatCode;  // +0x48
  uint8_t reserved49;
  uint8_t offsetA;  // +0x4A
  uint8_t offsetB;
  uint16_t width;   // +0x4C
  uint16_t height;  // +0x4E
};
#pragma pack(pop)
static_assert(sizeof(TextureEntryDisk) == 0x50);
static_assert(offsetof(TextureEntryDisk, textureName) == 0x14);
static_assert(offsetof(TextureEntryDisk, paletteName) == 0x28);
static_assert(offsetof(TextureEntryDisk, dataSize) == 0x3C);
static_assert(offsetof(TextureEntryDisk, materialIndex) == 0x40);
static_assert(offsetof(TextureEntryDisk, formatCode) == 0x48);
static_assert(offsetof(TextureEntryDisk, width) == 0x4C);
static_assert(offsetof(TextureEntryDisk, height) == 0x4E);

// On-disk geometry records.
#pragma pack(push, 1)
struct NodeDisk {
  uint32_t flags;          // +0x00
  uint32_t unk04;
  uint32_t id;             // +0x08
  uint32_t trackId;        // +0x0C
  char name[0x14];         // +0x10
  float pivot[3];          // +0x24
  uint32_t parentId;       // +0x30
  uint32_t firstChildId;   // +0x34
  uint32_t nextSiblingId;  // +0x38
  uint32_t unk3C;
  uint32_t vertexCount;    // +0x40
  uint32_t triangleCount;  // +0x44
  uint32_t quadCount;      // +0x48
  float boundsCenter[3];   // +0x4C
  float boundsRadius;      // +0x58
  float boxMin[3];         // +0x5C: node bounding box (`GetObjectBoundingBox`, 0x437d60)
  float boxMax[3];         // +0x68
  uint8_t unk74[0xC];
  float restOffset[3];     // +0x80
};
struct VertexDisk {
  float x, y, z, nx, ny, nz, w;
  uint32_t color;
};
struct TriangleDisk {
  uint16_t v[3];
  uint8_t uv[6];
  uint32_t texture;
  float normal[3];
};
struct QuadDisk {
  uint16_t v[4];
  uint8_t uv[8];
  uint32_t texture;
  float normal[3];
};
struct MaterialDisk {
  char name[0x14];
  uint32_t nodeCount;   // +0x14
  uint32_t idsOffset;   // +0x18, relative to the start of the material table
};
#pragma pack(pop)
static_assert(sizeof(NodeDisk) == 0x8C);
static_assert(offsetof(NodeDisk, id) == 0x08);
static_assert(offsetof(NodeDisk, name) == 0x10);
static_assert(offsetof(NodeDisk, pivot) == 0x24);
static_assert(offsetof(NodeDisk, parentId) == 0x30);
static_assert(offsetof(NodeDisk, vertexCount) == 0x40);
static_assert(offsetof(NodeDisk, boundsCenter) == 0x4C);
static_assert(offsetof(NodeDisk, boxMin) == 0x5C);
static_assert(offsetof(NodeDisk, boxMax) == 0x68);
static_assert(offsetof(NodeDisk, restOffset) == 0x80);
static_assert(sizeof(VertexDisk) == 0x20);
static_assert(sizeof(TriangleDisk) == 0x1C);
static_assert(offsetof(TriangleDisk, texture) == 0x0C);
static_assert(sizeof(QuadDisk) == 0x20);
static_assert(offsetof(QuadDisk, texture) == 0x10);
static_assert(sizeof(MaterialDisk) == 0x1C);

constexpr size_t kEntrySize = 0x50;
constexpr size_t kLightSize = 0x130;
constexpr size_t kCameraSize = 0x34;

// Root node fields (offsets from the start of the root node).
constexpr uint64_t kRootTopId = 0xB4;
constexpr uint64_t kRootMinBrightness = 0xB8;
constexpr uint64_t kRootTriangleCount = 0xBC;
constexpr uint64_t kRootQuadCount = 0xC0;
constexpr uint64_t kRootVertexCount = 0xC4;
constexpr uint64_t kRootTextureCount = 0xD0;
constexpr uint64_t kRootCameraCount = 0xDC;  // "table E": `FindSceneCameraByName` bounds its search with it
constexpr uint64_t kRootNodeCount = 0xE0;
constexpr uint64_t kRootMaterialCount = 0xE4;
constexpr uint64_t kRootLightCount = 0xF0;  // `Parse3DOScene` copies it to +0xE8
constexpr uint64_t kRootTouchSphereCount = 0xF4;
constexpr uint64_t kRootTouchSpheres = 0xF8;
constexpr uint64_t kRootShadowRadius = 0x104;  // first touch sphere radius, read even without spheres (`LoadPersoModel`: shadow scale)

// Node flag bits handled at load time.
constexpr uint32_t kFlagSmall = 0x1000;
constexpr uint32_t kFlagAdjust = 0x20000000;

std::optional<uint32_t> readU32(std::span<const uint8_t> data, uint64_t offset) {
  if (offset + 4 > data.size()) return std::nullopt;
  uint32_t v;
  std::memcpy(&v, data.data() + offset, 4);
  return v;
}

template <size_t N>
std::string cString(const char (&field)[N]) {
  size_t len = 0;
  while (len < N && field[len] != '\0') ++len;
  return std::string(field, len);
}

float readF32(std::span<const uint8_t> data, size_t offset) {
  float v;
  std::memcpy(&v, data.data() + offset, 4);
  return v;
}

std::string cStringAt(std::span<const uint8_t> data, size_t offset, size_t maxLength) {
  size_t len = 0;
  while (len < maxLength && data[offset + len] != 0) ++len;
  return std::string(reinterpret_cast<const char*>(data.data() + offset), len);
}

// The twenty exact node names of the `AAPKAYL` patch (0x4c8534 to 0x4c8608 in `Runtime.exe`).
constexpr std::array<std::string_view, 20> kAapkaylNodeNames = {
    "eclair c01",  "eclair c02",  "eclair c03",  "cent ext",   "cent int",   "cent med",  "lum fx1",
    "lum fx2",     "lum fx3",     "lum ext",     "eclair c010", "eclair c020", "eclair c030", "cent ext0",
    "cent int0",   "cent med0",   "lum fx10",    "lum fx20",   "lum fx30",   "lum ext0"};

}  // namespace

// `ComputeDirectionVector` (0x493c30); the bounding box below is `AllocateObjectLight` (0x48dea0).
// The original computes in x87 extended precision before storing floats; `double` approximates it.
static void computeDirection(Light& light) {
  const double dx = double{light.base[0]} - double{light.center[0]};
  const double dy = double{light.base[1]} - double{light.center[1]};
  const double dz = double{light.base[2]} - double{light.center[2]};
  const double length = std::sqrt(dz * dz + dy * dy + dx * dx);
  light.direction[0] = static_cast<float>(dx / length);
  light.direction[1] = static_cast<float>(dy / length);
  light.direction[2] = static_cast<float>(dz / length);
  light.outerRadiusSquared = light.outerRadius * light.outerRadius;
  light.innerRadiusSquared = light.innerRadius * light.innerRadius;
}

void Light::bounds(float outMin[3], float outMax[3]) const {
  for (int k = 0; k < 3; ++k) outMin[k] = outMax[k] = center[k];
  const float* points[5] = {base, direction, corners[1], corners[2], corners[3]};
  for (const float* p : points) {
    for (int k = 0; k < 3; ++k) {
      if (p[k] < outMin[k]) outMin[k] = p[k];
      if (outMax[k] < p[k]) outMax[k] = p[k];
    }
  }
}

bool isAapkaylPath(std::string_view path) {
  constexpr std::string_view kPath = "MESHES\\DECORS\\AAPKAYL.3DO";
  if (path.size() != kPath.size()) return false;
  for (size_t i = 0; i < path.size(); ++i) {
    const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; };
    if (lower(path[i]) != lower(kPath[i])) return false;
  }
  return true;
}

std::vector<int> aapkaylHiddenNodes(const ThreeDoModel& model) {
  std::vector<int> hidden;
  for (size_t i = 0; i < model.nodes.size(); ++i) {
    if (std::find(kAapkaylNodeNames.begin(), kAapkaylNodeNames.end(), model.nodes[i].name) !=
        kAapkaylNodeNames.end()) {
      hidden.push_back(static_cast<int>(i));
    }
  }
  return hidden;
}

Result<std::vector<TextureDescriptor>> parseTextureTable(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0044df10);  // Parse3DOScene (header and texture table only)

  const auto magic = readU32(file, 0);
  if (!magic || *magic != kThreeDoMagic) return fail("3DO: bad file type");

  const auto version = readU32(file, 4);
  if (!version || *version != kThreeDoVersion) {
    return fail("3DO: bad version number (" + std::to_string(version.value_or(0)) + ") need " +
                std::to_string(kThreeDoVersion));
  }

  const auto root = readU32(file, 8);
  const auto table = readU32(file, 0x0C);
  if (!root || !table) return fail("3DO: truncated header");

  const auto count = readU32(file, uint64_t{*root} + kRootTextureCount);
  if (!count) return fail("3DO: root node outside the file");

  std::vector<TextureDescriptor> entries;
  if (*count == 0) return entries;  // the original then leaves the texture table zeroed

  if (uint64_t{*table} + uint64_t{*count} * kEntrySize > file.size()) {
    return fail("3DO: texture table outside the file");
  }

  entries.reserve(*count);
  for (uint32_t i = 0; i < *count; ++i) {
    TextureEntryDisk disk;
    std::memcpy(&disk, file.data() + *table + size_t{i} * kEntrySize, kEntrySize);

    if (disk.formatCode < 1 || disk.formatCode > 8) {
      return fail("3DO: texture " + std::to_string(i) + ": format code " +
                  std::to_string(disk.formatCode) + " outside 1..8");
    }
    if (disk.width == 0 || disk.height == 0 || disk.width > 256 || disk.height > 256) {
      return fail("3DO: texture " + std::to_string(i) + ": invalid dimensions");
    }

    TextureDescriptor d;
    d.name = cString(disk.name);
    d.textureName = cString(disk.textureName);
    d.paletteName = cString(disk.paletteName);
    d.dataSize = disk.dataSize;
    d.formatCode = disk.formatCode;
    d.width = disk.width;
    d.height = disk.height;
    entries.push_back(std::move(d));
  }
  return entries;
}

// Whether a table of `count` records of `stride` bytes at `offset` fits in the file.
static bool fits(size_t fileSize, uint64_t offset, uint64_t count, uint64_t stride) {
  return offset + count * stride <= fileSize;
}

Result<ThreeDoModel> parseThreeDo(std::span<const uint8_t> file) {
  ORIG_ADDR(0x0044df10);  // Parse3DOScene

  auto textures = parseTextureTable(file);  // also checks magic and version
  if (!textures) return fail(textures.error());

  const uint64_t root = *readU32(file, 8);
  const uint64_t vertexTable = readU32(file, 0x10).value_or(0);
  const uint64_t triangleTable = readU32(file, 0x14).value_or(0);
  const uint64_t quadTable = readU32(file, 0x18).value_or(0);
  const uint64_t nodeTable = readU32(file, 0x1C).value_or(0);
  const uint64_t materialTable = readU32(file, 0x20).value_or(0);

  auto rootField = [&](uint64_t field) { return readU32(file, root + field); };
  const auto topId = rootField(kRootTopId);
  const auto brightness = rootField(kRootMinBrightness);
  const auto triangleCount = rootField(kRootTriangleCount);
  const auto quadCount = rootField(kRootQuadCount);
  const auto vertexCount = rootField(kRootVertexCount);
  const auto nodeCount = rootField(kRootNodeCount);
  const auto materialCount = rootField(kRootMaterialCount);
  const auto lightCount = rootField(kRootLightCount);
  const auto sphereCount = rootField(kRootTouchSphereCount);
  if (!topId || !brightness || !triangleCount || !quadCount || !vertexCount || !nodeCount ||
      !materialCount || !lightCount || !sphereCount) {
    return fail("3DO: truncated root node");
  }

  static std::atomic<uint64_t> nextSerial{1};
  ThreeDoModel model;
  model.serial = nextSerial.fetch_add(1, std::memory_order_relaxed);
  model.textures = std::move(textures.value());
  std::memcpy(&model.minBrightness, &*brightness, 4);
  model.lightCount = *lightCount;
  if (const auto word104 = rootField(kRootShadowRadius)) std::memcpy(&model.shadowRadius, &*word104, 4);

  // Global vertex, triangle and quad arrays: copies of the disk records.
  if (!fits(file.size(), vertexTable, *vertexCount, sizeof(VertexDisk)) ||
      !fits(file.size(), triangleTable, *triangleCount, sizeof(TriangleDisk)) ||
      !fits(file.size(), quadTable, *quadCount, sizeof(QuadDisk))) {
    return fail("3DO: vertex, triangle or quad table outside the file");
  }
  model.vertices.resize(*vertexCount);
  for (uint32_t i = 0; i < *vertexCount; ++i) {
    VertexDisk d;
    std::memcpy(&d, file.data() + vertexTable + size_t{i} * sizeof(d), sizeof(d));
    model.vertices[i] = {d.x, d.y, d.z, d.nx, d.ny, d.nz, d.w, d.color};
  }
  model.triangles.resize(*triangleCount);
  for (uint32_t i = 0; i < *triangleCount; ++i) {
    TriangleDisk d;
    std::memcpy(&d, file.data() + triangleTable + size_t{i} * sizeof(d), sizeof(d));
    Triangle& t = model.triangles[i];
    for (int k = 0; k < 3; ++k) {
      t.v[k] = d.v[k];
      t.uv[k][0] = d.uv[2 * k];
      t.uv[k][1] = d.uv[2 * k + 1];
      t.normal[k] = d.normal[k];
    }
    t.texture = d.texture;
  }
  model.quads.resize(*quadCount);
  for (uint32_t i = 0; i < *quadCount; ++i) {
    QuadDisk d;
    std::memcpy(&d, file.data() + quadTable + size_t{i} * sizeof(d), sizeof(d));
    Quad& q = model.quads[i];
    for (int k = 0; k < 4; ++k) {
      q.v[k] = d.v[k];
      q.uv[k][0] = d.uv[2 * k];
      q.uv[k][1] = d.uv[2 * k + 1];
    }
    for (int k = 0; k < 3; ++k) q.normal[k] = d.normal[k];
    q.texture = d.texture;
  }

  // Node slices of vertices, triangles and quads follow each other in node order.
  if (!fits(file.size(), nodeTable, *nodeCount, sizeof(NodeDisk))) {
    return fail("3DO: node table outside the file");
  }
  model.nodes.resize(*nodeCount);
  uint64_t vertexSum = 0, triangleSum = 0, quadSum = 0;
  for (uint32_t i = 0; i < *nodeCount; ++i) {
    NodeDisk d;
    std::memcpy(&d, file.data() + nodeTable + size_t{i} * sizeof(d), sizeof(d));
    Node& n = model.nodes[i];
    n.flags = d.flags;
    n.id = d.id;
    n.trackId = d.trackId;
    n.name = cString(d.name);
    std::copy(d.pivot, d.pivot + 3, n.pivot);
    n.parentId = d.parentId;
    n.firstChildId = d.firstChildId;
    n.nextSiblingId = d.nextSiblingId;
    std::copy(d.boundsCenter, d.boundsCenter + 3, n.boundsCenter);
    n.boundsRadius = d.boundsRadius;
    n.flags2 = d.unk04;
    std::copy(d.restOffset, d.restOffset + 3, n.restOffset);
    std::copy(d.boxMin, d.boxMin + 3, n.boxMin);
    std::copy(d.boxMax, d.boxMax + 3, n.boxMax);

    n.vertexStart = static_cast<uint32_t>(vertexSum);
    n.vertexCount = d.vertexCount;
    n.triangleStart = static_cast<uint32_t>(triangleSum);
    n.triangleCount = d.triangleCount;
    n.quadStart = static_cast<uint32_t>(quadSum);
    n.quadCount = d.quadCount;
    vertexSum += d.vertexCount;
    triangleSum += d.triangleCount;
    quadSum += d.quadCount;

    // See Node::sizeFactor.
    n.sizeFactor = (d.flags & kFlagSmall) ? 0.5f : 1.0f;
    n.flagsAfterLoad = d.flags;
    if (d.flags & kFlagAdjust) {
      n.sizeFactor = 0.7f;
      n.flagsAfterLoad = (d.flags | kFlagSmall) & ~uint32_t{0x2000} & ~uint32_t{0x4000};
    }
  }
  if (vertexSum != *vertexCount || triangleSum != *triangleCount || quadSum != *quadCount) {
    return fail("3DO: node counts do not cover the tables");
  }

  // Hierarchy links by id comparison. As in the original, a duplicate id yields the last node found;
  // the 0xFFFFFFFF sentinel matches nothing.
  for (Node& n : model.nodes) {
    for (size_t j = 0; j < model.nodes.size(); ++j) {
      const uint32_t id = model.nodes[j].id;
      if (id == n.parentId) n.parent = static_cast<int>(j);
      if (id == n.firstChildId) n.firstChild = static_cast<int>(j);
      if (id == n.nextSiblingId) n.nextSibling = static_cast<int>(j);
    }
  }

  for (size_t i = 0; i < model.nodes.size(); ++i) {
    if (model.nodes[i].id == *topId) {
      model.topNode = static_cast<int>(i);
      break;
    }
  }
  if (model.topNode < 0) return fail("3DO: Internal Error: no top object found");

  // Each material lists node ids; the last material citing a node wins.
  if (!fits(file.size(), materialTable, *materialCount, sizeof(MaterialDisk))) {
    return fail("3DO: material table outside the file");
  }
  model.materials.resize(*materialCount);
  for (uint32_t i = 0; i < *materialCount; ++i) {
    MaterialDisk d;
    std::memcpy(&d, file.data() + materialTable + size_t{i} * sizeof(d), sizeof(d));
    Material& m = model.materials[i];
    m.name = cString(d.name);
    const uint64_t idsAt = materialTable + d.idsOffset;
    if (!fits(file.size(), idsAt, d.nodeCount, 4)) return fail("3DO: material ids outside the file");
    for (uint32_t k = 0; k < d.nodeCount; ++k) {
      uint32_t id;
      std::memcpy(&id, file.data() + idsAt + size_t{k} * 4, 4);
      m.nodeIds.push_back(id);
      for (Node& n : model.nodes) {
        if (n.id == id) {  // first node with this id
          n.material = static_cast<int>(i);
          break;
        }
      }
    }
  }

  // Touch spheres: 16-byte records inside the root node.
  if (!fits(file.size(), root + kRootTouchSpheres, *sphereCount, sizeof(TouchSphere))) {
    return fail("3DO: touch spheres outside the file");
  }
  model.touchSpheres.resize(*sphereCount);
  if (*sphereCount > 0) {
    std::memcpy(model.touchSpheres.data(), file.data() + root + kRootTouchSpheres,
                size_t{*sphereCount} * sizeof(TouchSphere));
  }

  // `Parse3DOScene` copies root+0xF0 to root+0xE8 and loops on it; each light goes through `ComputeDirectionVector`
  // then `AllocateObjectLight`.
  const uint64_t lightTable = readU32(file, 0x28).value_or(0);
  if (!fits(file.size(), lightTable, *lightCount, kLightSize)) return fail("3DO: light table outside the file");
  model.lights.resize(*lightCount);
  for (uint32_t i = 0; i < *lightCount; ++i) {
    const size_t at = lightTable + size_t{i} * kLightSize;
    Light& l = model.lights[i];
    l.flags = *readU32(file, at);
    l.name = cStringAt(file, at + 0x04, 0x14);
    l.outerRadius = readF32(file, at + 0x18);
    l.innerRadius = readF32(file, at + 0x1C);
    l.intensity = readF32(file, at + 0x20);
    l.extent[0] = readF32(file, at + 0x24);
    l.extent[1] = readF32(file, at + 0x28);
    for (int k = 0; k < 3; ++k) l.color[k] = file[at + 0x2C + k];
    for (int k = 0; k < 3; ++k) {
      l.center[k] = readF32(file, at + 0x30 + 4 * k);
      l.base[k] = readF32(file, at + 0x50 + 4 * k);
      for (int c = 0; c < 4; ++c) l.corners[c][k] = readF32(file, at + 0x70 + 0x20 * c + 4 * k);
    }
    computeDirection(l);
  }

  // Named cameras ("table E"), present only when the root+0xDC count is not zero.
  const auto cameraCount = rootField(kRootCameraCount);
  if (!cameraCount) return fail("3DO: truncated root node");
  const uint64_t cameraTable = readU32(file, 0x24).value_or(0);
  if (!fits(file.size(), cameraTable, *cameraCount, kCameraSize)) return fail("3DO: camera table outside the file");
  model.cameras.resize(*cameraCount);
  for (uint32_t i = 0; i < *cameraCount; ++i) {
    const size_t at = cameraTable + size_t{i} * kCameraSize;
    SceneCamera& c = model.cameras[i];
    c.name = cStringAt(file, at, 0x10);
    c.word10 = *readU32(file, at + 0x10);
    for (int k = 0; k < 3; ++k) {
      c.position[k] = readF32(file, at + 0x14 + 4 * k);
      c.target[k] = readF32(file, at + 0x20 + 4 * k);
    }
    c.roll = readF32(file, at + 0x2C);
    c.fov = readF32(file, at + 0x30);
  }
  return model;
}

}  // namespace omikron::formats

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "core/game_files.h"
#include "formats/three_do.h"
#include "game/projectile_nodes.h"
#include "game/scene_graph.h"
#include "game/scene_nodes.h"
#include "game/scene_slots.h"
#include "render/cpu_pipeline.h"
#include "render/draw_list.h"

using namespace omikron;
using namespace omikron::render;

namespace {

// A model with one top-level node, one triangle, pivot at the origin.
std::shared_ptr<formats::ThreeDoModel> oneTriangle(float z) {
  auto m = std::make_shared<formats::ThreeDoModel>();
  formats::TextureDescriptor d;
  d.width = d.height = 64;
  d.formatCode = 4;
  m->textures.push_back(d);
  for (int k = 0; k < 3; ++k) {
    formats::Vertex v;
    v.x = k == 1 ? 100.0f : 0.0f;
    v.y = k == 2 ? 100.0f : 0.0f;
    v.z = z;
    v.color = 0x00FFFFFF;
    m->vertices.push_back(v);
  }
  formats::Triangle t;
  t.v[0] = 0; t.v[1] = 2; t.v[2] = 1;  // front-facing winding on screen (y down)
  t.uv[1][0] = 64;
  t.uv[2][1] = 64;
  t.texture = 0;
  m->triangles.push_back(t);
  formats::Node n;
  n.id = 1;
  n.name = "T";
  n.parent = -1;
  n.vertexStart = 0; n.vertexCount = 3;
  n.triangleStart = 0; n.triangleCount = 1;
  n.boundsRadius = 200.0f;
  m->nodes.push_back(n);
  m->topNode = 0;
  return m;
}

SceneView lookAlongZ() {
  SceneView v;
  v.cameraPosition[0] = v.cameraPosition[1] = v.cameraPosition[2] = 0;
  v.cameraTarget[0] = 0; v.cameraTarget[1] = 0; v.cameraTarget[2] = 1000;
  v.fov = 90;
  v.setClipDistances(7874.0157f);
  return v;
}

}  // namespace

TEST_CASE("CPU pipeline: a triangle in front of the camera is projected, bucketed and oriented") {
  const auto model = oneTriangle(500.0f);
  game::SceneNodeTree tree(model);
  SceneRasterList list(lookAlongZ(), PipelineSettings{});
  list.submitScene(tree, 0, *model, std::vector<uint16_t>{5});
  REQUIRE(list.triangles().size() == 1);
  const QueuedTriangle& t = list.triangles()[0];
  // z = 500: rhw = 1/500; vertex (0,0) at the window center, (100, 0) offset by 100 / 500 x X scale (640 / tan 45° = 640;
  // Y: 360 x 4/3 = 480).
  CHECK(t.corner[0].rhw == doctest::Approx(1.0f / 500.0f).epsilon(1e-6));
  CHECK(t.corner[0].sx == doctest::Approx(640.0f).epsilon(1e-4));
  CHECK(t.corner[0].sy == doctest::Approx(360.0f).epsilon(1e-4));
  // Only the sign of x matters for orientation: the camera looks along +Z, world x maps to screen right with the original's
  // view matrix.
  CHECK(std::fabs(t.corner[2].sx - 640.0f) == doctest::Approx(128.0f).epsilon(1e-3));
  CHECK(std::fabs(t.corner[1].sy - 360.0f) == doctest::Approx(96.0f).epsilon(1e-3));
  CHECK(t.material == 5);
  // 500 is under a quarter of the far distance (1968): "near" bucket 0x80 with page 5.
  CHECK(t.flags == (0x80u | 5u));
  CHECK(t.alphaMax == 255);
  CHECK(list.usedBuckets() == std::vector<uint32_t>{0x85});
}

TEST_CASE("CPU pipeline: a triangle behind the camera is rejected, one straddling the near plane is clipped") {
  {
    const auto model = oneTriangle(-300.0f);
    game::SceneNodeTree tree(model);
    SceneRasterList list(lookAlongZ(), PipelineSettings{});
    list.submitScene(tree, 0, *model, std::vector<uint16_t>{0});
    CHECK(list.triangles().empty());
  }
  {
    // Vertices at z = -300 (behind) and 500: move one behind so the triangle straddles the plane.
    auto model = oneTriangle(500.0f);
    auto m = std::make_shared<formats::ThreeDoModel>(*model);
    m->vertices[2].z = -200.0f;  // one vertex behind
    game::SceneNodeTree tree(m);
    SceneRasterList list(lookAlongZ(), PipelineSettings{});
    list.submitScene(tree, 0, *m, std::vector<uint16_t>{0});
    CHECK(list.stats.trianglesClipped == 1);
    REQUIRE(!list.triangles().empty());
    for (const QueuedTriangle& t : list.triangles())
      for (const QueuedCorner& c : t.corner) CHECK(c.z >= 2.0f - 1e-4f);
  }
}

// `SubmitMeshGeometry`: the node U scroll (0x01000000) is added to a quad's UVs BEFORE the near-plane test (a clipped quad
// scrolls too: the sky at the zenith), while a clipped triangle does not scroll (scroll is only added in the unclipped branch).
TEST_CASE("CPU pipeline: a quad clipped by the near plane scrolls like a whole quad, a clipped triangle does not") {
  const auto quadModel = [](float lastZ) {
    auto m = std::make_shared<formats::ThreeDoModel>(*oneTriangle(500.0f));
    formats::Vertex v;
    v.x = 0; v.y = 100; v.z = lastZ; v.color = 0x00FFFFFF;
    m->vertices.push_back(v);
    m->vertices[0].z = m->vertices[1].z = 500.0f;
    m->vertices[2].x = 100; m->vertices[2].y = 100; m->vertices[2].z = lastZ;
    m->triangles.clear();
    formats::Quad q;
    q.v[0] = 0; q.v[1] = 3; q.v[2] = 2; q.v[3] = 1;  // front-facing winding on screen
    q.uv[1][1] = 64; q.uv[2][0] = 64; q.uv[2][1] = 64; q.uv[3][0] = 64;
    q.texture = 0;
    m->quads.push_back(q);
    m->nodes[0].triangleCount = 0;
    m->nodes[0].vertexCount = 4;
    m->nodes[0].quadStart = 0;
    m->nodes[0].quadCount = 1;
    m->nodes[0].flagsAfterLoad = 0x01000000;  // U scroll
    return m;
  };
  PipelineSettings settings;
  settings.scrollU = 0.25f;
  const auto minU = [&](float lastZ, bool scroll) {
    auto m = quadModel(lastZ);
    if (!scroll) m->nodes[0].flagsAfterLoad = 0;
    game::SceneNodeTree tree(m);
    SceneRasterList list(lookAlongZ(), settings);
    list.submitScene(tree, 0, *m, std::vector<uint16_t>{0});
    REQUIRE(!list.triangles().empty());
    float lowest = 1e9f;
    for (const QueuedTriangle& t : list.triangles())
      for (const QueuedCorner& c : t.corner) lowest = std::min(lowest, c.u);
    return std::make_pair(lowest, list.stats.trianglesClipped);
  };
  const auto whole = minU(500.0f, true);
  CHECK(whole.second == 0);
  CHECK(whole.first == doctest::Approx(0.25f));
  const auto clipped = minU(-200.0f, true);  // two vertices behind: the quad is clipped
  CHECK(clipped.second > 0);
  CHECK(clipped.first == doctest::Approx(0.25f));  // clipped UVs start from the shifted UVs: never below the scroll
  const auto still = minU(-200.0f, false);
  CHECK(still.first == doctest::Approx(0.0f));
}

// Comparison with a frame of the original (session 6 frame 400, area 118): OMIKRON_GAME_DIR and OMIKRON_RENDER_FRAME (exported TSV).
TEST_CASE("CPU pipeline: area 118 decor matches session 6 frame 400") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  const char* framePath = std::getenv("OMIKRON_RENDER_FRAME");
  if (!gameDir || !framePath) {
    MESSAGE("OMIKRON_GAME_DIR or OMIKRON_RENDER_FRAME not set: comparison skipped");
    return;
  }
  std::ifstream in(framePath);
  REQUIRE(in.good());
  SceneView view;
  struct Draw { int tex = 0; std::vector<std::array<float, 3>> verts; std::vector<uint32_t> diffuse; std::vector<std::array<float, 2>> uvs; };
  std::vector<Draw> draws;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ss(line);
    std::string tag;
    std::getline(ss, tag, '\t');
    if (tag == "CAM") {
      float cam[8];
      for (float& v : cam) { std::string s; std::getline(ss, s, '\t'); v = std::stof(s); }
      view.cameraPosition[0] = cam[0]; view.cameraPosition[1] = cam[1]; view.cameraPosition[2] = cam[2];
      view.cameraTarget[0] = cam[3]; view.cameraTarget[1] = cam[4]; view.cameraTarget[2] = cam[5];
      view.roll = cam[6]; view.fov = cam[7];
    } else if (tag == "DRAW") {
      draws.emplace_back();
      std::string s;
      std::getline(ss, s, '\t'); std::getline(ss, s, '\t'); draws.back().tex = std::stoi(s);
    } else if (tag == "V") {
      std::string a, b, c, d, e, g;
      std::getline(ss, a, '\t'); std::getline(ss, b, '\t'); std::getline(ss, c, '\t'); std::getline(ss, d, '\t'); std::getline(ss, e, '\t'); std::getline(ss, g, '\t');
      draws.back().uvs.push_back({std::stof(e), std::stof(g)});
      draws.back().verts.push_back({std::stof(a), std::stof(b), std::stof(c)});
      draws.back().diffuse.push_back(static_cast<uint32_t>(std::stoul(d)));
    }
  }
  REQUIRE(!draws.empty());
  const GameFiles files(gameDir);
  game::GameSceneSource source(files);
  game::GameDecorSource decors(files);
  const uint32_t areaId = static_cast<uint32_t>(std::getenv("OMIKRON_RENDER_AREA") ? std::atoi(std::getenv("OMIKRON_RENDER_AREA")) : 118);
  auto area = source.area(areaId);
  REQUIRE(area.ok());
  auto model = decors.decor(area.value()->decor + ".3DO");
  REQUIRE(model.ok());
  if (const char* fov = std::getenv("OMIKRON_RENDER_FOV")) view.fov = static_cast<float>(std::atof(fov));
  view.setClipDistances(7874.0157f);
  view.nearClip = 2.0f;
  game::SceneNodeTree tree(model.value());
  PipelineSettings settings;
  settings.colorMax = 0xFFFFFF;
  // Start phase of the animated color wave: a per-load constant in the original (a heap address), read off the frame.
  if (const char* wb = std::getenv("OMIKRON_RENDER_WAVE_BASE")) settings.waveBase = std::atoi(wb);
  // Areas with `renderByte = 1`: `UpdateAreaSlotObjectColors` writes gray v (minimum) and v + 127 (maximum), v following game
  // time (read off the frame).
  if (const char* lo = std::getenv("OMIKRON_RENDER_COLOR_MIN")) settings.colorMin = static_cast<uint32_t>(std::strtoul(lo, nullptr, 0));
  if (const char* hi = std::getenv("OMIKRON_RENDER_COLOR_MAX")) settings.colorMax = static_cast<uint32_t>(std::strtoul(hi, nullptr, 0));
  SceneRasterList list(view, settings);
  std::vector<uint16_t> materials(model.value()->textures.size());
  for (size_t i = 0; i < materials.size(); ++i) materials[i] = static_cast<uint16_t>(i);
  list.submitScene(tree, 0, *model.value(), materials);
  MESSAGE("area " << areaId << " decor " << area.value()->decor << ": " << list.stats.objectsConsidered << " objects, "
                  << list.stats.objectsVisible << " visible, " << list.stats.trianglesQueued << " triangles queued ("
                  << list.stats.trianglesClipped << " clipped)");

  // The original's triangles, indexed by the 1-pixel cell of their first vertex. An engine triangle is "found" if, in the same
  // or a neighboring cell, an original triangle has all three vertices within 0.05 pixel and 0.01 % depth.
  struct Tri { float x[3], y[3], z[3], u[3], v[3]; uint32_t diffuse[3]; };
  std::map<std::pair<long, long>, std::vector<Tri>> grid;
  size_t theirCount = 0;
  for (const Draw& d : draws)
    for (size_t i = 0; i + 2 < d.verts.size(); i += 3) {
      Tri t;
      for (size_t k = 0; k < 3; ++k) { t.x[k] = d.verts[i + k][0]; t.y[k] = d.verts[i + k][1]; t.z[k] = 1.0f / d.verts[i + k][2]; t.u[k] = d.uvs[i + k][0]; t.v[k] = d.uvs[i + k][1]; t.diffuse[k] = d.diffuse[i + k]; }
      grid[{std::lround(std::floor(t.x[0])), std::lround(std::floor(t.y[0]))}].push_back(t);
      ++theirCount;
    }
  size_t common = 0, missing = 0, shown = 0;
  std::map<int, size_t> missingByNode;
  size_t uvMismatch = 0, colorMismatch = 0, alphaMismatch = 0, specularMismatch = 0;
  std::vector<std::pair<uint32_t, uint32_t>> colorSamples;
  std::map<int, size_t> colorByNode;
  uint32_t theirMin = 0xFFFFFFFF, theirMax = 0;
  double worstXY = 0, worstZ = 0;
  DrawListSettings dls;
  dls.screenWidth = 1280;
  const std::vector<DrawBatch> batches = buildDrawBatches(list, view, dls);
  // Engine triangles in draw order; the source node comes from the bucket walk order.
  std::vector<int> nodeOf;
  for (const uint32_t bucket : list.usedBuckets())
    for (const int idx : list.bucket(bucket)) nodeOf.push_back(list.triangles()[static_cast<size_t>(idx)].node);
  const auto lookup = [&](const DrawVertex* q, double* outXY, double* outZ) -> const Tri* {
    const Tri* best = nullptr;
    bool bestSame = false;
    const long cx = std::lround(std::floor(q[0].x)), cy = std::lround(std::floor(q[0].y));
    for (long dx = -1; dx <= 1 && !bestSame; ++dx)
      for (long dy = -1; dy <= 1 && !bestSame; ++dy) {
        const auto it = grid.find({cx + dx, cy + dy});
        if (it == grid.end()) continue;
        for (const Tri& t : it->second) {
          double exy = 0, ez = 0;
          for (int k = 0; k < 3; ++k) {
            exy = std::max({exy, std::fabs(static_cast<double>(q[k].x) - t.x[k]), std::fabs(static_cast<double>(q[k].y) - t.y[k])});
            ez = std::max(ez, std::fabs(static_cast<double>(q[k].viewZ) - t.z[k]) / t.z[k]);
          }
          if (!(exy < 0.05 && ez < 1e-4)) continue;
          bool same = true;
          for (int k = 0; k < 3; ++k) same = same && (q[k].diffuse & 0xFFFFFF) == (t.diffuse[k] & 0xFFFFFF);
          if (!best || (same && !bestSame)) { best = &t; bestSame = same; *outXY = exy; *outZ = ez; }
          if (bestSame) break;
        }
      }
    return best;
  };
  size_t triIndex = 0;
  for (const DrawBatch& batch : batches) {
    for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3, ++triIndex) {
      const DrawVertex* q = &batch.vertices[i];
      const int node = nodeOf[triIndex];
      double bestXY = 0, bestZ = 0;
      const Tri* best = lookup(q, &bestXY, &bestZ);
      const bool found = best != nullptr;
      if (found) {
        const Tri& t = *best;
        worstXY = std::max(worstXY, bestXY);
        worstZ = std::max(worstZ, bestZ);
        for (int k = 0; k < 3; ++k) {
          if (std::fabs(q[k].u - t.u[k]) > 1e-6 || std::fabs(q[k].v - t.v[k]) > 1e-6) ++uvMismatch;
          if ((q[k].diffuse >> 24) != (t.diffuse[k] >> 24)) ++alphaMismatch;
          if (q[k].specular != 0) ++specularMismatch;
          if ((q[k].diffuse & 0xFFFFFF) != (t.diffuse[k] & 0xFFFFFF)) {
            ++colorMismatch;
            ++colorByNode[node];
            if (colorSamples.size() < 60 && !(tree.node(node).flags & 0x8000000)) colorSamples.push_back({q[k].source, t.diffuse[k]});
          }
          theirMin = std::min(theirMin, t.diffuse[k] & 0xFFFFFFu);
          theirMax = std::max(theirMax, t.diffuse[k] & 0xFFFFFFu);
        }
      }
      if (found) ++common;
      else {
        ++missing;
        ++missingByNode[node];
        if (shown++ < 5) MESSAGE("not found: (" << q[0].x << "," << q[0].y << "," << q[0].viewZ << ") (" << q[1].x << "," << q[1].y << "," << q[1].viewZ << ") (" << q[2].x << "," << q[2].y << "," << q[2].viewZ << ") bucket " << batch.bucket);
      }
    }
  }
  MESSAGE("alpha differs: " << alphaMismatch << " vertices; nonzero specular: " << specularMismatch << "; engine draws: " << batches.size());
  // Animated colors (flag 0x08000000): in the original the wave starts from a heap address; for each node, find the phase
  // (0 to 31) that gives back its colors.
  {
    std::map<int, std::pair<int, size_t>> bestPhase;  // node -> (phase, mismatches)
    std::map<int, size_t> verticesOf;
    for (int phase = 0; phase < 32; ++phase) {
      PipelineSettings ps = settings;
      ps.envMapAngle = static_cast<float>(phase * 4);
      SceneRasterList animatedList(view, ps);
      game::SceneNodeTree animatedTree(model.value());
      animatedList.submitScene(animatedTree, 0, *model.value(), materials);
      const std::vector<DrawBatch> animatedBatches = buildDrawBatches(animatedList, view, dls);
      std::vector<int> animatedNodes;
      for (const uint32_t bucket : animatedList.usedBuckets())
        for (const int idx : animatedList.bucket(bucket)) animatedNodes.push_back(animatedList.triangles()[static_cast<size_t>(idx)].node);
      std::map<int, size_t> wrong;
      size_t ti = 0;
      for (const DrawBatch& batch : animatedBatches)
        for (size_t i = 0; i + 2 < batch.vertices.size(); i += 3, ++ti) {
          const int node = animatedNodes[ti];
          if (!(animatedTree.node(node).flags & 0x8000000)) continue;
          double a = 0, b = 0;
          const Tri* t = lookup(&batch.vertices[i], &a, &b);
          if (!t) continue;
          verticesOf[node] += 3;
          for (int k = 0; k < 3; ++k)
            if ((batch.vertices[i + static_cast<size_t>(k)].diffuse & 0xFFFFFF) != (t->diffuse[k] & 0xFFFFFF)) ++wrong[node];
        }
      for (const auto& [node, count] : wrong) {
        auto it = bestPhase.find(node);
        if (it == bestPhase.end() || count < it->second.second) bestPhase[node] = {phase, count};
      }
      for (const auto& [node, v] : verticesOf)
        if (!wrong.count(node)) bestPhase[node] = {phase, 0};
    }
    std::set<int> phases;
    for (const auto& [node, pr] : bestPhase) phases.insert(pr.first);
    MESSAGE("  animated colors: " << phases.size() << " distinct start phase(s) for " << bestPhase.size()
                                   << " nodes (one expected: the wave advances 2 per model vertex from a single origin)");
    CHECK(phases.size() == 1);
    for (const auto& [node, pr] : bestPhase) {
      const auto& sn = model.value()->nodes[static_cast<size_t>(node)];
      MESSAGE("  animated colors: node \"" << tree.node(node).name << "\": best phase " << pr.first << " (2 x first vertex index "
                                         << 2 * sn.vertexStart << ": constant " << ((pr.first - 2 * static_cast<int>(sn.vertexStart)) & 0x1f)
                                         << "), " << pr.second << " vertices off out of " << verticesOf[node]);
      // The wave (same value on all three channels, +2 per vertex) is exact; only the start phase, an original heap address,
      // is per node.
      CHECK(pr.second == 0);
    }
  }
  for (const auto& [node, count] : missingByNode) {
    const auto& sn = tree.node(node);
    MESSAGE("  node " << node << " \"" << sn.name << "\" flags " << std::hex << sn.flags << std::dec << ": " << count << " triangles not found");
  }
  for (const auto& [mineColor, theirColor] : colorSamples) { char b[64]; std::snprintf(b, sizeof b, "  color: engine %08x original %08x", mineColor, theirColor); MESSAGE(b); }
  {
    std::vector<std::pair<size_t, int>> order;
    for (const auto& [node, count] : colorByNode) order.push_back({count, node});
    std::sort(order.rbegin(), order.rend());
    for (size_t i = 0; i < std::min<size_t>(order.size(), 12); ++i) {
      const auto& sn = tree.node(order[i].second);
      { char fb[16]; std::snprintf(fb, sizeof fb, "%08x", sn.flags); MESSAGE("  colors: node " << order[i].second << " \"" << sn.name << "\" flags " << fb << ": " << order[i].first << " vertices, "
                                                                                       << colorByNode.size() << " nodes in all"); }
    }
  }
  MESSAGE("original colors: min " << std::hex << theirMin << " max " << theirMax << std::dec);
  MESSAGE("found triangle vertices: UV differs " << uvMismatch << ", color differs " << colorMismatch << " (out of " << common * 3 << ")");
  MESSAGE("original: " << theirCount << " triangles; engine: " << triIndex << "; found (0.05 px, 0.01 % depth): " << common
                       << "; not found: " << missing << "; worst gap " << worstXY << " px and " << worstZ << " relative depth");
  // The 219 triangles the frame does not confirm come from three nodes moved by sequence scripts at that moment (two doors, a
  // freighter): their rest position is not theirs. The rest of the decor (9135 triangles) is found, far-fade alpha included.
  CHECK(common >= 9000);
  CHECK(common * 100 >= list.stats.trianglesQueued * 97);
  CHECK(worstXY < 0.01);
  CHECK(worstZ < 1e-5);
  CHECK(alphaMismatch == 0);
  CHECK(specularMismatch == 0);
  CHECK(missingByNode.size() <= 3);
  // Apart from the script-moved doors, every decor color is the original's.
  if (std::getenv("OMIKRON_RENDER_WAVE_BASE")) CHECK(colorMismatch <= 18);
}

#include "render/bucket_state.h"

TEST_CASE("Buckets: Direct3D states follow the SubmitGeometryBatch recipe") {
  const BucketState opaque = bucketState(0x05);
  CHECK(opaque.blend == BlendMode::Opaque);
  CHECK(opaque.depthWrite);
  CHECK(opaque.fog);
  CHECK_FALSE(opaque.alphaTest);
  // Near (0x80): no fog.
  CHECK_FALSE(bucketState(0x85).fog);
  // Color key: alpha test and ALPHAOP = MODULATE.
  const BucketState keyed = bucketState(0x405);
  CHECK(keyed.alphaTest);
  CHECK(keyed.textureAlpha);
  CHECK(keyed.blend == BlendMode::Opaque);
  // Far fade: alpha blend, Z written, fog kept.
  const BucketState fade = bucketState(0x1005);
  CHECK(fade.blend == BlendMode::Alpha);
  CHECK(fade.depthWrite);
  CHECK(fade.fog);
  // Extended fog (0x800): distances doubled; with 0x800 the bucket counts as a fade (without 0x1000).
  CHECK(bucketState(0x805).fogScale == 2.0f);
  CHECK(bucketState(0x805).blend == BlendMode::Alpha);
  // Transparent, additive, subtractive: Z not written, no fog.
  CHECK(bucketState(0x2005).blend == BlendMode::Alpha);
  CHECK_FALSE(bucketState(0x2005).depthWrite);
  CHECK_FALSE(bucketState(0x2005).fog);
  CHECK(bucketState(0x2105).blend == BlendMode::Additive);
  CHECK(bucketState(0x2205).blend == BlendMode::Subtractive);
  CHECK(bucketState(0x45).secondTexture);
  // A device without table fog: no hardware fog.
  CHECK_FALSE(bucketState(0x05, true, false).fog);
}

TEST_CASE("TMPDUMP3") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir || !std::getenv("DUMP_NODE")) return;
  const GameFiles files(gameDir);
  game::GameDecorSource decors(files);
  auto model = decors.decor("JAUNPUR.3DO");
  REQUIRE(model.ok());
  const auto& m = *model.value();
  for (const auto& n : m.nodes) {
    if (n.name != std::getenv("DUMP_NODE")) continue;
    std::map<uint32_t, int> hist;
    for (uint32_t v = 0; v < n.vertexCount; ++v) ++hist[m.vertices[n.vertexStart + v].color];
    char b[200];
    std::snprintf(b, sizeof b, "node %s: %u vertices, %zu distinct colors, flags2 %08x", n.name.c_str(), n.vertexCount, hist.size(), n.flags2);
    MESSAGE(b);
    int shown = 0;
    for (const auto& [c, k] : hist) {
      if (shown++ > 8) break;
      std::snprintf(b, sizeof b, "  %08x x%d", c, k);
      MESSAGE(b);
    }
  }
}

TEST_CASE("TMPDUMP4") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir || !std::getenv("DUMP_LIGHTS")) return;
  const GameFiles files(gameDir);
  game::GameDecorSource decors(files);
  auto model = decors.decor("JAUNPUR.3DO");
  REQUIRE(model.ok());
  const auto& m = *model.value();
  char b[400];
  std::snprintf(b, sizeof b, "%zu lights, minBrightness %f", m.lights.size(), m.minBrightness);
  MESSAGE(b);
  for (size_t i = 0; i < std::min<size_t>(m.lights.size(), 12); ++i) {
    const auto& l = m.lights[i];
    std::snprintf(b, sizeof b, "L%zu %s flags %08x outer %.1f inner %.1f inten %.3f col %d,%d,%d center %.1f,%.1f,%.1f base %.1f,%.1f,%.1f dir %.2f,%.2f,%.2f", i, l.name.c_str(), l.flags, l.outerRadius, l.innerRadius, l.intensity, l.color[0], l.color[1], l.color[2], l.center[0], l.center[1], l.center[2], l.base[0], l.base[1], l.base[2], l.direction[0], l.direction[1], l.direction[2]);
    MESSAGE(b);
  }
  for (const auto& n : m.nodes)
    if (n.name == "Jardin01" || n.name == "Sol20") {
      std::snprintf(b, sizeof b, "node %s pivot %.1f,%.1f,%.1f bounds center %.1f,%.1f,%.1f r %.1f", n.name.c_str(), n.pivot[0], n.pivot[1], n.pivot[2], n.boundsCenter[0], n.boundsCenter[1], n.boundsCenter[2], n.boundsRadius);
      MESSAGE(b);
    }
}

TEST_CASE("CPU pipeline: a lit object gets the ambient color then the scene lights") {
  auto model = oneTriangle(500.0f);
  auto m = std::make_shared<formats::ThreeDoModel>(*model);
  for (formats::Vertex& v : m->vertices) {
    v.color = 0x00102030;  // the model color: ignored by a lit object
    v.nx = 0; v.ny = 0; v.nz = -1;  // the normal faces the camera (world frame: -Z)
  }
  formats::Light l;
  l.flags = 2;
  l.outerRadius = 5000; l.innerRadius = 2000;
  l.outerRadiusSquared = 25000000; l.innerRadiusSquared = 4000000;
  l.intensity = 1.5f;
  l.color[0] = 40; l.color[1] = 80; l.color[2] = 120;  // blue, green, red
  l.center[0] = 0; l.center[1] = 0; l.center[2] = 0;
  l.direction[0] = 0; l.direction[1] = 0; l.direction[2] = 1;  // the light shines toward +Z: -(n . d) = 1
  l.base[0] = l.base[1] = l.base[2] = 0;
  m->lights.push_back(l);

  PipelineSettings settings;
  settings.colorMin = 0x00404040;
  settings.colorMax = 0x00FFFFFF;
  const auto colors = [&](bool lit, bool lighting) {
    game::SceneNodeTree tree(m);
    tree.node(0).lit = lit;
    PipelineSettings s = settings;
    s.lighting = lighting;
    SceneRasterList list(lookAlongZ(), s);
    list.submitScene(tree, 0, *m, std::vector<uint16_t>{0});
    REQUIRE(list.triangles().size() == 1);
    return std::make_pair(list.triangles()[0].corner[0].color, list.stats.lightApplications);
  };
  // Unlit: the model color clamped by the minimum.
  CHECK(colors(false, true).first == 0x00404040u);
  // Lit: the minimum (ambient) then (I x color) >> 8 per channel, I = ftol(intensity x 256 x attenuation x (-n . d)) = 384
  // (distance 500 inside the inner radius: attenuation 1).
  const auto lit = colors(true, true);
  CHECK(lit.second == 1);
  const uint32_t r = 0x40 + ((384 * 120) >> 8), g = 0x40 + ((384 * 80) >> 8), b = 0x40 + ((384 * 40) >> 8);
  CHECK(lit.first == ((r << 16) | (g << 8) | b));
  // Lighting off: the flagged object keeps its model color.
  CHECK(colors(true, false).first == 0x00404040u);  // 0x102030 clamped by the minimum
}

// Deviation (`PipelineSettings::lightFade`): a light whose box stops overlapping the object fades out over
// `LightFade::kDurationMs` instead of at once; an object seen for the first time takes the overlaps as they are, and two
// submissions at the same instant (reflection, normal pass) give the same color.
TEST_CASE("CPU pipeline: smooth light transitions fade a light out") {
  auto m = std::make_shared<formats::ThreeDoModel>(*oneTriangle(500.0f));
  for (formats::Vertex& v : m->vertices) {
    v.nx = 0; v.ny = 0; v.nz = -1;
  }
  formats::Light l;
  l.flags = 2;
  l.outerRadius = 5000; l.innerRadius = 2000;
  l.outerRadiusSquared = 25000000; l.innerRadiusSquared = 4000000;
  l.intensity = 1.5f;
  l.color[0] = 40; l.color[1] = 80; l.color[2] = 120;
  l.direction[0] = 0; l.direction[1] = 0; l.direction[2] = 1;  // the light box: from (0, 0, 0) to (0, 0, 1)
  m->lights.push_back(l);
  game::SceneNodeTree tree(m);
  tree.node(0).lit = true;
  LightFade fade;
  const auto red = [&](float z, LightFade* f, uint32_t ms) {
    tree.node(0).position = {0, 0, z};  // at z = 300 (radius 200) the object box no longer touches the light's; attenuation stays 1
    PipelineSettings s;
    s.colorMin = 0x00404040;
    s.lightFade = f;
    s.lightFadeMs = ms;
    SceneRasterList list(lookAlongZ(), s);
    list.submitScene(tree, 0, *m, std::vector<uint16_t>{0});
    REQUIRE(list.triangles().size() == 1);
    return static_cast<int>((list.triangles()[0].corner[0].color >> 16) & 0xFF);
  };
  const int full = 0x40 + ((384 * 120) >> 8);
  CHECK(red(300, nullptr, 0) == 0x40);  // the original: off at once
  CHECK(red(0, &fade, 1000) == full);   // first seen: lit at once
  CHECK(red(0, &fade, 1100) == full);
  // Out of the box: the light dims, and halfway (250 ms) the smoothed weight is 0.5 (I = 192).
  const int fading = red(300, &fade, 1200);
  CHECK(fading < full);
  CHECK(fading > 0x40 + ((192 * 120) >> 8));
  CHECK(red(300, &fade, 1350) == 0x40 + ((192 * 120) >> 8));
  CHECK(red(300, &fade, 1350) == 0x40 + ((192 * 120) >> 8));  // same instant: same color
  CHECK(red(300, &fade, 1600) == 0x40);  // off after 500 ms
  // Back in the box: fades back in.
  const int partial = red(0, &fade, 1700);
  CHECK(partial > 0x40);
  CHECK(partial < full);
  CHECK(red(0, &fade, 2200) == full);
  // Not seen for long (`kForgetMs`): restarts without a fade.
  CHECK(red(300, &fade, 5000) == 0x40);
  CHECK(fade.objectCount() == 1);
}

// Deviation (`PipelineSettings::enhancedLighting`): a lit object keeps, per vertex, what per-pixel lighting needs. The
// original per-vertex color is unchanged, and the fragment formula evaluated at the node origin with the passed normal gives
// that color back (the view normal and the set's lights are those of `ComputeVertexLighting`).
TEST_CASE("CPU pipeline: enhanced lighting passes normal, base color and lights without changing the vertex color") {
  auto m = std::make_shared<formats::ThreeDoModel>(*oneTriangle(500.0f));
  for (formats::Vertex& v : m->vertices) {
    const float n[3] = {0.48f, -0.6f, -0.64f};  // unit length
    v.nx = n[0]; v.ny = n[1]; v.nz = n[2];
  }
  formats::Light l;
  l.flags = 2;
  l.outerRadius = 5000; l.innerRadius = 50;  // the node origin is 111.8 from the light: attenuated
  l.outerRadiusSquared = 25000000; l.innerRadiusSquared = 2500;
  l.intensity = 0.8f;
  l.color[0] = 200; l.color[1] = 150; l.color[2] = 90;
  l.center[0] = 100; l.center[1] = -50; l.center[2] = 0;
  l.direction[0] = -0.6f; l.direction[1] = 0.48f; l.direction[2] = 0.64f;
  m->lights.push_back(l);

  PipelineSettings settings;
  settings.colorMin = 0x00303840;
  const auto submit = [&](bool enhanced) {
    PipelineSettings s = settings;
    s.enhancedLighting = enhanced;
    game::SceneNodeTree tree(m);
    tree.node(0).lit = true;
    auto list = std::make_unique<SceneRasterList>(lookAlongZ(), s);
    list->submitScene(tree, 0, *m, std::vector<uint16_t>{0});
    REQUIRE(list->triangles().size() == 1);
    return list;
  };
  const auto plain = submit(false);
  const auto enhanced = submit(true);
  CHECK(plain->lightSets().empty());
  CHECK(plain->triangles()[0].corner[0].lightSet == -1);
  REQUIRE(enhanced->lightSets().size() == 1);
  CHECK(enhanced->lightSets()[0].count == 1);
  REQUIRE(enhanced->setLights().size() == 1);
  const ViewLight& vl = enhanced->setLights()[0];
  for (int k = 0; k < 3; ++k) {
    const QueuedCorner& c = enhanced->triangles()[0].corner[k];
    CHECK(c.color == plain->triangles()[0].corner[k].color);  // the original color, untouched
    CHECK(c.lightSet == 0);
    CHECK(c.ambient == settings.colorMin);
    // The fragment formula, at the node origin (where the original measures distance) and rounded like it.
    const double dot = c.normal[0] * vl.direction[0] + c.normal[1] * vl.direction[1] + c.normal[2] * vl.direction[2];
    // Distance between the `oneTriangle` node origin (the pivot, at the origin) and the light (100, -50, 0).
    const double dist = std::sqrt(100.0 * 100.0 + 50.0 * 50.0);
    const double att = 1.0 - (dist - vl.innerRadius) / (vl.outerRadius - vl.innerRadius);
    const int32_t intensity = static_cast<int32_t>(-dot * vl.intensity * 256.0 * att);
    REQUIRE(intensity > 0);
    const uint8_t base[3] = {0x30, 0x38, 0x40}, lc[3] = {vl.colorRed, vl.colorGreen, vl.colorBlue};
    for (int ch = 0; ch < 3; ++ch) {  // within one: the original rounds in `float` the steps the test does in `double`
      const int expected = std::min(255, base[ch] + ((intensity * lc[ch]) >> 8));
      CHECK(std::abs(static_cast<int>((c.color >> (16 - 8 * ch)) & 0xFF) - expected) <= 1);
    }
  }
  // The draw list: each draw carries its vertices' lights.
  const std::vector<DrawBatch> batches = buildDrawBatches(*enhanced, enhanced->view(), DrawListSettings{});
  REQUIRE(batches.size() == 1);
  REQUIRE(batches[0].lights.size() == 1);
  CHECK(batches[0].vertices[0].lightCount == 1);
  CHECK(batches[0].vertices[0].lightFirst == 0);
  CHECK(batches[0].vertices[0].ambient == settings.colorMin);
  CHECK(buildDrawBatches(*plain, plain->view(), DrawListSettings{})[0].vertices[0].lightCount == 0);

  // `Render3DSceneBackend1` (opcode 0x96): the same list, vertex colors and fog reduced to integer luminance, alpha kept, no
  // wireframe white.
  DrawListSettings normal;
  normal.tableFog = false;
  normal.fogRed = 200;
  normal.fogGreen = 100;
  normal.fogBlue = 50;
  DrawListSettings gray = normal;
  gray.grayscale = true;
  gray.wireframe = true;
  const std::vector<DrawBatch> colored = buildDrawBatches(*plain, plain->view(), normal);
  const std::vector<DrawBatch> grayed = buildDrawBatches(*plain, plain->view(), gray);
  REQUIRE(colored.size() == 1);
  REQUIRE(grayed.size() == 1);
  REQUIRE(grayed[0].vertices.size() == colored[0].vertices.size());
  for (size_t k = 0; k < grayed[0].vertices.size(); ++k) {
    const uint32_t d = colored[0].vertices[k].diffuse;
    const uint32_t lum = (((d >> 16) & 0xFF) * 299 + ((d >> 8) & 0xFF) * 587 + (d & 0xFF) * 114) / 1000;
    CHECK(grayed[0].vertices[k].diffuse == ((d & 0xFF000000u) | lum * 0x010101u));
    const uint32_t s = grayed[0].vertices[k].specular, c = colored[0].vertices[k].specular;
    CHECK(((s >> 16) & 0xFF) == ((s >> 8) & 0xFF));  // CPU fog: a gray color, luminance of (200, 100, 50) = 124
    CHECK(((s >> 8) & 0xFF) == (s & 0xFF));
    CHECK((((c >> 16) & 0xFF) != 0) == (((s >> 16) & 0xFF) != 0));
  }
}

TEST_CASE("CPU pipeline: a projectile clone draws at its position, hidden by bit 0x2, without touching the source model") {
  const auto model = oneTriangle(0.0f);
  game::Projectile pr;
  pr.used = true;
  pr.model = model;
  pr.modelNode = 0;
  pr.nodeFlags = 0x80;
  pr.position = {0.0f, 0.0f, 500.0f};
  game::ProjectileNodes nodes;
  const std::vector<uint16_t> pages{5};
  const SceneRasterList::MaterialSource materials = [&](const formats::ThreeDoModel&) { return SceneRasterList::ModelMaterials{pages, nullptr}; };
  const auto draw = [&](const game::Projectile& p) {
    SceneRasterList list(lookAlongZ(), PipelineSettings{});
    const game::ProjectileNodes::Root root = nodes.prepare(p);
    REQUIRE(root.scene >= 0);
    list.submitSceneRoot(nodes.tree(), root.scene, root.node, materials);
    return list.triangles();
  };
  const auto near = draw(pr);
  REQUIRE(near.size() == 1);
  CHECK(near[0].corner[0].rhw == doctest::Approx(1.0f / 500.0f).epsilon(1e-6));
  CHECK(near[0].material == 5);
  // Farther: the same pool node takes the projectile state again.
  pr.position = {0.0f, 0.0f, 1000.0f};
  const auto far = draw(pr);
  REQUIRE(far.size() == 1);
  CHECK(far[0].corner[0].rhw == doctest::Approx(1.0f / 1000.0f).epsilon(1e-6));
  // The player's projectile while arming (`SetObjectSubtreeInvisible`): nothing.
  pr.nodeFlags |= 2u;
  CHECK(draw(pr).empty());
  // No model: nothing to prepare.
  game::Projectile none;
  CHECK(nodes.prepare(none).scene == -1);
  CHECK(model->nodes[0].name == "T");
}

#include "render/world_scene.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "core/orig_addr.h"
#include "game/game_session.h"
#include "render/billboards.h"
#include "render/crowd.h"

namespace omikron::render {

// Intermediates stay in 80-bit x87 registers except those the original spills (point z, d, f, g): computed in double, rounded at
// the same places. Plane point = object position (+0x24, moved by scripts) + first node vertex (+0x10); normal = first triangle
// (+0x18 -> +0x10) if the object has any (+0x44), else first quad (+0x14 -> +0x14). Neither is rotated by the node matrix.
bool reflectView(const game::SceneNodeTree& tree, int node, SceneView& view) {
  ORIG_ADDR(0x00440d90);  // RenderSceneWithReflection (reflected camera)
  const game::SceneNodeTree::Geometry geometry = tree.geometry(node);
  const std::span<const formats::Vertex> vertices = tree.vertices(node);
  if (!geometry.source || vertices.empty()) return false;
  const formats::Node& source = *geometry.source;
  const float* normal = nullptr;
  if (source.triangleCount != 0 && source.triangleStart < geometry.model->triangles.size())
    normal = geometry.model->triangles[source.triangleStart].normal;
  else if (source.triangleCount == 0 && source.quadStart < geometry.model->quads.size())
    normal = geometry.model->quads[source.quadStart].normal;
  if (normal == nullptr) return false;
  const double nx = normal[0], ny = normal[1], nz = normal[2];
  const formats::Vec3& position = tree.node(node).position;
  const double px = static_cast<double>(position[0]) + vertices[0].x;
  const double py = static_cast<double>(vertices[0].y) + position[1];
  const float pz = static_cast<float>(static_cast<double>(vertices[0].z) + position[2]);
  const float d = static_cast<float>((-(px * nx) - py * ny) - static_cast<double>(pz) * nz);
  float* const c = view.cameraPosition;
  float* const t = view.cameraTarget;
  const float f = static_cast<float>((nx * c[0] + ny * c[1]) + nz * c[2] + d);
  if (!(f > 0.0f)) return false;  // `FCOMP 0`: camera behind or on the plane
  const double g = (nx * t[0] + ny * t[1]) + nz * t[2] + d;
  const float gf = static_cast<float>(g);
  c[0] = static_cast<float>(c[0] - (f * nx + f * nx));
  c[1] = static_cast<float>(c[1] - (f * ny + f * ny));
  c[2] = static_cast<float>(c[2] - (f * nz + f * nz));
  t[0] = static_cast<float>(t[0] - (g * nx + g * nx));
  t[1] = static_cast<float>(t[1] - (gf * ny + gf * ny));
  t[2] = static_cast<float>(t[2] - (gf * nz + gf * nz));
  const double half = static_cast<double>(1.5707964f), degrees = static_cast<double>(57.29578f);
  const double a = std::acos(-ny) - half;
  view.roll = static_cast<float>((a + a) * degrees);
  return true;
}

// `SubmitObjectDraw` (0x441030) and `Render3DScene` (0x460060) run two `BeginScene` without clearing depth; `g_dwObjectDrawMirrorX`
// is set for the reflection pass only. Reflection exists only for the scene holding the active mirror node (`g_pMirrorNode+0x28`)
// in display mode 0 (the only one here): the whole scene (sky, scene model, sprites, crowd) is submitted mirrored in X.
WorldEntryFrame buildWorldEntryFrame(game::GameSession& session, int entryIndex, const formats::Area& area, const SceneView& baseView, const DrawListSettings& baseSettings,
                                     const EnvironmentAnimation& env, const SceneRasterList::MaterialSource& materials) {
  ORIG_ADDR(0x00440d90);  // RenderSceneWithReflection
  WorldEntryFrame out;
  game::SceneGraph& graph = session.graph();
  const game::SceneGraph::Entry& entry = graph.entry(entryIndex);
  if (entry.state == 0 || !entry.hasNodes) return out;
  const std::array<uint32_t, 4> day = {area.dayColors[0], area.dayColors[1], area.dayColors[2], area.dayColors[3]};
  out.colors = areaColors(day, area.renderByte, session.gameTimeMilliseconds());

  SceneView view = baseView;
  view.nearClip = 2.0f;
  const float clipMeters = area.clipDistance != 0 ? std::min<float>(200.0f, static_cast<float>(area.clipDistance)) : 200.0f;
  view.setClipDistances(clipMeters * 39.37008f);
  if (session.sceneUnderwater()) {  // `UpdateAreaSlotObjectColors`: camera under water
    out.colors.fog = kUnderwaterClearColor;
    view.setClipDistances(kUnderwaterClipDistance);
  }
  out.view = view;

  PipelineSettings settings;
  const formats::ThreeDoModel* decor = entry.nodes.sceneModel(0);
  const uint32_t gray = static_cast<uint32_t>(std::clamp(decor ? decor->minBrightness : 0.0f, 0.0f, 1.0f) * 255.0f) & 0xFF;  // as `Parse3DOScene`
  settings.colorMin = out.colors.hasColorBounds ? out.colors.colorMin : gray * 0x010101u;
  settings.colorMax = out.colors.hasColorBounds ? out.colors.colorMax : 0x00FFFFFFu;
  settings.envMapAngle = env.angle;
  settings.environmentMap = session.settings().detailLevel > 0;  // `IsEnvironmentMapEnabled` (display mode 0 assumed)
  settings.scrollU = env.centerU;
  settings.scrollV = env.centerV;
  settings.enhancedLighting = session.engineSettings().enhancedLighting;  // Deviation: optional per-pixel lighting
  if (session.engineSettings().smoothLightTransitions) {  // Deviation: optional light fades, on the game clock (frozen by pause)
    settings.lightFade = &session.lightFade();
    settings.lightFadeMs = session.world().elapsedTime();
  }
  game::SceneNodeTree& tree = session.persos().entryNodes(entryIndex);

  // Deviation (widescreen): hide the player the original parks outside the 4:3 frame in some shots.
  int hiddenRoot = -1;
  if (const game::Perso* player = session.persos().player(); player != nullptr && player->homeEntry == entryIndex && session.playerOutsideOriginalFrame()) hiddenRoot = player->root;

  // `SubmitObjectDraw(scene, mirror)`: submissions in the original order, then bucket conversion.
  const auto submit = [&](const SceneView& v, bool mirror, SceneRasterList::Stats* stats) {
    SceneRasterList list(v, settings);
    // The sky is the first root of the ACTIVE scene only (`RenderGameFrame` links it first).
    if (entryIndex == graph.activeEntry()) list.submitScene(graph.sky().tree(), 0, materials);
    // Projectile clones in flight (`CloneObjectNode` + `LinkObjectToParent(clone, shooter's control scene, 0)`): top-level objects
    // at the head of the scene; bit 0x2 hides the player's while arming.
    for (const game::Projectile& pr : session.shooter().projectiles()) {
      if (!pr.used || pr.entry != entryIndex) continue;
      const game::ProjectileNodes::Root root = session.projectileNodes().prepare(pr);
      if (root.scene >= 0) list.submitSceneRoot(session.projectileNodes().tree(), root.scene, root.node, materials);
    }
    if (entry.pathsLoaded) submitShadows(list, session.passers(), materials);  // passer shadows: crowd scene roots linked first
    list.submitScene(tree, 0, materials, hiddenRoot);
    // Scene effect sprites (`SubmitBillboardQuads`): after scene objects, before instances.
    submitBillboards(list, session.sceneEffects().spritesOf(entry.areaId), materials);
    list.submitInserted(session.insertedPolygons(entryIndex), materials);  // `SubmitMeshVertices`: character shadows
    // Crowd and traffic belong to the scene whose area loaded their paths; instances draw after scene objects (`RenderObjectInstances`).
    // Deviation (`EngineSettings::crowdDetail`): scalable crowd and traffic LOD distances.
    const int crowdDetail = std::clamp(session.engineSettings().crowdDetail, 0, static_cast<int>(std::size(game::EngineSettings::kCrowdDetailScales)) - 1);
    const float crowdLod = game::EngineSettings::kCrowdDetailScales[crowdDetail];
    // Camera objects hosted by this scene rather than the crowd's: the copy that outlives the left area (`ReleaseTrafficScene`) and
    // the driven slider (`UpdateCameraSystem`: player scene, every frame). The most recently linked draws first.
    const auto loaded = [&graph](uint32_t area) { return graph.findEntry(area) >= 0; };
    submitHostedInstances(list, session.passers(), entry.areaId, entryIndex == graph.activeEntry(), loaded, session.settings().detailLevel, crowdLod, decor, materials);
    if (entry.pathsLoaded) submitCrowd(list, session.passers(), session.settings().detailLevel, crowdLod, decor, materials);
    DrawListSettings dls = baseSettings;
    dls.mirrorX = mirror;  // `g_dwObjectDrawMirrorX = param_2`
    if (stats) *stats = list.stats;
    if (!mirror) {  // root flag +0x1C from the last (normal) pass, read by next frame's NPC shadows
      game::PersoSystem& persos = session.persos();
      for (int slot = 0; slot < game::PersoSystem::kCount; ++slot) {
        game::Perso& p = persos.at(slot);
        if (p.root < 0 || p.homeEntry != entryIndex) continue;
        for (const auto& [root, projected] : list.rootVisits)
          if (root == p.root) p.rootProjected = projected;
      }
    }
    return buildDrawBatches(list, v, dls);
  };
  if (const game::SceneGraph::MirrorNode* mirror = graph.activeMirror(); mirror && mirror->entry == entryIndex) {
    SceneView reflected = view;
    if (reflectView(entry.nodes, mirror->node, reflected)) {
      out.batches = submit(reflected, true, nullptr);
      out.mirrorBatches = out.batches.size();
      for (const DrawBatch& b : out.batches) out.mirrorTriangles += b.vertices.size() / 3;
    }
  }
  std::vector<DrawBatch> normal = submit(view, false, &out.stats);
  out.batches.insert(out.batches.end(), std::make_move_iterator(normal.begin()), std::make_move_iterator(normal.end()));
  out.ok = true;
  return out;
}

}  // namespace omikron::render

#include "game/character_shadow.h"

#include <cmath>
#include <limits>

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

float f(double v) { return static_cast<float>(v); }

int32_t ftol(double v) {
  if (std::isnan(v) || v >= 2147483648.0 || v < -2147483648.0) return std::numeric_limits<int32_t>::min();
  return static_cast<int32_t>(v);
}

constexpr float kScale = 70.86614f;       // `g_flCharacterModelScale` (0x4cb05c): 1.8 m
constexpr float kLegScale = 55.11811f;    // `_DAT_004cb060`: 1.4 m
constexpr float kShadowLift = 1.0f;       // `_DAT_004cb054`
constexpr double kMaxSizeRatio = 1.5;     // 0x004bc888 (double) / 0x004bc890 (float)

struct Builder {
  const CharacterShadowContext& ctx;
  std::array<InsertedPolygons, 2>& scenes;
  size_t vertices = 0, triangles = 0;  // shared counters (`g_nInsertPolygonIndex`, `g_dwInsertPolygonVertexCount`)

  float scaleX = 0, scaleZ = 0;  // template X / Z scale for this character (`LoadPersoModel`)

  // A blob under body part `part`, none if the ground is farther than `threshold`. Five vertices (the template's four,
  // scaled by template scale x part radius / `size` capped at 1.5, dropped to ground distance - 1; then the center) and,
  // if ground was hit, a fan of four triangles shaded `255 - ftol(d x 255 / threshold)`.
  // Without ground the original keeps the part address read as a float (near zero) as distance: vertices, no triangles.
  // Deviation: the fourth color byte is uninitialized stack in the original; zero here.

  void blob(const Perso& p, SceneNodeTree& tree, int part, float size, float threshold) {
    ORIG_ADDR(0x00467a00);  // AddCharacterShadowBlob
    if (part < 0 || p.entry < 0 || static_cast<size_t>(p.entry) >= scenes.size()) return;
    const SceneNodeTree::Geometry partGeometry = tree.geometry(part);
    if (!partGeometry.source) return;
    const SceneNodeTree& shadow = *ctx.shadowTree;
    const SceneNode& gabarit = shadow.node(ctx.shadowRoot);
    const SceneNodeTree::Geometry shadowGeometry = shadow.geometry(ctx.shadowRoot);
    const std::span<const formats::Vertex> corners = shadow.vertices(ctx.shadowRoot);
    if (!shadowGeometry.source || corners.size() < 4 || shadowGeometry.source->quadCount == 0) return;
    const formats::Quad& quad = shadowGeometry.model->quads[shadowGeometry.source->quadStart];

    double ratio = static_cast<double>(partGeometry.source->boundsRadius) / static_cast<double>(size);
    if (ratio > kMaxSizeRatio) ratio = static_cast<double>(static_cast<float>(kMaxSizeRatio));
    const float sx = f(static_cast<double>(scaleX) * ratio);
    const float sy = f(static_cast<double>(gabarit.scale[1]) * ratio);
    const float sz = f(static_cast<double>(scaleZ) * ratio);
    const formats::Vec3& at = tree.node(part).renderPosition;  // node+0x2C
    CollisionQueries::InBox ground;
    const bool hit = ctx.queries && ctx.queries->pickObjectInBox(at[0], at[1], at[2], ground);
    const float d = hit ? ground.distance : 0.0f;
    if (!(d <= threshold)) return;
    const uint8_t gray = static_cast<uint8_t>(0xFF - static_cast<uint8_t>(ftol(static_cast<double>(d) * 255.0f / threshold)));
    const uint32_t color = gray | (static_cast<uint32_t>(gray) << 8) | (static_cast<uint32_t>(gray) << 16);

    InsertedPolygons& scene = scenes[static_cast<size_t>(p.entry)];
    const uint16_t base = static_cast<uint16_t>(scene.vertices.size());  // `GetPolygonIndexCount`
    for (int k = 0; k < 4; ++k) {
      if (vertices >= InsertedPolygons::kVertexCapacity) return;
      const formats::Vertex& v = corners[static_cast<size_t>(k)];
      scene.vertices.push_back({f(static_cast<double>(sx) * v.x + at[0]), f(((static_cast<double>(v.y) * sy + at[1]) + d) - kShadowLift), f(static_cast<double>(v.z) * sz + at[2])});
      ++vertices;
    }
    if (vertices >= InsertedPolygons::kVertexCapacity) return;
    scene.vertices.push_back({at[0], f((static_cast<double>(d) + at[1]) - kShadowLift), at[2]});
    ++vertices;
    const uint8_t cu = static_cast<uint8_t>((quad.uv[0][0] + quad.uv[1][0] + quad.uv[2][0] + quad.uv[3][0]) / 4);
    const uint8_t cv = static_cast<uint8_t>((quad.uv[0][1] + quad.uv[1][1] + quad.uv[2][1] + quad.uv[3][1]) / 4);
    if (!hit) return;
    const uint16_t center = static_cast<uint16_t>(base + 4);
    for (int k = 0; k < 4; ++k) {  // (q0, q1, center), (q1, q2, center), (q2, q3, center), (q3, q0, center)
      if (triangles >= InsertedPolygons::kTriangleCapacity) return;
      const int a = k, b = (k + 1) & 3;
      InsertedPolygons::Triangle t;
      t.v[0] = static_cast<uint16_t>(base + quad.v[a]);
      t.v[1] = static_cast<uint16_t>(base + quad.v[b]);
      t.v[2] = center;
      t.uv[0][0] = quad.uv[a][0];
      t.uv[0][1] = quad.uv[a][1];
      t.uv[1][0] = quad.uv[b][0];
      t.uv[1][1] = quad.uv[b][1];
      t.uv[2][0] = cu;
      t.uv[2][1] = cv;
      t.color[0] = t.color[1] = t.color[2] = color;
      t.model = shadowGeometry.model;
      t.texture = quad.texture;
      t.flags = gabarit.flags;  // `*(*Perso+0x50)`: the template object's flags
      t.alpha = 0.5f;           // 0x3F000000
      scene.triangles.push_back(t);
      ++triangles;
    }
  }

  // Cases fall through: level 2 adds forearms and arms (size 14); level 1+ head, thighs and legs (size 12, leg threshold
  // 1.4 m); -1..2 the torso (size 10, doubled threshold). Outside -1..2 nothing, but the subtree is still updated.
  void character(const Perso& p, SceneNodeTree& tree, int level) {
    ORIG_ADDR(0x00467e20);  // BuildCharacterShadow
    // Template scale from `LoadPersoModel` (0x41a730): Y stays 0.07 from `shadows.3DO`; X and Z become the model's first
    // contact sphere radius (root+0x104) over the X extent of the template object's box (+0x68).
    const SceneNodeTree::Geometry rootGeometry = tree.geometry(p.root);
    const SceneNodeTree::Geometry shadowGeometry = ctx.shadowTree->geometry(ctx.shadowRoot);
    const SceneNode& gabarit = ctx.shadowTree->node(ctx.shadowRoot);
    scaleX = gabarit.scale[0];
    scaleZ = gabarit.scale[2];
    if (rootGeometry.model && shadowGeometry.source) {
      scaleX = scaleZ = f(static_cast<double>(rootGeometry.model->shadowRadius) / static_cast<double>(shadowGeometry.source->boxMax[0]));
    }
    tree.applyTransforms(p.root);
    const auto part = [&](PersoPart k) { return p.parts[static_cast<size_t>(k)]; };
    switch (level) {
      case 2:
        blob(p, tree, part(PartAvantg), 14.0f, kScale);
        blob(p, tree, part(PartAvantd), 14.0f, kScale);
        blob(p, tree, part(PartBrasg), 14.0f, kScale);
        blob(p, tree, part(PartBrasd), 14.0f, kScale);
        [[fallthrough]];
      case 1:
        blob(p, tree, part(PartTete), 12.0f, kScale);
        blob(p, tree, part(PartCuisseg), 12.0f, kLegScale);
        blob(p, tree, part(PartCuissed), 12.0f, kLegScale);
        blob(p, tree, part(PartJambeg), 12.0f, kLegScale);
        blob(p, tree, part(PartJambed), 12.0f, kLegScale);
        [[fallthrough]];
      case 0:
      case -1:
        blob(p, tree, part(PartBuste), 10.0f, f(static_cast<double>(kScale) + kScale));
        return;
      default:
        return;
    }
  }
};

}  // namespace

// In slot order. No shadow in `CameraFollow` or states 11-14 (stunned, climbing, falling, swimming). The player and the
// duel opponent get the detail level; others one level lower, and only if their root was projected in the last render.
void buildCharacterShadows(const CharacterShadowContext& ctx, std::array<InsertedPolygons, 2>& scenes) {
  ORIG_ADDR(0x004681c0);  // UpdateAllCharacters, shadow part
  for (InsertedPolygons& s : scenes) s.clear();  // `CloseInsertPolygon` of the previous frame
  if (!ctx.persos || !ctx.shadowTree || ctx.shadowRoot < 0) return;  // `LoadPersoModel` clones the template only if the shadow scene exists
  Builder b{ctx, scenes};
  PersoSystem& persos = *ctx.persos;
  const Perso* player = persos.player();
  for (int slot = 0; slot < PersoSystem::kCount; ++slot) {
    const Perso& p = persos.at(slot);
    if (p.active != 2 || p.root < 0 || p.homeEntry < 0) continue;
    const auto state = static_cast<int32_t>(p.state);
    if (p.state == PersoState::CameraFollow || (state > 10 && state < 15)) continue;  // `SuppressObjectRendering(Perso+0x50, 4)`
    if (!ctx.characterRender) continue;
    if (ctx.hidePlayer && &p == player) continue;
    int level;
    if (&p == player || slot == ctx.duelOpponent) {
      level = ctx.detailLevel;
    } else {
      if (!p.rootProjected) continue;
      level = ctx.detailLevel - 1;
    }
    b.character(p, persos.entryNodes(p.homeEntry), level);
  }
}

}  // namespace omikron::game

#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <array>
#include <cstring>
#include <set>
#include <memory>
#include <string>
#include <vector>

#include "core/game_files.h"
#include "formats/effects.h"
#include "game/animation_math.h"
#include "game/game_session.h"
#include "perso_fixture.h"

// "Tire" fire nodes and "Vise" aim nodes of a character model (`LoadPersoModel` (0x41a730), loop 0x41a9a4-0x41aab2;
// `CollectObjectNodesByName` (0x436dd0)).

namespace {

using namespace omikron;
using namespace omikron::game;

formats::Node makeNode(const std::string& name, int parent, int firstChild, int nextSibling, float x, float y, float z, uint32_t triangles = 0) {
  formats::Node n;
  n.name = name;
  n.parent = parent;
  n.firstChild = firstChild;
  n.nextSibling = nextSibling;
  n.pivot[0] = x;
  n.pivot[1] = y;
  n.pivot[2] = z;
  n.triangleCount = triangles;
  return n;
}

}  // namespace

TEST_CASE("Fire nodes: up to 4 Tire nodes by name prefix in walk order, Vise from the name, subtrees hidden, direction normalized") {
  // Racine -> Tire000001 (child TireBout), Vise000001, Tire000000, Vise000000, Tir (too short), XTire (not a prefix), Tire2,
  // Tire3 (fifth: ignored), ViseBout
  formats::ThreeDoModel m;
  m.nodes = {
      makeNode("Racine", -1, 1, -1, 0, 0, 0, 4),     // 0
      makeNode("Tire000001", 0, 2, 3, 0, 10, 0),     // 1
      makeNode("TireBout", 1, -1, -1, 0, 12, 0),     // 2: child of a fire node, itself "Tire...": also collected (pre-order walk)
      makeNode("Vise000001", 0, -1, 4, 0, 6, 0),     // 3
      makeNode("Tire000000", 0, -1, 5, 3, 0, 4),     // 4
      makeNode("Vise000000", 0, -1, 6, 0, 0, 0),     // 5
      makeNode("Tir", 0, -1, 7, 0, 0, 0),            // 6
      makeNode("XTire", 0, -1, 8, 0, 0, 0),          // 7
      makeNode("Tire2", 0, -1, 9, 0, 0, 0),          // 8: fourth collected node; "Vise2" does not exist
      makeNode("Tire3", 0, -1, 10, 0, 0, 0),         // 9: beyond four
      makeNode("ViseBout", 0, -1, -1, 0, 0, 0),      // 10: aim node of "TireBout" (bytes 0 and 2 replaced)
  };
  m.topNode = 0;
  persotest::PersoWorld w;
  w.models.models["TIRE.3DO"] = std::make_shared<formats::ThreeDoModel>(m);
  REQUIRE(w.persos.load(3, "TIRE.3DO", 0));
  const Perso& p = w.persos.at(3);
  SceneNodeTree& nodes = w.persos.entryNodes(0);
  const int base = nodes.sceneBase(p.scene);
  CHECK(p.fireNodes[0] == base + 1);
  CHECK(p.fireNodes[1] == base + 2);
  CHECK(p.fireNodes[2] == base + 4);
  CHECK(p.fireNodes[3] == base + 8);
  // Tire000001 (0, 10, 0) - Vise000001 (0, 6, 0) ; TireBout (0, 12, 0) - ViseBout (0, 0, 0) ; Tire000000 (3, 0, 4) - Vise000000 (0, 0, 0)
  CHECK(p.fireDirections[0] == formats::Vec3{0, 1, 0});
  CHECK(p.fireDirections[1] == formats::Vec3{0, 1, 0});
  CHECK(p.fireDirections[2][0] == doctest::Approx(0.6f));
  CHECK(p.fireDirections[2][2] == doctest::Approx(0.8f));
  // Hidden: fire nodes, their children and the aim nodes found; nothing else.
  for (const int n : {1, 2, 3, 4, 5, 8, 10}) CHECK((nodes.node(base + n).flags & 2u) != 0);
  for (const int n : {0, 6, 7, 9}) CHECK((nodes.node(base + n).flags & 2u) == 0);
  // Deviation: "Vise2" is missing; the original dereferences a null pointer, the engine logs an error.
  REQUIRE(w.persos.errors().size() == 1);
  CHECK(w.persos.errors()[0].find("Vise2") != std::string::npos);
}

TEST_CASE("Fire nodes: the six game models that have fire nodes") {
  const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
  if (!gameDir) {
    MESSAGE("OMIKRON_GAME_DIR not set: real data test skipped");
    return;
  }
  const GameFiles files(gameDir);
  GamePersoModelSource models(files);
  persotest::PersoWorld w(&models);
  struct Expected {
    const char* file;
    int count;
  };
  const Expected expected[] = {{"MCG_FN.3DO", 1}, {"MCGB_FN.3DO", 1}, {"MCGV_FN.3DO", 1}, {"DE3_FN.3DO", 2}, {"SPV_FNM.3DO", 2}, {"AST_FNM.3DO", 2}, {"HO1_FN.3DO", 0}};
  // A shot's effect is the `shoot2.sfx` descriptor keyed (first four bytes) by the name of the Tire node's PARENT
  // (`FindEffectDescriptor(*(node+0x08)+0x10)`): every parent has one.
  auto sfx = files.read("SCPTDATA\\shoot2.sfx");
  REQUIRE(sfx.ok());
  auto effects = formats::parseEffectFile(sfx.value());
  REQUIRE(effects.ok());
  const auto hasEffect = [&](const std::string& name) {
    uint32_t key = 0;
    for (size_t i = 0; i < 4 && i < name.size(); ++i) key |= static_cast<uint32_t>(static_cast<uint8_t>(name[i])) << (8 * i);
    for (const auto& e : effects.value().descriptors)
      if (e.name == key) return true;
    return false;
  };
  int slot = 1;
  for (const Expected& e : expected) {
    CAPTURE(e.file);
    REQUIRE(w.persos.load(slot, e.file, 0));
    const Perso& p = w.persos.at(slot);
    SceneNodeTree& nodes = w.persos.entryNodes(0);
    int count = 0;
    while (count < 4 && p.fireNodes[static_cast<size_t>(count)] >= 0) {
      const int n = p.fireNodes[static_cast<size_t>(count)];
      CHECK(nodes.node(n).name.rfind("Tire", 0) == 0);
      CHECK((nodes.node(n).flags & 2u) != 0);
      const formats::Vec3& d = p.fireDirections[static_cast<size_t>(count)];
      CHECK(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) == doctest::Approx(1.0f));
      CAPTURE(nodes.node(nodes.node(n).parent).name);
      CHECK(hasEffect(nodes.node(nodes.node(n).parent).name));
      ++count;
    }
    CHECK(count == e.count);
    ++slot;
  }
  CHECK(w.persos.errors().empty());
}

// ---- Tire node shots in a real session (`AddFireProjectile` model-node branch; `SpawnProjectile`) ----

namespace {

struct FireWorld {
  std::unique_ptr<GameFiles> files;
  std::unique_ptr<GameSession> session;
  formats::ScenePerso* fiche = nullptr;
  bool ready = false;
  FireWorld() {
    const char* gameDir = std::getenv("OMIKRON_GAME_DIR");
    if (!gameDir) return;
    files = std::make_unique<GameFiles>(gameDir);
    for (int slot : {2, 1, 3, 4, 5, 0, 6, 7}) {
      auto created = GameSession::create(*files);
      if (!created.ok()) return;
      session = std::move(created.value());
      session->start();
      session->loadSaveNow(slot);
      for (int i = 0; i < 2; ++i) session->frame(1.0f);
      Perso* player = session->persos().player();
      if (player == nullptr || !session->errors().empty()) continue;
      // A record of a loaded area other than the player's: the tests write their fire profile there.
      for (int i = 0; i < kSceneSlotCount && fiche == nullptr; ++i) {
        const SceneSlots::Slot& s = session->slots().slot(i);
        if (!s.area) continue;
        for (formats::ScenePerso& f : s.area->persos)
          if (f.id != player->id && f.raw.size() >= 0x10C) {
            fiche = &f;
            break;
          }
      }
      ready = fiche != nullptr;
      return;
    }
  }
  // A character with model `file` in a free slot, bound to the test record, placed near the player.
  int spawn(const std::string& file) {
    PersoSystem& persos = session->persos();
    int slot = -1;
    for (int k = PersoSystem::kCount - 1; k >= 0 && slot < 0; --k)
      if (persos.at(k).active == 0) slot = k;
    REQUIRE(slot >= 0);
    session->slots().persoSlotIds[static_cast<size_t>(slot)] = fiche->id;
    const Perso& player = *persos.player();
    REQUIRE(persos.load(slot, file, player.homeEntry));
    persos.setPosition(slot, {player.position[0] + 300.0f, player.position[1], player.position[2]}, 0.0f);
    REQUIRE(persos.attach(slot));
    return slot;
  }
  void put(size_t offset, int16_t v) { std::memcpy(fiche->raw.data() + offset, &v, 2); }
  int16_t get(size_t offset) const {
    int16_t v;
    std::memcpy(&v, fiche->raw.data() + offset, 2);
    return v;
  }
  const Projectile* projectileOf(int owner) const {
    for (const Projectile& pr : session->shooter().projectiles())
      if (pr.used && pr.owner == owner) return &pr;
    return nullptr;
  }
};

float length3(const formats::Vec3& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

}  // namespace

TEST_CASE("Fire nodes: AddFireProjectile fires the Mecaflic Tire node with profile 0, reload and ammo") {
  FireWorld w;
  if (!w.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable save: test skipped");
    return;
  }
  const int slot = w.spawn("MCG_FN.3DO");
  Perso& p = w.session->persos().at(slot);
  REQUIRE(p.fireNodes[0] >= 0);
  for (Projectile& pr : const_cast<std::array<Projectile, Projectile::kCount>&>(w.session->shooter().projectiles())) pr.used = false;
  p.fireCooldowns = {};
  w.put(0xCA, 40);   // profile 0 delay
  w.put(0xD2, 20);   // speed
  w.put(0xDA, 7);    // damage
  w.put(0x104, 3);   // node 0 ammo
  CHECK(w.session->shooter().fireForTest(p));
  const Projectile* pr = w.projectileOf(slot);
  REQUIRE(pr != nullptr);
  CHECK(pr->speed == static_cast<float>(20.0 * static_cast<double>(3.9f)));
  CHECK(pr->damage == 7);
  CHECK(p.fireCooldowns[0] == 40.0f);
  CHECK(w.get(0x104) == 2);
  CHECK(length3(pr->velocity) == doctest::Approx(pr->speed).epsilon(1e-4));
  // Velocity follows the direction stored at load, rotated by the node's world matrix.
  PersoSystem::FirePose pose;
  REQUIRE(w.session->persos().firePose(slot, 0, false, pose));
  const formats::Vec3 d = transformVectorByMatrix(p.fireDirections[0][0], p.fireDirections[0][1], p.fireDirections[0][2], pose.rotation);
  for (int k = 0; k < 3; ++k) CHECK(pr->velocity[static_cast<size_t>(k)] == doctest::Approx(d[static_cast<size_t>(k)] * pr->speed).epsilon(1e-4));
  CHECK(pr->position == pose.position);
  // The clone the renderer draws: the model's Tire node, made visible (`ClearObjectSubtreeInvisible`, bit 0x8 cleared), flagged 0x80 by
  // `LaunchProjectile`, in the shooter's entry.
  REQUIRE(pr->model != nullptr);
  REQUIRE(pr->modelNode >= 0);
  CHECK(pr->model->nodes[static_cast<size_t>(pr->modelNode)].name.compare(0, 4, "Tire") == 0);
  CHECK((pr->nodeFlags & 0xAu) == 0);
  CHECK((pr->nodeFlags & 0x80u) != 0);
  CHECK(pr->entry == p.homeEntry);
  const SceneNodeTree& pool = w.session->persos().entryNodes(p.homeEntry);
  CHECK((pool.node(p.fireNodes[0]).flags & 2u) != 0);  // the source stays hidden
  // Reloading: no second shot.
  size_t used = 0;
  CHECK(w.session->shooter().fireForTest(p));
  for (const Projectile& q : w.session->shooter().projectiles()) used += q.used && q.owner == slot;
  CHECK(used == 1);
  // No ammo: nothing.
  p.fireCooldowns = {};
  w.put(0x104, 0);
  CHECK(w.session->shooter().fireForTest(p));
  used = 0;
  for (const Projectile& q : w.session->shooter().projectiles()) used += q.used && q.owner == slot;
  CHECK(used == 1);
}

TEST_CASE("Fire nodes: SpawnProjectile fires SPV_FNM node 1 at the target (node profile, integer speed x 39 / 10, ammo to pool 0)") {
  FireWorld w;
  if (!w.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable save: test skipped");
    return;
  }
  const int slot = w.spawn("SPV_FNM.3DO");
  Perso& p = w.session->persos().at(slot);
  REQUIRE(p.fireNodes[1] >= 0);
  for (Projectile& pr : const_cast<std::array<Projectile, Projectile::kCount>&>(w.session->shooter().projectiles())) pr.used = false;
  p.fireCooldowns = {};
  w.put(0xCA + 2, 30);  // profile 1 delay
  w.put(0xD2 + 2, 21);  // speed
  w.put(0xDA + 2, 4);   // damage
  w.put(0x104, 9);      // node 0 ammo
  w.put(0x104 + 2, 5);  // node 1 ammo
  const formats::Vec3 target = w.session->persos().player()->position;
  CHECK(w.session->shooter().spawnForTest(p, 1, target));
  const Projectile* pr = w.projectileOf(slot);
  REQUIRE(pr != nullptr);
  CHECK(pr->speed == 81.0f);  // 21 x 39 / 10 = 81 (81.9 truncated)
  CHECK(pr->damage == 4);
  CHECK(p.fireCooldowns[1] == 30.0f);
  CHECK(w.get(0x104) == 4);      // `SetCharacterStat(0x23, ammo[1] - 1)`: the index is the high word, zero
  CHECK(w.get(0x104 + 2) == 5);  // node 1's pool is unchanged
  const formats::Vec3 to = {target[0] - pr->position[0], target[1] - pr->position[1], target[2] - pr->position[2]};
  const float n = length3(to);
  for (int k = 0; k < 3; ++k) CHECK(pr->velocity[static_cast<size_t>(k)] == doctest::Approx(to[static_cast<size_t>(k)] / n * 81.0f).epsilon(1e-4));
  // Reloading: refused; at 0 ammo one last shot goes (`JGE`) and writing -1 falls outside the record (logged).
  CHECK_FALSE(w.session->shooter().spawnForTest(p, 1, target));
  p.fireCooldowns = {};
  w.put(0x104 + 2, 0);
  const size_t errors = w.session->shooter().errors().size();
  CHECK(w.session->shooter().spawnForTest(p, 1, target));
  CHECK(w.session->shooter().errors().size() == errors + 1);
  p.fireCooldowns = {};
  w.put(0x104 + 2, -1);
  CHECK_FALSE(w.session->shooter().spawnForTest(p, 1, target));
}

// ---- Class 10 combat routine (`UpdatePersoCombatBehavior`): the `DE3_FN` demon of area 2 ----

namespace {

// An opcode run by the session VM in the execute pass (as in `tests/test_tag_hooks.cpp`).
void runOpcode(GameSession& g, uint8_t opcode, std::initializer_list<int16_t> operands) {
  std::vector<uint8_t> code = {opcode};
  for (int16_t v : operands) {
    code.push_back(static_cast<uint8_t>(v & 0xFF));
    code.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  }
  code.push_back(0x03);
  vm::TagVm& machine = g.vm();
  vm::TagContext* ctx = machine.createContext(0, code, 0);
  REQUIRE(ctx != nullptr);
  ctx->state = vm::kTagStateRunning;
  ctx->cursor = 0;
  ctx->mode = 2;
  machine.activeScriptDepth = 1;
  REQUIRE(machine.step(*ctx, vm::TagPass::Execute).ok());
  machine.freeContext(ctx);
}

}  // namespace

TEST_CASE("Fire nodes: UpdatePersoCombatBehavior steps the area 2 DE3_FN through its state sequence") {
  FireWorld w;
  if (!w.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable save: test skipped");
    return;
  }
  GameSession& g = *w.session;
  g.loadAreaForTest(2);
  for (int i = 0; i < 3; ++i) g.frame(1.0f);
  PersoSystem& persos = g.persos();
  int demon = -1;
  for (int k = 0; k < PersoSystem::kCount; ++k)
    if (persos.at(k).loaded() && persos.at(k).id == 187) demon = k;
  REQUIRE(demon >= 0);
  if (persos.at(demon).active != 2) REQUIRE(persos.attach(demon));
  runOpcode(g, 0x50, {-1});  // `StartTagSpawnSearch`: the combat table
  Shooter& shooter = g.shooter();
  REQUIRE(shooter.combatArrayAllocated());
  REQUIRE(shooter.startCharacterShooting(demon));
  const CombatSlot& c = shooter.slot(demon);
  CHECK(c.behaviour == 0x47f6f0u);
  CHECK(c.state == 0x17);
  CHECK(c.floorY == -147.0f);
  // `g_pDemonHeadNode`: the model's `D3Tete` node, the only one type 0x4000 weapons hit (`RaycastAndTriggerEffect`).
  const ObjectRef& head = shooter.demonHeadForTest();
  REQUIRE(head.valid());
  CHECK(head.tree->node(head.node).name.find("D3Tete") != std::string::npos);
  // High-health sequence (`g_dwPositionBlendTable`): 0x17 (entry), 0x17 x 2, 0x18 x 2, 0x14 x 2, 0x18 x 2, 0x17... (changes only).
  // States 0x18 and 0x14 pick a random animation (`GetRandomEntryByType(bank, 0xB)`: 61 or 119 frames) and the `rand()` state depends on
  // the loaded save: run up to the fifth state, within the worst case (3 x 48 + 6 x 119 frames).
  std::vector<int> states = {c.state};
  size_t shots = 0;
  std::array<bool, Projectile::kCount> seen = {};
  for (int i = 0; i < 1000 && states.size() < 5; ++i) {
    g.frame(1.0f);
    if (shooter.slot(demon).state != states.back()) states.push_back(shooter.slot(demon).state);
    const auto& list = shooter.projectiles();
    for (size_t k = 0; k < list.size(); ++k) {
      const bool mine = list[k].used && list[k].owner == demon;
      if (mine && !seen[k]) ++shots;
      seen[k] = mine;
    }
  }
  REQUIRE(states.size() >= 5);
  CHECK(std::vector<int>(states.begin(), states.begin() + 5) == std::vector<int>{0x17, 0x18, 0x14, 0x18, 0x17});
  CHECK(shots > 0);  // Tire node shots (`SpawnProjectile`) of states 0x17 and 0x18
  for (const auto& [name, count] : shooter.unsupported()) FAIL_CHECK("unsupported: " << name);
  // Below 101 health: phase 1 (+0xBE) and the middle sequence (`DAT_004cfae0`), restarted: 0x18 x 5, 0x17 x 2, 0x14 x 5...
  shooter.slotMutable(demon).health = 80;
  std::vector<int> mid = {shooter.slot(demon).state};
  for (int i = 0; i < 2000 && mid.size() < 3; ++i) {
    g.frame(1.0f);
    if (shooter.slot(demon).state != mid.back()) mid.push_back(shooter.slot(demon).state);
  }
  CHECK(shooter.slot(demon).shots == 1);
  REQUIRE(mid.size() >= 3);
  if (mid[0] != 0x18) CHECK(mid[1] == 0x18);
  CHECK(mid[mid[0] != 0x18 ? 2 : 1] == 0x17);
}

// ---- Astaroth, class 0xD (`DispatchPersoAction`): area 175 ----

TEST_CASE("Fire nodes: DispatchPersoAction Astaroth fires while walking, aimed in 3 x 3 blocks, until the six souls are destroyed") {
  FireWorld w;
  if (!w.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable save: test skipped");
    return;
  }
  GameSession& g = *w.session;
  g.loadAreaForTest(175);
  for (int i = 0; i < 3; ++i) g.frame(1.0f);
  PersoSystem& persos = g.persos();
  int ast = -1;
  for (int k = 0; k < PersoSystem::kCount; ++k) {
    const Perso& p = persos.at(k);
    if (p.loaded() && (p.id == 34 || p.id == 609) && p.fireNodes[0] >= 0) ast = k;
  }
  REQUIRE(ast >= 0);
  if (persos.at(ast).active != 2) REQUIRE(persos.attach(ast));
  runOpcode(g, 0x50, {-1});
  Shooter& shooter = g.shooter();
  REQUIRE(shooter.startCharacterShooting(ast));
  const CombatSlot& c = shooter.slot(ast);
  CHECK(c.behaviour == 0x4800c0u);
  CHECK(c.state == 0x1d);
  size_t shots = 0;
  std::array<bool, Projectile::kCount> seen = {};
  std::set<int> states;
  for (int i = 0; i < 400; ++i) {
    g.frame(1.0f);
    states.insert(c.state);
    const auto& list = shooter.projectiles();
    for (size_t k = 0; k < list.size(); ++k) {
      const bool mine = list[k].used && list[k].owner == ast;
      if (mine && !seen[k]) ++shots;
      seen[k] = mine;
    }
  }
  CHECK(states == std::set<int>{0x1d});  // while a soul remains, firing resumes every cycle
  CHECK(shots > 0);
  const Perso& p = persos.at(ast);
  REQUIRE(p.anim);
  CHECK(p.anim->speedDivisor() == 9u);
  CHECK(std::fabs(p.approachYaw) <= 45.0f);
  CHECK(std::fabs(p.approachPitch) <= 90.0f);
  CHECK(p.anim->aimBlend().alpha0 >= 0);
  CHECK(p.anim->aimBlend().alpha1 <= 256);
  // The six decor souls: three hits each; by the sixth, zone 27 + i was requested each time and Astaroth goes idle at the end of its cycle.
  std::vector<ObjectRef> souls;
  for (int i = 1; i <= 6; ++i) {
    const ObjectRef soul = shooter.findActiveSceneNode("PAame0" + std::to_string(i));
    REQUIRE(soul.valid());
    CHECK((soul.tree->node(soul.node).flags & 2u) == 0);  // shown by `InitializeShootAction`
    souls.push_back(soul);
  }
  for (const ObjectRef& soul : souls) {
    shooter.impactForTest(soul);
    shooter.impactForTest(soul);
    CHECK((soul.tree->node(soul.node).flags & 2u) == 0);
    shooter.impactForTest(soul);
    CHECK((soul.tree->node(soul.node).flags & 2u) != 0);  // hidden on the third hit
  }
  CHECK(shooter.destroyedSouls() == 6);
  for (int i = 0; i < 400 && c.state == 0x1d; ++i) g.frame(1.0f);
  CHECK(c.state == 0x10);

  // Weapon hits on Astaroth (type 0x4000, `CheckCombatRaycastHit`): a player projectile with damage 6, only if it hits node `AstDos`
  // from behind.
  const ObjectRef& back = shooter.shootTargetForTest();
  REQUIRE(back.valid());
  CHECK(back.tree->node(back.node).name.find("AstDos") != std::string::npos);
  REQUIRE(persos.activeSceneIndex >= 0);
  Perso& ap = persos.at(ast);
  CombatSlot& cs = shooter.slotMutable(ast);
  REQUIRE(ap.state == PersoState::Shooting);
  cs.flags &= ~(0x800u | 8u);
  cs.state = 0x10;
  cs.counter = 5;
  const int health = cs.health;
  REQUIRE(health > 6);
  Projectile pr;
  pr.used = true;
  pr.owner = persos.activeSceneIndex;
  pr.damage = 6;
  // World center of the target node (its box, in node space) and the "towards the back" direction (sin heading, -cos heading).
  persos.syncPose(ap);
  back.tree->applyTransforms(ap.root);
  const formats::Vec3 at = back.tree->node(back.node).renderPosition;
  const double yaw = static_cast<double>(ap.yaw) * 0.017453292519943295;
  const float dx = static_cast<float>(std::sin(yaw)), dz = static_cast<float>(-std::cos(yaw));
  const auto segmentThrough = [&](float sign, float y) {
    return std::array<float, 6>{at[0] - sign * 60.0f * dx, y, at[2] - sign * 60.0f * dz, at[0] + sign * 60.0f * dx, y, at[2] + sign * 60.0f * dz};
  };
  // Damage 4: no effect.
  pr.damage = 4;
  CHECK(shooter.strikeForTest(ast, 4, pr, segmentThrough(1.0f, at[1]).data()) == -1);
  CHECK(cs.counter == 5);
  pr.damage = 6;
  // From the front: no hit, +0x58 decreases (without bit 8).
  CHECK(shooter.strikeForTest(ast, 6, pr, segmentThrough(-1.0f, at[1]).data()) == -1);
  CHECK(cs.counter == 4);
  CHECK(cs.health == health);
  // From behind, through the node: the hit lands (bits 8 and 0x800; `UpdateCombatActionState` then picks the state).
  bool struck = false;
  for (float y : {at[1], at[1] - 10.0f, at[1] + 10.0f}) {
    if (shooter.strikeForTest(ast, 6, pr, segmentThrough(1.0f, y).data()) != -1) {
      struck = true;
      break;
    }
  }
  REQUIRE(struck);
  CHECK(cs.health == health - 6);
  CHECK((cs.flags & 0x808u) == 0x808u);
  // With bit 0x800 set: no more hits.
  CHECK(shooter.strikeForTest(ast, 6, pr, segmentThrough(1.0f, at[1]).data()) == -1);
}

TEST_CASE("Fire nodes: UpdatePersoCombatState state 0xC restarts the current action once the target point is reached") {
  FireWorld w;
  if (!w.ready) {
    MESSAGE("OMIKRON_GAME_DIR not set or no playable save: test skipped");
    return;
  }
  GameSession& g = *w.session;
  g.loadAreaForTest(2);  // the DE3_FN area: has a navigation map
  for (int i = 0; i < 3; ++i) g.frame(1.0f);
  PersoSystem& persos = g.persos();
  int demon = -1;
  for (int k = 0; k < PersoSystem::kCount; ++k)
    if (persos.at(k).loaded() && persos.at(k).id == 187) demon = k;
  REQUIRE(demon >= 0);
  // The `FireWorld` test record belonged to the unloaded area: take an area 2 record and give it the first ordinary class (not 7, 10
  // or 0xD) with animations in the area's `.ANI` bank (stat 7, at +0xB0).
  w.fiche = nullptr;
  for (int i = 0; i < kSceneSlotCount && w.fiche == nullptr; ++i) {
    const SceneSlots::Slot& sl = g.slots().slot(i);
    if (!sl.area) continue;
    for (formats::ScenePerso& f : sl.area->persos)
      if (f.id != persos.player()->id && f.id != 187 && f.raw.size() >= 0x10C) {
        w.fiche = &f;
        break;
      }
  }
  REQUIRE(w.fiche != nullptr);
  int32_t ordinary = -1;
  for (int32_t k = 0; k < 64 && ordinary < 0; ++k) {
    if (k == 7 || k == 10 || k == 0xd) continue;
    const formats::AniClass* bank = g.passers().bankClass(k);
    if (bank != nullptr && !bank->animations.empty()) ordinary = k;
  }
  if (ordinary < 0) {
    MESSAGE("no ordinary class in the area 2 bank: test skipped");
    return;
  }
  std::memcpy(w.fiche->raw.data() + 0xB0, &ordinary, 4);
  const int slot = w.spawn("MCG_FN.3DO");
  const formats::Vec3 at = persos.at(demon).position;
  persos.setPosition(slot, at, 0.0f);
  persos.at(slot).state = PersoState::Idle;
  runOpcode(g, 0x50, {-1});
  Shooter& shooter = g.shooter();
  REQUIRE(shooter.combatArrayAllocated());
  REQUIRE(shooter.startCharacterShooting(slot));
  CombatSlot& c = shooter.slotMutable(slot);
  REQUIRE(c.behaviour == 0x424de0u);
  c.health = 100;  // the borrowed record may have no health
  REQUIRE(c.bank != nullptr);
  REQUIRE(!c.bank->animations.empty());
  c.animation = &c.bank->animations.front();  // `DispatchPersoUpdate` needs an animation (a script's first order would set one)
  const Perso& p = g.persos().at(slot);
  c.state = 0xc;
  c.flags &= ~8u;
  c.destination[0] = p.position[0];
  c.destination[1] = p.position[2];
  g.frame(1.0f);
  CHECK(c.state != 0xc);  // `PersoCombatAction(slot, +0x90, 0)` picked the next state
  CHECK(shooter.unsupported().count("UpdatePersoCombatState(0xC)") == 0);
}

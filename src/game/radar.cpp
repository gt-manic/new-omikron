#include "game/radar.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/orig_addr.h"
#include "game/animation_math.h"

namespace omikron::game {

namespace {

constexpr double kDegToRad = 0.017453292519943295;  // 0x4bc2e8 (double)
constexpr double kHalfPi = 1.5707963267948966;      // 0x4bc2f8 (double)
constexpr float kPitch = 90.0f;                     // 0x4c4138: the camera looks down
constexpr float kYawOffset = 180.0f;                // 0x4c413c
constexpr float kRoll = 0.0f;                       // `DAT_004eb8cc`: never written
constexpr float kFocal = 0.7f;                      // 0x4bc2f4: share of the active scene scale
constexpr float kNear = 10.0f;                      // 0x4bc300: closer points are not projected
constexpr float kHeightBand = 118.11024f;           // 0x4c4748: 3 m, segment grey band
constexpr float kMarkerBand = 314.96063f;           // 0x4c474c: 8 m, character red band
constexpr uint8_t kGrayDelta = 0x60, kGrayBase = 0x80, kGraySlope = 0x5F;  // 0x4c4750 / 0x4c4754 / 0x4c4758
constexpr uint8_t kRedBase = 0x80, kRedDelta = 0x60;                       // 0x4c475c / 0x4c4760
constexpr float kMecaDistance = 275.59055f;         // 0x4389cb97
constexpr float kHumanDistance = 354.33072f;        // 0x43b12a55

// MSVCRT `_ftol` (thunk 0x4115a0): 64-bit truncating `FISTP`, result is the low word.
int32_t ftol(double v) {
  if (!std::isfinite(v) || v >= 9223372036854775808.0 || v < -9223372036854775808.0) return 0;
  return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(v))));
}

// 32-bit `IMUL` then `IDIV`: the product keeps its low word.
int32_t muldiv(int32_t a, int32_t b, int32_t c) {
  const int32_t product = static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b));
  if (c == 0) return 0;
  return static_cast<int32_t>(static_cast<int64_t>(product) / c);
}

// `RenderRadarMap`'s dummy scene (`local_1a8`): `ComposeEulerMatrix` matrix at +0x11C, zero translation (+0xEC),
// scale +0xE4 / +0xE8.
struct Camera {
  Mat3 m{};
  float scaleX = 0, scaleY = 0;
  float centerX = 0, centerY = 0;

  // `TransformLocalPoint` (0x442f00): each coordinate is an x87 sum of three products in code order, stored as float.
  std::array<float, 3> transform(float x, float y, float z) const {
    const auto s = [](double a, double b, double c) { return static_cast<float>((a + b) + c); };
    return {s(static_cast<double>(m[0]) * x, static_cast<double>(m[6]) * z, static_cast<double>(m[3]) * y),
            s(static_cast<double>(m[4]) * y, static_cast<double>(m[7]) * z, static_cast<double>(m[1]) * x),
            s(static_cast<double>(m[8]) * z, static_cast<double>(m[5]) * y, static_cast<double>(m[2]) * x)};
  }

  // `ComputeObjectScreenPos` (0x441e50): the inverse depth stays on the x87 stack (1 when depth is zero).
  std::array<float, 2> project(const std::array<float, 3>& p) const {
    const double inv = p[2] == 0.0f ? 1.0 : 1.0 / static_cast<double>(p[2]);
    return {static_cast<float>(static_cast<double>(scaleX) * p[0] * inv + centerX), static_cast<float>(static_cast<double>(scaleY) * p[1] * inv + centerY)};
  }
};

// Segment endpoint grey (0x42f40a to 0x42f4f5): `height` (vertex + player) is compared at x87 precision to the upper
// threshold; the other tests and the slope read its float copy. True when the endpoint is above the player.
bool endpointGray(double height, uint8_t& gray) {
  if (height > kHeightBand) {
    gray = static_cast<uint8_t>(kGrayBase + kGrayDelta);
    return true;
  }
  const float h = static_cast<float>(height);
  const auto slope = [&] { return static_cast<uint8_t>(ftol(static_cast<double>(h) / kHeightBand * kGraySlope + kGrayBase)); };
  if (h > 0.0f) {
    gray = slope();
    return true;
  }
  gray = h > -kHeightBand ? slope() : static_cast<uint8_t>(kGrayBase - kGrayDelta);
  return false;
}

}  // namespace

// Strings 0x4c4884 to 0x4c48f8 are compared with `REPE CMPSB` over their length, terminator included. The old file is
// already freed by `FreeRadarMapFile` in `LoadMap2D`. Marks are cleared only when a map loads. The four cut maps of the
// installation, `GALLERY` and `TETRA4` match no entry: never loaded.
void Radar::load(const std::string& mapName, const std::function<Result<std::vector<uint8_t>>(const std::string& path)>& read) {
  ORIG_ADDR(0x0042ee70);  // LoadRadarMap
  std::string name = mapName;
  if (name.size() >= 3) name.replace(name.size() - 3, 3, "WRE");
  enabled_ = false;
  map_.reset();
  static constexpr std::pair<const char*, float> kScales[] = {
      {"SOUKT.WRE", 472.44095f},   {"SMARKET1.WRE", 492.12598f}, {"SOUKDOCK.WRE", 492.12598f}, {"HAMES.WRE", 452.75592f}, {"ARCHIV03.WRE", 440.9449f},
      {"ARCHIV05.WRE", 440.9449f}, {"TETRADOU.WRE", 492.12598f}, {"TETRA2.WRE", 492.12598f},   {"TETRA3.WRE", 492.12598f},
  };
  const auto known = std::find_if(std::begin(kScales), std::end(kScales), [&](const auto& s) { return name == s.first; });
  if (known == std::end(kScales)) return;
  scale_ = known->second;
  if (read) {
    auto bytes = read("RADAR/" + name);
    if (bytes.ok()) {
      auto parsed = formats::parseWre(bytes.value());
      if (parsed.ok()) map_ = std::move(parsed.value());
    }
  }
  marks_.fill(0);
}

void Radar::setupElement(Element element, int screenWidth, int screenHeight) {
  element_ = element;
  clip_.left = element.x * screenWidth / 640;  // `ScaleWidthToScreen` / `ScaleHeightToScreen`: truncating division
  clip_.top = element.y * screenHeight / 480;
  clip_.right = element.width * screenWidth / 640 + clip_.left;
  clip_.bottom = element.height * screenHeight / 480 + clip_.top;
}

void Radar::setupMecaScreen(int screenWidth, int screenHeight) {
  ORIG_ADDR(0x0042e3a0);  // InitializeShootMecaScreen (radar part)
  enabled_ = true;
  setupElement({0x1C8, 8, 0xAE, 0x83}, screenWidth, screenHeight);
  distance_ = kMecaDistance;
}

void Radar::setupHumanScreen(int screenWidth, int screenHeight) {
  ORIG_ADDR(0x0042e4a0);  // InitializeShootHumanScreen (radar part)
  setupElement({0x1C2, 8, 0xB4, 0xB4}, screenWidth, screenHeight);
  distance_ = kHumanDistance;
}

// The camera sits above the player (`g_flRadarMapScale`), `distance` back along the heading, looking down
// (`ComposeEulerMatrix(90°, heading + 180°, 0)`). A segment is drawn only if both endpoints are at least 10 units in
// front; its priority is 4 + the number of endpoints above the player. The original also computes the vertex height
// min / max (`local_1e0` / `local_1d8`) for nothing.
void Radar::render(const View& view, const std::array<Contact, kSlots>& contacts, render::Ui2dList& list) {
  ORIG_ADDR(0x0042f000);  // RenderRadarMap
  if (!enabled_ || !map_) return;
  const float yaw = static_cast<float>((static_cast<double>(view.yaw) + kYawOffset) * kDegToRad);
  Camera cam;
  cam.m = composeEulerMatrix(static_cast<float>(kPitch * kDegToRad), yaw, static_cast<float>(kRoll * kDegToRad));
  const uint16_t width = static_cast<uint16_t>(clip_.right - clip_.left);
  const uint16_t height = static_cast<uint16_t>(clip_.bottom - clip_.top);
  cam.scaleX = static_cast<float>(static_cast<double>(width) * view.scaleX / view.viewportWidth * kFocal);
  cam.scaleY = static_cast<float>(static_cast<double>(height) * view.scaleY / view.viewportHeight * kFocal);
  cam.centerX = static_cast<float>(static_cast<int32_t>((width >> 1) + clip_.left));
  cam.centerY = static_cast<float>(static_cast<int32_t>((height >> 1) + clip_.top));
  const double angle = static_cast<double>(yaw) - kHalfPi;
  const float lift = static_cast<float>(static_cast<double>(view.player[1]) - scale_);
  const float offsetX = static_cast<float>(std::cos(angle) * distance_ - view.player[0]);
  const float offsetZ = static_cast<float>(std::sin(angle) * distance_ - view.player[2]);
  const auto point = [&](float x, float y, float z, std::array<float, 2>& screen) {
    const std::array<float, 3> p = cam.transform(x, y, z);
    if (!(p[2] >= kNear)) return false;
    screen = cam.project(p);
    return true;
  };

  const auto& vertices = map_->vertices;
  for (const auto& segment : map_->segments) {
    const auto& a = vertices[segment[0]];
    const auto& b = vertices[segment[1]];
    std::array<float, 2> sa{}, sb{};
    const bool va = point(static_cast<float>(static_cast<double>(offsetX) + a[0]), static_cast<float>(static_cast<double>(lift) + a[1]), static_cast<float>(-(static_cast<double>(offsetZ) + a[2])), sa);
    const bool vb = point(static_cast<float>(static_cast<double>(offsetX) + b[0]), static_cast<float>(static_cast<double>(lift) + b[1]), static_cast<float>(-(static_cast<double>(offsetZ) + b[2])), sb);
    if (!va || !vb) continue;
    uint8_t ga = 0, gb = 0;
    int above = endpointGray(static_cast<double>(a[1]) + view.player[1], ga) ? 1 : 0;
    above += endpointGray(static_cast<double>(b[1]) + view.player[1], gb) ? 1 : 0;
    const auto gray = [](uint8_t g) { return (static_cast<uint32_t>(g) << 16) | (static_cast<uint32_t>(g) << 8) | g; };
    clipAndQueue2dLine(ftol(sa[0]), ftol(sa[1]), ftol(sb[0]), ftol(sb[1]), gray(ga), gray(gb), clip_, 4 + above, list);
  }

  std::array<float, 2> s{};
  if (point(static_cast<float>(static_cast<double>(view.player[0]) + offsetX), static_cast<float>(-(static_cast<double>(view.player[1]) - lift)),
            static_cast<float>(-(static_cast<double>(view.player[2]) + offsetZ)), s)) {
    const int32_t x = ftol(s[0]), y = ftol(s[1]);
    queueClippedColorQuad(x - 4, y - 4, x + 4, y + 4, 0, 0, 0xFF, 0, clip_, 6, list);
  }

  for (int i = 0; i < kSlots; ++i) {
    const Contact& c = contacts[static_cast<size_t>(i)];
    if (c.sceneState != 2 || c.player) continue;
    uint8_t red = 0;
    if (marks_[static_cast<size_t>(i)] != 0 && c.state == 0) red = 0x10;
    if (c.state == 3) {
      marks_[static_cast<size_t>(i)] = 1;
      const double drop = static_cast<double>(view.player[1]) - c.position[1];
      const float d = static_cast<float>(drop);
      if (drop > kMarkerBand) red = static_cast<uint8_t>(kRedDelta + kRedBase);
      else if (d > -kMarkerBand) red = static_cast<uint8_t>(ftol(static_cast<double>(kRedBase - kRedDelta - 1) * (static_cast<double>(d) / kMarkerBand)) + kRedBase);
      else red = static_cast<uint8_t>(kRedBase - kRedDelta);
    }
    if (red == 0) continue;
    if (!point(static_cast<float>(static_cast<double>(c.position[0]) + offsetX), static_cast<float>(-(static_cast<double>(c.position[1]) - lift)),
               static_cast<float>(-(static_cast<double>(c.position[2]) + offsetZ)), s))
      continue;
    const int32_t x = ftol(s[0]), y = ftol(s[1]);
    queueClippedColorQuad(x - 4, y - 4, x + 4, y + 4, red, 0, 0, 0, clip_, 5, list);
  }
}

// Rejects when both endpoints are outside on the same side, then clips in X (left, right) and Y (top, bottom) by integer
// interpolation (`IMUL` / `IDIV`); endpoint colors do not change.
void clipAndQueue2dLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color0, uint32_t color1, const Radar::Clip& clip, int priority, render::Ui2dList& list) {
  ORIG_ADDR(0x0042ec80);  // ClipAndQueue2DLine
  const int32_t left = clip.left, top = clip.top, right = clip.right, bottom = clip.bottom;
  if (!((left <= x0 || left <= x1) && (x0 <= right || x1 <= right))) return;
  if (!((top <= y0 || top <= y1) && (y0 <= bottom || y1 <= bottom))) return;
  int32_t ax = x0, ay = y0, bx = x1, by = y1;
  if (ax < left) {
    ay = ay + muldiv(left - ax, by - ay, bx - ax);
    ax = left;
  } else if (bx < left) {
    by = by + muldiv(left - bx, ay - by, ax - bx);
    bx = left;
  }
  if (right < ax) {
    ay = ay + muldiv(right - ax, by - ay, bx - ax);
    ax = right;
  } else if (right < bx) {
    by = by + muldiv(right - bx, ay - by, ax - bx);
    bx = right;
  }
  if (!((top <= ay || top <= by) && (ay <= bottom || by <= bottom))) return;
  if (ay < top) {
    ax = ax + muldiv(top - ay, bx - ax, by - ay);
    ay = top;
  } else if (by < top) {
    bx = bx + muldiv(top - by, ax - bx, ay - by);
    by = top;
  }
  if (bottom < ay) {
    ax = ax + muldiv(bottom - ay, bx - ax, by - ay);
    ay = bottom;
  } else if (bottom < by) {
    bx = bx + muldiv(bottom - by, ax - bx, ay - by);
    by = bottom;
  }
  render::Ui2dLine line;
  line.v = {render::Ui2dVertex{ax, ay, color0}, render::Ui2dVertex{bx, by, color1}};
  line.flags = render::kUi2dGouraud | render::kUi2dWireframe;
  list.queueLine(line, priority);
}

// Vertices in order (left, top), (right, top), (right, bottom), (left, bottom), one 0xAARRGGBB color.
void queueClippedColorQuad(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t r, uint8_t g, uint8_t b, uint8_t a, const Radar::Clip& clip, int priority, render::Ui2dList& list) {
  ORIG_ADDR(0x0042eba0);  // QueueClippedColorQuad
  int32_t left = x0, right = x1, top = y0, bottom = y1;
  if (right < left) std::swap(left, right);
  if (bottom < top) std::swap(top, bottom);
  if (!(left <= clip.right && top <= clip.bottom && clip.left <= right && clip.top <= bottom)) return;
  left = std::max(left, clip.left);
  top = std::max(top, clip.top);
  right = std::min(right, clip.right);
  bottom = std::min(bottom, clip.bottom);
  const uint32_t color = (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | b;
  render::Ui2dQuad quad;
  quad.v = {render::Ui2dVertex{left, top, color}, render::Ui2dVertex{right, top, color}, render::Ui2dVertex{right, bottom, color}, render::Ui2dVertex{left, bottom, color}};
  quad.flags = render::kUi2dAlpha;
  list.queueQuad(quad, priority);
}

}  // namespace omikron::game

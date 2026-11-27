#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <variant>
#include <vector>

namespace omikron::render {

struct NoiseEffect;  // render/screen_noise.h
struct ShiftEffect;  // render/screen_fade_noise.h

// The original's 2D command list: everything drawn after the decor (UI scenes, HUD, menus, text, fades) is queued by a `Queue*`
// function, then run once per frame by `Flush2DRenderList` (0x428b00) by increasing priority (0 to 15). The engine only fills
// the list; a display host walks it.
//
// Execution order (`InsertRenderCommand`, 0x4284b0): a singly linked list sorted by priority, but `g_pRenderCommandHeads[p]`
// keeps the FIRST node of priority p and each new node of priority p is linked RIGHT AFTER it, so equal priorities do NOT run in
// insertion order (A, B, C give A, C, B). The list's very first node is never recorded as a head: the second node of its
// priority goes in front of it and later ones follow the second.

struct Ui2dVertex {
  int32_t x = 0, y = 0;
  uint32_t color = 0;  // D3DCOLOR 0xAARRGGBB; for 2D alpha blending, alpha is the kept BACKGROUND share
};

// Flags of colored primitives (`Render2DPolygon` / `Render2DQuad` / `Render2DLine`).
constexpr uint32_t kUi2dAdditive = 0x01;     // SRCBLEND = ONE, DESTBLEND = ONE
constexpr uint32_t kUi2dSubtractive = 0x02;  // ZERO, INVSRCCOLOR
constexpr uint32_t kUi2dAlpha = 0x04;        // INVSRCALPHA, SRCALPHA
constexpr uint32_t kUi2dGouraud = 0x08;
constexpr uint32_t kUi2dWireframe = 0x10;

struct Ui2dQuad {            // `Queue2DQuadCommand`: 4 vertices (x, y, color), flags (+0x30)
  std::array<Ui2dVertex, 4> v{};
  uint32_t flags = 0;
};
struct Ui2dTriangle {        // `Queue2DPolygonCommand`: 3 vertices, flags (+0x24)
  std::array<Ui2dVertex, 3> v{};
  uint32_t flags = 0;
};
struct Ui2dLine {            // `Queue2DLineCommand`: 2 vertices, flags (+0x18)
  std::array<Ui2dVertex, 2> v{};
  uint32_t flags = 0;
};
struct Ui2dRect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
};
// `QueueSurfaceBlitCommand`: copy of a UI image. Flags: bit 0 source color key, bit 1 destination color key.
struct Ui2dBlit {
  Ui2dRect src, dst;
  int32_t image = 0;
  uint32_t flags = 0;
};
// `QueueTextBlitCommand`: copy of a text surface rectangle (black color key), same rectangle on both sides.
struct Ui2dTextBlit {
  Ui2dRect src, dst;
  uint32_t flags = 0;
};

// `QueueCloudOverlayCommand` (0x428780): copy of the cloud surface (640 x 480, `game/cloud_overlay`, black color key).
// `BlitCloudOverlaySurface` (0x481170): source (0, 0, 0x27F, 0x1DF), destination (0, 0, width - 1, height - 1).
struct Ui2dCloud {
  Ui2dRect src, dst;
};

// `QueueUiNoiseOverlayCommand` (0x4286f0): screen noise overlay (`Render2DUiNoiseOverlay` 0x481090 -> `RenderScreenNoiseOverlay`
// 0x432940: shifted lines and noise dots from `rand()`, on the back buffer). `rect`: {x, y, width, height}; `right` / `bottom`
// hold WIDTH and HEIGHT, as in the original record. `effect`: what `ScreenNoise::render` did for this command, drawn in list
// order (`Ui2dList::generateNoise`); without it the command draws nothing.
struct Ui2dNoise {
  Ui2dRect rect;
  std::shared_ptr<const NoiseEffect> effect;
};

// `QueueSceneLayerCommand` (0x428900, run by `RenderSceneLayerCommand` 0x4812e0): a 3D scene rendered into a screen rectangle.
// World scenes (priorities 0 and 1, full screen) are drawn by the host before the list; UI scenes (object previews, Sneak
// rotating objects, window on the world) are commands of priority `layer - 1`, with the rectangle's depth cleared first
// (`ClearZBufferRect`, priority > 1) and later commands drawn on top.
// `rect`: {x, y, width, height} as in `Ui2dNoise`. `scene`: the original `Scene*`, an opaque id the host resolves (never 0).
// `camera`: the part of the 13-word camera the renderer reads (`CameraObject`: +0x14 position, +0x20 target, +0x2C roll,
// +0x30 fov in degrees). `flags`: record byte +0x50 (bit 0 wireframe, bits 1-3 snow and sand).
struct Ui2dSceneLayer {
  struct Camera {
    std::array<float, 3> position{}, target{};
    float roll = 0, fov = 0;
  };
  Ui2dRect rect;
  int scene = 0;
  Camera camera;
  uint32_t flags = 0;
};

// A WORLD scene layer (`QueueSceneChainLayers`, 0x479c20: neighbour area at priority 0, current area at 1, queued by
// `RenderGameFrame` when `g_bGameActive`, BEFORE the UI screens). The host draws the world before the list, so it is not run,
// but it holds its list slot (first node, layer pool, priority head), which sets the order of same-priority UI commands.
struct Ui2dWorldLayer {};

// Deviation (widescreen, `Ui2dList::placeInFrame`): where a command goes when the 4:3 list is placed on a wider screen.
enum class Ui2dAnchor : uint8_t {
  Frame,  // with the centered frame
  Left,   // glued to the screen's left edge (left HUD elements)
  Right,  // glued to the screen's right edge
};

using Ui2dPayload = std::variant<Ui2dLine, Ui2dTriangle, Ui2dQuad, Ui2dBlit, Ui2dTextBlit, Ui2dCloud, Ui2dNoise, Ui2dSceneLayer, Ui2dWorldLayer>;

class Ui2dList {
 public:
  static constexpr int kPriorities = 16;
  static constexpr size_t kMaxCommands = 0x12FE;  // node pool
  static constexpr size_t kMaxLines = 0x1000, kMaxTriangles = 200, kMaxQuads = 100, kMaxBlits = 0xDC, kMaxTextBlits = 0xDC, kMaxThumbnails = 10, kMaxSceneLayers = 0x10;

  // `Queue*`: true if queued. Refused: priority >= 16, node or kind pool full; for copies, empty source rectangle or destination
  // with `left >= right` (`QueueSurfaceBlitCommand`, `QueueTextBlitCommand`: `[3] > [0]`, `[4] > [1]`, `[6] < [9]`).
  // Deviation: the original's priority test is signed with no lower bound and would index before the table; negatives are refused.
  bool queueLine(const Ui2dLine& line, int priority);
  bool queueTriangle(const Ui2dTriangle& triangle, int priority);
  bool queueQuad(const Ui2dQuad& quad, int priority);
  bool queueBlit(const Ui2dBlit& blit, int priority);
  bool queueTextBlit(const Ui2dTextBlit& blit, int priority);
  // `QueueUiSaveThumbnailCommand` (0x428660): save thumbnail (128 x 96) stretched into `dst`, unkeyed copy by
  // `BlitSaveThumbnailToBackSurface` (0x481000), source (0, 0, 0x7F, 0x5F). Refused: priority >= 16, pool full (10),
  // `dst.left >= dst.right`. `image`: thumbnail image id (`GameSession::screenImage`).
  bool queueThumbnail(const Ui2dRect& dst, int image, int priority);
  // `QueueCloudOverlayCommand`: only the node pool is checked; `screenWidth` / `screenHeight`: `g_dwScreenResolution`.
  // Deviation (widescreen): `sourceWidth` is the widened cloud surface (`CloudOverlay::setMargin`); 640 in the original.
  bool queueCloud(int screenWidth, int screenHeight, int priority, int sourceWidth = 640);
  // `QueueUiNoiseOverlayCommand` (0x4286f0): refused when priority > 15, the blit pool is full (counter read, not incremented)
  // or `rect.left >= rect.right` (x not below width, `[0] < [3]`).
  bool queueNoise(const Ui2dRect& rect, int priority);
  // `Render2DUiNoiseOverlay` (0x481090): `generate(rect)` per noise command, in `Flush2DRenderList` order (the `rand()` order).
  void generateNoise(const std::function<std::shared_ptr<const NoiseEffect>(const Ui2dRect& rect)>& generate);
  // Noise command rectangles in execution order.
  std::vector<Ui2dRect> noiseRects() const;
  // `QueueSceneLayerCommand` (0x428900): refused when priority > 15 (negatives too, see above), node pool full, 16 layers queued,
  // or `layer.scene` null.
  bool queueSceneLayer(const Ui2dSceneLayer& layer, int priority);
  // `QueueSceneChainLayers`: the world layer; same refusals as `queueSceneLayer` without the scene test.
  bool queueWorldLayer(int priority);

  struct Command {
    int priority = 0;
    Ui2dPayload payload;
    Ui2dAnchor anchor = Ui2dAnchor::Frame;
  };
  // Anchor of commands queued next (`Ui2dAnchor::Frame` after `clear`).
  void setAnchor(Ui2dAnchor anchor) { anchor_ = anchor; }
  Ui2dAnchor anchor() const { return anchor_; }
  // Commands in `Flush2DRenderList` execution order.
  std::vector<const Command*> ordered() const;
  // Like `ordered`, from the node that was the head when `Flush2DRenderList` read it (`head()` before `RenderScreenFadeOverlays`);
  // nodes inserted before it are skipped.
  std::vector<const Command*> orderedFrom(int head) const;
  // Commands in `Queue*` call order.
  std::vector<const Command*> insertionOrder() const;
  int head() const { return head_; }  // first node index (-1: empty)
  size_t size() const { return nodes_.size(); }
  // End of `Flush2DRenderList`: resets counters, list, priority heads and the world noise.
  void clear();
  // Deviation (widescreen, `EngineSettings::widescreen`): centers the list, built in a 4:3 frame `frameWidth` wide, on a wider
  // screen. Commands shift by `left`, except colored primitives spanning the whole frame (black page backgrounds, fades, cinema
  // curtain), whose edges go to the screen's. World layers, `worldOverlay` and `worldShift` (full-screen space) stay. Left-anchored
  // commands stay put, right-anchored ones shift by `2 × left`. Frame commands are clipped to the frame, as the original is at its
  // screen edge, so a page slid off screen (`Instance::bothPages`) does not spill into the bars; fully outside ones are skipped.
  void placeInFrame(int left, int frameWidth);

  // `ApplyScreenFadeNoise` (0x432f40): its effect on the surface right after the world layer (priority 1), before all list
  // commands. Null: none. Not a command: the original calls it from `RenderSceneLayerCommand`, which the host replaces for the world.
  std::shared_ptr<const ShiftEffect> worldShift;
  // Drawn by `RenderSceneLayerCommand` right after a world layer's scene, outside the list: weather (`RenderWeatherSnow`: rain
  // streaks via `Render2DPolygon`, flakes via `BlitSurfaceToBackBuffer`). Hosts draw it after the world, before the commands.
  // Empty rectangles are kept (the original's copy fails with `DDERR_INVALIDRECT` and draws nothing).
  std::vector<Ui2dPayload> worldOverlay;

 private:
  struct Node {
    Command command;
    int next = -1;
    bool clipped = false;  // widescreen: fully outside the 4:3 frame (`placeInFrame`), skipped by `ordered`
  };
  bool insert(Ui2dPayload payload, int priority, size_t& poolCount, size_t poolMax);  // `InsertRenderCommand` (0x4284b0), after kind checks
  std::vector<Node> nodes_;
  int head_ = -1;
  std::array<int, kPriorities> heads_{};
  Ui2dAnchor anchor_ = Ui2dAnchor::Frame;
  size_t lines_ = 0, triangles_ = 0, quads_ = 0, blits_ = 0, textBlits_ = 0, thumbnails_ = 0, clouds_ = 0, noises_ = 0, sceneLayers_ = 0;

 public:
  Ui2dList() { heads_.fill(-1); }
};

}  // namespace omikron::render

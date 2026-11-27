#include "render/ui_command_list.h"

#include <algorithm>
#include <climits>
#include <cmath>

#include "core/orig_addr.h"

namespace omikron::render {

namespace {

bool validRects(const Ui2dRect& src, const Ui2dRect& dst) { return src.right > src.left && src.bottom > src.top && dst.left < dst.right; }

// Widescreen: clips a copy to frame x [0, frameWidth], the source following at the copy's scale. False: nothing left.
bool clipRectX(Ui2dRect& src, Ui2dRect& dst, int frameWidth) {
  if (dst.right <= 0 || dst.left >= frameWidth) return false;
  const int dw = dst.right - dst.left, sw = src.right - src.left;
  if (dst.left < 0) src.left += static_cast<int>(static_cast<int64_t>(-dst.left) * sw / dw), dst.left = 0;
  if (dst.right > frameWidth) src.right -= static_cast<int>(static_cast<int64_t>(dst.right - frameWidth) * sw / dw), dst.right = frameWidth;
  return src.right > src.left;
}

// Widescreen: clips a line to x [0, frameWidth], interpolating color for Gouraud. False: fully outside.
bool clipLineX(Ui2dLine& line, int frameWidth) {
  Ui2dVertex& a = line.v[0];
  Ui2dVertex& b = line.v[1];
  if (std::max(a.x, b.x) < 0 || std::min(a.x, b.x) > frameWidth) return false;
  const auto cut = [](Ui2dVertex& out, const Ui2dVertex& in, int edge) {
    const double t = static_cast<double>(edge - out.x) / static_cast<double>(in.x - out.x);
    uint32_t color = 0;
    for (int shift = 0; shift < 32; shift += 8) {
      const double c0 = (out.color >> shift) & 0xFF, c1 = (in.color >> shift) & 0xFF;
      color |= static_cast<uint32_t>(std::lround(c0 + (c1 - c0) * t)) << shift;
    }
    out = {edge, static_cast<int32_t>(std::lround(out.y + (in.y - out.y) * t)), color};
  };
  for (const int edge : {0, frameWidth}) {
    const auto outside = [&](const Ui2dVertex& v) { return edge == 0 ? v.x < 0 : v.x > frameWidth; };
    if (outside(a)) cut(a, b, edge);
    else if (outside(b)) cut(b, a, edge);
  }
  return true;
}

}  // namespace

// The node index is `nodes_.size()`: the pool is filled in order and emptied every frame.
bool Ui2dList::insert(Ui2dPayload payload, int priority, size_t& poolCount, size_t poolMax) {
  ORIG_ADDR(0x004284b0);  // InsertRenderCommand
  if (priority < 0 || priority >= kPriorities || nodes_.size() >= kMaxCommands || poolCount >= poolMax) return false;
  const int index = static_cast<int>(nodes_.size());
  Node node;
  node.command.priority = priority;
  node.command.payload = std::move(payload);
  node.command.anchor = anchor_;
  nodes_.push_back(std::move(node));
  if (index == 0) {
    head_ = 0;  // list's first node: not recorded as its priority's head
    nodes_[0].next = -1;
  } else if (heads_[static_cast<size_t>(priority)] < 0) {
    // First node of this priority (or second of the list): walk to the last node of lower priority.
    int link = -1;  // -1: the link is the list head; otherwise the node whose `next` is the link
    int cur = head_;
    while (nodes_[static_cast<size_t>(cur)].next >= 0 && nodes_[static_cast<size_t>(cur)].command.priority < priority) {
      link = cur;
      cur = nodes_[static_cast<size_t>(cur)].next;
    }
    if (nodes_[static_cast<size_t>(cur)].command.priority < priority) {
      nodes_[static_cast<size_t>(cur)].next = index;  // at the end
      nodes_[static_cast<size_t>(index)].next = -1;
    } else {
      int& slot = link < 0 ? head_ : nodes_[static_cast<size_t>(link)].next;
      nodes_[static_cast<size_t>(index)].next = slot;  // before `cur`
      slot = index;
    }
    heads_[static_cast<size_t>(priority)] = index;
  } else {
    // Priority already has a head: link right after it (the head does not move).
    Node& first = nodes_[static_cast<size_t>(heads_[static_cast<size_t>(priority)])];
    nodes_[static_cast<size_t>(index)].next = first.next;
    first.next = index;
  }
  ++poolCount;
  return true;
}

bool Ui2dList::queueLine(const Ui2dLine& line, int priority) {
  ORIG_ADDR(0x00428430);  // Queue2DLineCommand
  return insert(line, priority, lines_, kMaxLines);
}
bool Ui2dList::queueTriangle(const Ui2dTriangle& triangle, int priority) {
  ORIG_ADDR(0x00428560);  // Queue2DPolygonCommand
  return insert(triangle, priority, triangles_, kMaxTriangles);
}
bool Ui2dList::queueQuad(const Ui2dQuad& quad, int priority) {
  ORIG_ADDR(0x004285e0);  // Queue2DQuadCommand
  return insert(quad, priority, quads_, kMaxQuads);
}
bool Ui2dList::queueBlit(const Ui2dBlit& blit, int priority) {
  ORIG_ADDR(0x004287a0);  // QueueSurfaceBlitCommand
  if (!validRects(blit.src, blit.dst)) return false;
  return insert(blit, priority, blits_, kMaxBlits);
}
bool Ui2dList::queueTextBlit(const Ui2dTextBlit& blit, int priority) {
  ORIG_ADDR(0x00428850);  // QueueTextBlitCommand
  if (!validRects(blit.src, blit.dst)) return false;
  return insert(blit, priority, textBlits_, kMaxTextBlits);
}

// Pool of 10 records of 0x18 bytes; refused when `[0] >= [3]`.
bool Ui2dList::queueThumbnail(const Ui2dRect& dst, int image, int priority) {
  ORIG_ADDR(0x00428660);  // QueueUiSaveThumbnailCommand
  if (dst.left >= dst.right) return false;
  Ui2dBlit blit;
  blit.src = {0, 0, 0x7F, 0x5F};
  blit.dst = dst;
  blit.image = image;
  blit.flags = 0;
  return insert(blit, priority, thumbnails_, kMaxThumbnails);
}

// No pool of its own: only `InsertRenderCommand` refuses.
bool Ui2dList::queueCloud(int screenWidth, int screenHeight, int priority, int sourceWidth) {
  ORIG_ADDR(0x00428780);  // QueueCloudOverlayCommand
  Ui2dCloud cloud;
  cloud.src = {0, 0, sourceWidth - 1, 0x1DF};
  cloud.dst = {0, 0, screenWidth - 1, screenHeight - 1};
  return insert(cloud, priority, clouds_, kMaxCommands);
}

bool Ui2dList::queueNoise(const Ui2dRect& rect, int priority) {
  ORIG_ADDR(0x004286f0);  // QueueUiNoiseOverlayCommand
  if (priority >= kPriorities || priority < 0 || blits_ >= kMaxBlits) return false;
  if (!(rect.left < rect.right)) return false;
  return insert(Ui2dNoise{rect, nullptr}, priority, noises_, kMaxCommands);
}

// Layer pool of 16 records of 0x54 bytes; the node pool test comes before the layer test, as in the original.
bool Ui2dList::queueSceneLayer(const Ui2dSceneLayer& layer, int priority) {
  ORIG_ADDR(0x00428900);  // QueueSceneLayerCommand
  if (priority >= kPriorities || priority < 0 || nodes_.size() >= kMaxCommands || sceneLayers_ >= kMaxSceneLayers || layer.scene == 0) return false;
  return insert(layer, priority, sceneLayers_, kMaxSceneLayers);
}

// The world node must precede UI nodes: the pause screen queues its veil before the logo and texts, and they only draw in the
// right order if a priority-12 head was recorded, i.e. the veil is not the list's first node.
bool Ui2dList::queueWorldLayer(int priority) {
  ORIG_ADDR(0x00479c20);  // QueueSceneChainLayers
  if (priority >= kPriorities || priority < 0 || nodes_.size() >= kMaxCommands || sceneLayers_ >= kMaxSceneLayers) return false;
  return insert(Ui2dWorldLayer{}, priority, sceneLayers_, kMaxSceneLayers);
}

std::vector<const Ui2dList::Command*> Ui2dList::orderedFrom(int head) const {
  std::vector<const Command*> out;
  for (int i = head; i >= 0; i = nodes_[static_cast<size_t>(i)].next)
    if (!nodes_[static_cast<size_t>(i)].clipped) out.push_back(&nodes_[static_cast<size_t>(i)].command);
  return out;
}

void Ui2dList::generateNoise(const std::function<std::shared_ptr<const NoiseEffect>(const Ui2dRect& rect)>& generate) {
  for (int i = head_; i >= 0; i = nodes_[static_cast<size_t>(i)].next) {
    if (auto* noise = std::get_if<Ui2dNoise>(&nodes_[static_cast<size_t>(i)].command.payload)) noise->effect = generate(noise->rect);
  }
}

std::vector<Ui2dRect> Ui2dList::noiseRects() const {
  std::vector<Ui2dRect> out;
  for (int i = head_; i >= 0; i = nodes_[static_cast<size_t>(i)].next) {
    if (const auto* noise = std::get_if<Ui2dNoise>(&nodes_[static_cast<size_t>(i)].command.payload)) out.push_back(noise->rect);
  }
  return out;
}

std::vector<const Ui2dList::Command*> Ui2dList::insertionOrder() const {
  std::vector<const Command*> out;
  out.reserve(nodes_.size());
  for (const Node& n : nodes_) out.push_back(&n.command);
  return out;
}

std::vector<const Ui2dList::Command*> Ui2dList::ordered() const { return orderedFrom(head_); }

void Ui2dList::clear() {
  nodes_.clear();
  head_ = -1;
  heads_.fill(-1);
  anchor_ = Ui2dAnchor::Frame;
  lines_ = triangles_ = quads_ = blits_ = textBlits_ = thumbnails_ = clouds_ = noises_ = sceneLayers_ = 0;
  worldShift.reset();
  worldOverlay.clear();
}

void Ui2dList::placeInFrame(int left, int frameWidth) {
  if (left == 0) return;
  for (Node& node : nodes_) {
    const Ui2dAnchor anchor = node.command.anchor;
    const bool frame = anchor == Ui2dAnchor::Frame;
    const int shift = anchor == Ui2dAnchor::Left ? 0 : anchor == Ui2dAnchor::Right ? 2 * left : left;
    const auto place = [&](auto& vertices, bool canStretch, bool wireframe) {
      int lo = INT_MAX, hi = INT_MIN;
      for (const Ui2dVertex& v : vertices) {
        lo = std::min(lo, v.x);
        hi = std::max(hi, v.x);
      }
      const bool stretch = frame && canStretch && lo <= 0 && hi >= frameWidth;  // frame edge to edge: screen edge to edge
      if (frame && !stretch) {  // the original's screen edge: nothing outside the frame is drawn in the bars
        if (hi <= 0 || lo >= frameWidth) {
          node.clipped = true;
          return;
        }
        // Filled upright rectangles clip exactly; slanted or wireframe polygons across the edge stay whole (rare: page slides).
        const bool upright = std::all_of(vertices.begin(), vertices.end(), [&](const Ui2dVertex& v) { return v.x == lo || v.x == hi; });
        if (upright && !wireframe)
          for (Ui2dVertex& v : vertices) v.x = std::clamp(v.x, 0, frameWidth);
      }
      for (Ui2dVertex& v : vertices) v.x = !stretch ? v.x + shift : v.x <= 0 ? v.x : v.x >= frameWidth ? v.x + 2 * left : v.x + left;
    };
    Ui2dPayload& p = node.command.payload;
    if (frame) {
      bool kept = true;
      if (auto* l = std::get_if<Ui2dLine>(&p)) kept = clipLineX(*l, frameWidth);
      else if (auto* b = std::get_if<Ui2dBlit>(&p)) kept = clipRectX(b->src, b->dst, frameWidth);
      else if (auto* tb = std::get_if<Ui2dTextBlit>(&p)) kept = clipRectX(tb->src, tb->dst, frameWidth);
      if (!kept) {
        node.clipped = true;
        continue;
      }
    }
    if (auto* q = std::get_if<Ui2dQuad>(&p)) place(q->v, true, (q->flags & kUi2dWireframe) != 0);
    else if (auto* t = std::get_if<Ui2dTriangle>(&p)) place(t->v, true, (t->flags & kUi2dWireframe) != 0);
    else if (auto* l = std::get_if<Ui2dLine>(&p)) place(l->v, false, false);
    else if (auto* b = std::get_if<Ui2dBlit>(&p)) b->dst.left += shift, b->dst.right += shift;
    else if (auto* tb = std::get_if<Ui2dTextBlit>(&p)) tb->dst.left += shift, tb->dst.right += shift;  // source stays in the text surface
    else if (auto* cl = std::get_if<Ui2dCloud>(&p)) cl->dst.left += shift, cl->dst.right += shift;
    else if (auto* n = std::get_if<Ui2dNoise>(&p)) n->rect.left += shift;  // {x, y, width, height}
    else if (auto* s = std::get_if<Ui2dSceneLayer>(&p)) s->rect.left += shift;
  }
}

}  // namespace omikron::render

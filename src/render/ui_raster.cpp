#include "render/ui_raster.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "render/screen_fade_noise.h"
#include "render/screen_noise.h"

namespace omikron::render {

namespace {

struct Rgb {
  int r, g, b;
};

Rgb fromColor(uint32_t argb) { return {static_cast<int>((argb >> 16) & 0xFF), static_cast<int>((argb >> 8) & 0xFF), static_cast<int>(argb & 0xFF)}; }

uint32_t pack(int r, int g, int b) {
  return 0xFF000000u | static_cast<uint32_t>(std::clamp(b, 0, 255)) << 16 | static_cast<uint32_t>(std::clamp(g, 0, 255)) << 8 | static_cast<uint32_t>(std::clamp(r, 0, 255));
}

void blend(RasterImage& img, int x, int y, uint32_t argb, uint32_t flags) {
  if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
  uint32_t& dst = img.pixels[static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)];
  const Rgb s = fromColor(argb);
  const int d[3] = {static_cast<int>(dst & 0xFF), static_cast<int>((dst >> 8) & 0xFF), static_cast<int>((dst >> 16) & 0xFF)};
  if (flags & kUi2dAdditive) {
    dst = pack(d[0] + s.r, d[1] + s.g, d[2] + s.b);
  } else if (flags & kUi2dSubtractive) {
    dst = pack(d[0] * (255 - s.r) / 255, d[1] * (255 - s.g) / 255, d[2] * (255 - s.b) / 255);
  } else if (flags & kUi2dAlpha) {
    const int a = static_cast<int>(argb >> 24);  // kept background share
    dst = pack((s.r * (255 - a) + d[0] * a) / 255, (s.g * (255 - a) + d[1] * a) / 255, (s.b * (255 - a) + d[2] * a) / 255);
  } else {
    dst = pack(s.r, s.g, s.b);
  }
}

void line(RasterImage& img, int x0, int y0, int x1, int y1, uint32_t color, uint32_t flags) {
  const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    blend(img, x0, y0, color, flags);
    if (x0 == x1 && y0 == y1) break;
    const int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}

// Filled triangle, approximate top-left rule: a pixel is inside if its center is. `kUi2dGouraud` interpolates vertex colors,
// otherwise `color` (the first vertex).
void triangle(RasterImage& img, const Ui2dVertex& a, const Ui2dVertex& b, const Ui2dVertex& c, uint32_t color, uint32_t flags) {
  const int minX = std::max(0, std::min({a.x, b.x, c.x})), maxX = std::min(img.width - 1, std::max({a.x, b.x, c.x}));
  const int minY = std::max(0, std::min({a.y, b.y, c.y})), maxY = std::min(img.height - 1, std::max({a.y, b.y, c.y}));
  const auto edge = [](const Ui2dVertex& p, const Ui2dVertex& q, double x, double y) { return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x); };
  const double area = edge(a, b, c.x, c.y);
  if (area == 0) return;
  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      const double px = x + 0.5, py = y + 0.5;
      double w0 = edge(b, c, px, py), w1 = edge(c, a, px, py), w2 = edge(a, b, px, py);
      if (area < 0) {
        w0 = -w0;
        w1 = -w1;
        w2 = -w2;
      }
      if (w0 >= 0 && w1 >= 0 && w2 >= 0) {
        if (flags & kUi2dGouraud) {  // all four channels, alpha included
          const double sum = w0 + w1 + w2;
          const auto mix = [&](int shift) {
            const double v = (w0 * static_cast<double>((a.color >> shift) & 0xFF) + w1 * static_cast<double>((b.color >> shift) & 0xFF) + w2 * static_cast<double>((c.color >> shift) & 0xFF)) / sum;
            return static_cast<uint32_t>(std::lround(v));
          };
          blend(img, x, y, mix(24) << 24 | mix(16) << 16 | mix(8) << 8 | mix(0), flags);
        } else {
          blend(img, x, y, color, flags);
        }
      }
    }
  }
}

void copyRect(RasterImage& img, const Ui2dRect& src, const Ui2dRect& dst, int srcWidth, int srcHeight, const std::function<uint32_t(int, int)>& fetch, bool keyed) {
  const int dw = dst.right - dst.left, dh = dst.bottom - dst.top, sw = src.right - src.left, sh = src.bottom - src.top;
  if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
  for (int y = 0; y < dh; ++y) {
    const int dy = dst.top + y;
    if (dy < 0 || dy >= img.height) continue;
    const int sy = src.top + y * sh / dh;
    if (sy < 0 || sy >= srcHeight) continue;
    for (int x = 0; x < dw; ++x) {
      const int dx = dst.left + x;
      if (dx < 0 || dx >= img.width) continue;
      const int sx = src.left + x * sw / dw;
      if (sx < 0 || sx >= srcWidth) continue;
      const uint32_t px = fetch(sx, sy);
      if (keyed && (px >> 24) == 0) continue;
      img.pixels[static_cast<size_t>(dy) * static_cast<size_t>(img.width) + static_cast<size_t>(dx)] = px | 0xFF000000u;
    }
  }
}

}  // namespace

void rasterize(const Ui2dList& list, RasterImage& target, const RasterSources& sources) {
  // `ApplyScreenFadeNoise`: the combat-log noise alters the world, already drawn by the host, before any list command.
  if (list.worldShift && list.worldShift->pitch == target.width) applyShift(*list.worldShift, target.pixels, target.width, target.height);
  const auto draw = [&](const Ui2dPayload& payload) {
    if (const auto* q = std::get_if<Ui2dQuad>(&payload)) {
      const uint32_t color = q->v[0].color;  // flat shading
      if (q->flags & kUi2dWireframe) {
        for (int i = 0; i < 4; ++i) line(target, q->v[static_cast<size_t>(i)].x, q->v[static_cast<size_t>(i)].y, q->v[static_cast<size_t>((i + 1) % 4)].x, q->v[static_cast<size_t>((i + 1) % 4)].y, color, q->flags);
      } else {
        triangle(target, q->v[0], q->v[1], q->v[2], color, q->flags);  // diagonal v0 - v2
        triangle(target, q->v[0], q->v[3], q->v[2], color, q->flags);
      }
    } else if (const auto* t = std::get_if<Ui2dTriangle>(&payload)) {
      if (t->flags & kUi2dWireframe) {
        for (int i = 0; i < 3; ++i) line(target, t->v[static_cast<size_t>(i)].x, t->v[static_cast<size_t>(i)].y, t->v[static_cast<size_t>((i + 1) % 3)].x, t->v[static_cast<size_t>((i + 1) % 3)].y, t->v[0].color, t->flags);
      } else {
        triangle(target, t->v[0], t->v[1], t->v[2], t->v[0].color, t->flags);
      }
    } else if (const auto* l = std::get_if<Ui2dLine>(&payload)) {
      line(target, l->v[0].x, l->v[0].y, l->v[1].x, l->v[1].y, l->v[0].color, l->flags);
    } else if (const auto* b = std::get_if<Ui2dBlit>(&payload)) {
      const formats::Bitmap* image = sources.images ? sources.images(b->image) : nullptr;
      if (image == nullptr) return;
      copyRect(target, b->src, b->dst, image->width, image->height, [&](int x, int y) { return image->pixels[static_cast<size_t>(y) * static_cast<size_t>(image->width) + static_cast<size_t>(x)]; }, (b->flags & 1) != 0);
    } else if (const auto* cl = std::get_if<Ui2dCloud>(&payload)) {
      if (sources.cloud == nullptr) return;
      const formats::Bitmap& cloud = *sources.cloud;
      copyRect(target, cl->src, cl->dst, cloud.width, cloud.height, [&](int x, int y) { return cloud.pixels[static_cast<size_t>(y) * static_cast<size_t>(cloud.width) + static_cast<size_t>(x)]; }, true);
    } else if (const auto* nz = std::get_if<Ui2dNoise>(&payload)) {
      // `Render2DUiNoiseOverlay` alters the back buffer in order; it assumes the image's logical space (pitch = width).
      if (nz->effect && nz->effect->pitch == target.width) applyNoise(*nz->effect, target.pixels, target.width, target.height);
    } else if (const auto* sl = std::get_if<Ui2dSceneLayer>(&payload)) {
      if (sources.sceneLayer) sources.sceneLayer(*sl, target);
    } else if (const auto* tb = std::get_if<Ui2dTextBlit>(&payload)) {
      if (sources.text == nullptr) return;
      const game::TextSurface& text = *sources.text;
      copyRect(target, tb->src, tb->dst, text.width, text.height, [&](int x, int y) { return text.pixels[static_cast<size_t>(y) * static_cast<size_t>(text.width) + static_cast<size_t>(x)]; }, true);
    }
  };
  // Weather, drawn by the world layer command right after its scene.
  for (const Ui2dPayload& payload : list.worldOverlay) draw(payload);
  for (const Ui2dList::Command* c : list.ordered()) draw(c->payload);
}

bool writeBmp(const RasterImage& image, const char* path) {
  FILE* f = std::fopen(path, "wb");
  if (!f) return false;
  const int stride = (image.width * 3 + 3) & ~3;
  const uint32_t size = 54 + static_cast<uint32_t>(stride) * static_cast<uint32_t>(image.height);
  uint8_t header[54] = {'B', 'M'};
  const auto put = [&](int at, uint32_t v) {
    for (int i = 0; i < 4; ++i) header[at + i] = static_cast<uint8_t>(v >> (8 * i));
  };
  put(2, size);
  put(10, 54);
  put(14, 40);
  put(18, static_cast<uint32_t>(image.width));
  put(22, static_cast<uint32_t>(image.height));
  header[26] = 1;
  header[28] = 24;
  put(34, static_cast<uint32_t>(stride) * static_cast<uint32_t>(image.height));
  std::fwrite(header, 1, 54, f);
  std::vector<uint8_t> row(static_cast<size_t>(stride), 0);
  for (int y = image.height - 1; y >= 0; --y) {
    for (int x = 0; x < image.width; ++x) {
      const uint32_t p = image.pixels[static_cast<size_t>(y) * static_cast<size_t>(image.width) + static_cast<size_t>(x)];
      row[static_cast<size_t>(x) * 3] = static_cast<uint8_t>(p >> 16);
      row[static_cast<size_t>(x) * 3 + 1] = static_cast<uint8_t>(p >> 8);
      row[static_cast<size_t>(x) * 3 + 2] = static_cast<uint8_t>(p);
    }
    std::fwrite(row.data(), 1, row.size(), f);
  }
  std::fclose(f);
  return true;
}

}  // namespace omikron::render

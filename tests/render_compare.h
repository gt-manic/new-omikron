#pragma once

// Compares an engine render with a frame of the original (TSV: the camera, then the 3D draws with pretransformed vertices).

#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "render/draw_list.h"
#include "render/projection.h"

namespace rendercmp {

struct Tri {
  float x[3], y[3], z[3], u[3], v[3];  // z: view depth (1 / rhw)
  float u2[3] = {}, v2[3] = {};        // second UV set (environment map, FVF 0x2C4)
  bool environment = false;            // the draw uses FVF 0x2C4
  uint32_t diffuse[3];
  int scene = 0, texture = 0;
};

struct Captured {
  omikron::render::SceneView view;
  std::vector<Tri> tris;
  std::map<std::pair<long, long>, std::vector<int>> grid;  // 1-pixel cell of the first vertex -> triangles
};

inline bool load(const std::string& path, Captured& out) {
  std::ifstream in(path);
  if (!in.good()) return false;
  std::string line;
  int scene = 0, texture = 0;
  bool environment = false;
  struct Pending { std::vector<std::array<float, 6>> v; std::vector<uint32_t> d; std::vector<std::array<float, 2>> v2; };
  Pending pending;
  const auto flush = [&] {
    for (size_t i = 0; i + 2 < pending.v.size(); i += 3) {
      Tri t;
      for (size_t k = 0; k < 3; ++k) {
        t.x[k] = pending.v[i + k][0];
        t.y[k] = pending.v[i + k][1];
        t.z[k] = 1.0f / pending.v[i + k][2];
        t.u[k] = pending.v[i + k][3];
        t.v[k] = pending.v[i + k][4];
        t.diffuse[k] = pending.d[i + k];
        t.u2[k] = pending.v2[i + k][0];
        t.v2[k] = pending.v2[i + k][1];
      }
      t.scene = scene;
      t.texture = texture;
      t.environment = environment;
      out.grid[{std::lround(std::floor(t.x[0])), std::lround(std::floor(t.y[0]))}].push_back(static_cast<int>(out.tris.size()));
      out.tris.push_back(t);
    }
    pending = {};
  };
  while (std::getline(in, line)) {
    std::istringstream ss(line);
    std::string tag, f;
    std::getline(ss, tag, '\t');
    if (tag == "CAM") {
      float c[8];
      for (float& v : c) { std::getline(ss, f, '\t'); v = std::stof(f); }
      for (int k = 0; k < 3; ++k) { out.view.cameraPosition[k] = c[k]; out.view.cameraTarget[k] = c[3 + k]; }
      out.view.roll = c[6];
      out.view.fov = c[7];
    } else if (tag == "DRAW") {
      flush();
      std::getline(ss, f, '\t'); scene = std::stoi(f);
      std::getline(ss, f, '\t'); texture = f == "None" ? -1 : std::stoi(f);
      environment = false;
      std::getline(ss, f, '\t');  // vertex count
      if (std::getline(ss, f, '\t')) environment = f == "0x2c4";
    } else if (tag == "V") {
      std::string a, b, c, d, e, g;
      std::getline(ss, a, '\t'); std::getline(ss, b, '\t'); std::getline(ss, c, '\t'); std::getline(ss, d, '\t'); std::getline(ss, e, '\t'); std::getline(ss, g, '\t');
      pending.v.push_back({std::stof(a), std::stof(b), std::stof(c), std::stof(e), std::stof(g), 0});
      pending.d.push_back(static_cast<uint32_t>(std::stoul(d)));
      std::string u2, v2;
      if (std::getline(ss, u2, '\t') && std::getline(ss, v2, '\t')) pending.v2.push_back({std::stof(u2), std::stof(v2)});
      else pending.v2.push_back({0.0f, 0.0f});
    }
  }
  flush();
  return !out.tris.empty();
}

// The original triangle whose three vertices are within 0.05 pixel and 0.01 % depth of `q`'s (the first one, or the one
// with the same color if any); -1 otherwise.
inline int lookup(const Captured& c, const omikron::render::DrawVertex* q, double* outXY = nullptr, double* outZ = nullptr) {
  int best = -1;
  bool bestSame = false;
  const long cx = std::lround(std::floor(q[0].x)), cy = std::lround(std::floor(q[0].y));
  for (long dx = -1; dx <= 1 && !bestSame; ++dx)
    for (long dy = -1; dy <= 1 && !bestSame; ++dy) {
      const auto it = c.grid.find({cx + dx, cy + dy});
      if (it == c.grid.end()) continue;
      for (const int index : it->second) {
        const Tri& t = c.tris[static_cast<size_t>(index)];
        double exy = 0, ez = 0;
        for (int k = 0; k < 3; ++k) {
          exy = std::max({exy, std::fabs(static_cast<double>(q[k].x) - t.x[k]), std::fabs(static_cast<double>(q[k].y) - t.y[k])});
          ez = std::max(ez, std::fabs(static_cast<double>(q[k].viewZ) - t.z[k]) / t.z[k]);
        }
        if (!(exy < 0.05 && ez < 1e-4)) continue;
        bool same = true;
        for (int k = 0; k < 3; ++k) same = same && (q[k].diffuse & 0xFFFFFF) == (t.diffuse[k] & 0xFFFFFF);
        if (best < 0 || (same && !bestSame)) {
          best = index;
          bestSame = same;
          if (outXY) *outXY = exy;
          if (outZ) *outZ = ez;
        }
        if (bestSame) break;
      }
    }
  return best;
}

}  // namespace rendercmp

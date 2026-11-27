#pragma once

// Vortex scene effects recorded from the original (`tools/export_effect_frames.py` -> `tests/data/vortex_effects_golden.tsv`):
// the effect functions' `rand()` calls per frame (caller, value) and, for captured frames, the EFFECTS1 / EFFECTS2 / EFFECTS3
// sprite draws as pretransformed vertices (x, y, 1 / z, diffuse, u, v).

#include <cstdint>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace vortexgolden {

// Recorded effect data: `rand()` calls per frame (caller, value) and EFFECTS* texture draws.
struct Golden {
  struct Rand {
    uint32_t caller;
    int value;
  };
  std::map<uint32_t, std::vector<Rand>> rands;
  struct Vertex {
    double x, y, rhw;
    uint32_t diffuse;
    double u, v;
  };
  struct Draw {
    uint32_t frame;
    std::string texture;
    std::vector<Vertex> vertices;
  };
  std::vector<Draw> draws;
};

inline std::string path() { return std::string(OMIKRON_ORACLE_DATA_DIR) + "/vortex_effects_golden.tsv"; }

// False when the recording is absent (public copies).
inline bool present() { return std::ifstream(path()).good(); }

inline Golden load() {
  Golden g;
  std::ifstream in(path());
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ls(line);
    std::string kind;
    std::getline(ls, kind, '\t');
    if (kind == "RAND") {
      uint32_t frame = 0;
      std::string caller;
      int value = 0;
      ls >> frame >> caller >> value;
      g.rands[frame].push_back({static_cast<uint32_t>(std::stoul(caller, nullptr, 16)), value});
    } else if (kind == "DRAW") {
      Golden::Draw d;
      size_t count = 0;
      ls >> d.frame >> d.texture >> count;
      g.draws.push_back(std::move(d));
    } else if (kind == "V") {
      Golden::Vertex v{};
      std::string diffuse;
      ls >> v.x >> v.y >> v.rhw >> diffuse >> v.u >> v.v;
      v.diffuse = static_cast<uint32_t>(std::stoul(diffuse, nullptr, 16));
      g.draws.back().vertices.push_back(v);
    }
  }
  return g;
}

}  // namespace vortexgolden

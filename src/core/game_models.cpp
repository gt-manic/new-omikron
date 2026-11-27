#include "core/game_models.h"

#include <algorithm>
#include <cctype>

namespace omikron {

std::vector<std::string> listThreeDoModels(const GameFiles& files) {
  std::vector<std::string> models;
  for (const char* dir : {"DECORS", "OBJETS", "PERSOS", "MISC"}) {
    const auto names = files.list(std::string("MESHES/") + dir);
    if (!names) continue;
    for (const std::string& name : names.value()) {
      std::string lower = name;
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".3do") == 0) {
        models.push_back(std::string(dir) + "/" + name);
      }
    }
  }
  return models;
}

}  // namespace omikron

#pragma once

#include <string>
#include <vector>

#include "core/game_files.h"

namespace omikron {

// `.3DO` models of the installation (MESHES/DECORS, OBJETS, PERSOS, MISC) as "DECORS/ABar06.3DO", sorted by folder then
// name. Unreadable folders are skipped.
std::vector<std::string> listThreeDoModels(const GameFiles& files);

}  // namespace omikron

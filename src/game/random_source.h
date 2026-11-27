#pragma once

#include <cstdint>
#include <functional>

#include "core/game_random.h"

namespace omikron::game {

// The main-thread `rand()` used by shooting combat, the navigation map and the crowd. `caller` is the `Runtime.exe` address
// following the call (the trace identifier). A replay replaces `fn` to serve trace values (particles, 3D sound and the crowd
// draw from the same stream).
struct RandomSource {
  GameRandom* game = nullptr;
  std::function<int(uint32_t caller)> fn;
  int rand(uint32_t caller) {
    if (fn) return fn(caller);
    return game != nullptr ? game->rand(caller) : 0;
  }
};

}  // namespace omikron::game

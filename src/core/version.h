#pragma once

#include <string_view>

namespace omikron {

// Engine version (semver from `git describe`, see cmake/version.cmake), shown in logs and the debug panel.
std::string_view engineVersion();

}  // namespace omikron

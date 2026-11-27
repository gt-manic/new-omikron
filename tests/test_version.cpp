#include <doctest/doctest.h>

#include "core/version.h"

TEST_CASE("Version: engine version is not empty") {
  CHECK_FALSE(omikron::engineVersion().empty());
}

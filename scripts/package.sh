#!/bin/sh
# Builds the game's distribution package for this system (macOS: .dmg, Linux: .tar.gz; see cmake/packaging.cmake) in build/<preset>/package.
# Requires: same as scripts/ci.sh. Usage: scripts/package.sh [preset]   (default: release)
set -eu

PRESET="${1:-release}"

if [ -z "${VCPKG_ROOT:-}" ]; then
  echo "VCPKG_ROOT is not set" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

cmake --preset "$PRESET"
cmake --build --preset "$PRESET"
cd "build/$PRESET"
rm -rf package
cpack --config CPackConfig.cmake

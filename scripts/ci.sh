#!/bin/sh
# CI steps: configure, build, test. The same script runs locally and on the server.
# Requires: cmake, ninja, a C++20 compiler, pkg-config, and VCPKG_ROOT pointing to a vcpkg clone.
# Usage: scripts/ci.sh [preset]   (default: debug, with ASan + UBSan)
set -eu

PRESET="${1:-debug}"

if [ -z "${VCPKG_ROOT:-}" ]; then
  echo "VCPKG_ROOT is not set" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

cmake --preset "$PRESET"
cmake --build --preset "$PRESET"
ctest --preset "$PRESET"

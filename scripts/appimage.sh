#!/bin/sh
# Builds the game's AppImage (Linux x86-64) from the .tar.gz made by scripts/package.sh, in the same folder:
# new-omikron-<version>-linux-x86_64.AppImage. A single executable file, same binary as the .tar.gz (glibc only, see CMakeLists.txt).
# Tools (not in the repository): APPIMAGETOOL = appimagetool-x86_64.AppImage (github.com/AppImage/appimagetool) and APPIMAGE_RUNTIME = the
# type 2 runtime runtime-x86_64 (github.com/AppImage/type2-runtime), passed explicitly so appimagetool does not download it every time.
# Usage: scripts/appimage.sh [preset]   (default: release; run scripts/package.sh first)
set -eu

PRESET="${1:-release}"

for variable in APPIMAGETOOL APPIMAGE_RUNTIME; do
  eval "value=\${$variable:-}"
  if [ -z "$value" ] || [ ! -f "$value" ]; then
    echo "$variable is not set or does not name a file" >&2
    exit 1
  fi
done

cd "$(dirname "$0")/../build/$PRESET/package"

set -- new-omikron-*-linux-x86_64.tar.gz
if [ $# -ne 1 ] || [ ! -f "$1" ]; then
  echo "expected exactly one new-omikron-*-linux-x86_64.tar.gz in $(pwd): run scripts/package.sh" >&2
  exit 1
fi
name="${1%.tar.gz}"
version="${name#new-omikron-}"
version="${version%-linux-x86_64}"

rm -rf AppDir "$name.AppImage"
mkdir -p AppDir/usr/bin AppDir/usr/share/doc/new-omikron AppDir/usr/share/applications AppDir/usr/share/icons/hicolor/256x256/apps
tar -xzf "$1"
cp "$name/new-omikron" AppDir/usr/bin/
cp "$name/README.txt" "$name/LICENSE.txt" "$name/THIRD_PARTY_LICENSES.txt" AppDir/usr/share/doc/new-omikron/
cp "$name/new-omikron.desktop" AppDir/usr/share/applications/
cp "$name/new-omikron.png" AppDir/usr/share/icons/hicolor/256x256/apps/
rm -rf "$name"
# AppDir root: the .desktop, the icon and AppRun (the entry point), as the format requires.
ln -s usr/share/applications/new-omikron.desktop AppDir/new-omikron.desktop
ln -s usr/share/icons/hicolor/256x256/apps/new-omikron.png AppDir/new-omikron.png
ln -s new-omikron.png AppDir/.DirIcon
ln -s usr/bin/new-omikron AppDir/AppRun

# appimagetool is itself an AppImage: APPIMAGE_EXTRACT_AND_RUN runs it without FUSE (runners, containers). -n: no AppStream metadata.
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 VERSION="$version" \
  "$APPIMAGETOOL" -n --runtime-file "$APPIMAGE_RUNTIME" AppDir "$name.AppImage"
rm -rf AppDir
echo "AppImage: $(pwd)/$name.AppImage"

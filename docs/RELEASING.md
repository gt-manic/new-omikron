# Packages and releases

## Distribution packages

`scripts/package.sh` (macOS, Linux) and `scripts\package.ps1` (Windows) build the release preset and the game package in
`build/<preset>/package` (`cmake/packaging.cmake`):

- macOS: `.dmg` (`new-omikron.app`, ad hoc signed, macOS 13 minimum, Apple Silicon).
- Windows: `.zip` (x64, or ARM64 with `windows-arm64-release`, published untested).
- Linux: `.tar.gz` (x86-64, glibc 2.35 minimum).

Each contains `README.txt` for players (`packaging/README.txt`), `LICENSE.txt` and `THIRD_PARTY_LICENSES.txt`. The icon is
drawn by `tools/gen_icon.py` (`resources/icon`, generated files committed).

The vcpkg triplets in `cmake/triplets` set the dependencies' minimum macOS version and, on Linux, give SDL3 back audio
(PipeWire, PulseAudio, ALSA), libudev, libdecor and the X11 extensions, all loaded at run time; building them needs the
headers
`libpipewire-0.3-dev libpulse-dev libasound2-dev libudev-dev libdecor-0-dev libxcursor-dev libxfixes-dev libxi-dev libxrandr-dev libxss-dev libxext-dev`.

### Linux

The binary depends only on glibc (libstdc++ and libgcc linked statically): the Releases package is built on Ubuntu 22.04
with GCC 13 (PPA `ubuntu-toolchain-r/test`; GCC 12 vectorizes the slider's `UpdateCameraMotion`, changing rounding, and
the golden test fails).

`scripts/appimage.sh` also turns it into an AppImage (`new-omikron-<version>-linux-x86_64.AppImage`, same binary) from
the `.tar.gz`; it needs `APPIMAGETOOL` (appimagetool, github.com/AppImage/appimagetool) and `APPIMAGE_RUNTIME` (type 2
runtime, github.com/AppImage/type2-runtime).

## Publishing a release

Set the number in `project(VERSION …)` of `CMakeLists.txt` (committed, through CI), then push an annotated tag with the
same number:

```bash
git tag -a v0.1.0 -m "Release notes"
git push origin v0.1.0
```

`.gitea/workflows/release.yml` creates the tag's Release as a draft (body = tag message; prerelease if the tag contains
"-", for example `v0.1.0-rc1`), attaches the packages built by the runners (macOS, Windows, Linux as `.tar.gz` and
AppImage) and `SHA256SUMS`, then publishes it once all are there (`scripts/release.sh`, `scripts\release.ps1`). Before
publishing, the packages are downloaded again and their digests compared with those computed by the job that built
them: an altered upload blocks the release. A tag that does not match `project(VERSION …)` is rejected.

## Checking a download

`shasum -a 256 -c --ignore-missing SHA256SUMS` on macOS, `sha256sum -c --ignore-missing SHA256SUMS` on Linux,
`Get-FileHash <package>` on Windows.

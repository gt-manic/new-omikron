# new-omikron

A modern, cross-platform, non-commercial reimplementation of the engine of *Omikron: The Nomad Soul*.
The engine loads the data of a legitimate installation of the game; it ships none of its assets.

## Requirements

CMake ≥ 3.25, Ninja, a C++20 compiler (Clang or GCC on macOS and Linux, MSVC from Visual Studio 2022 or later on Windows), vcpkg with
`VCPKG_ROOT` set, Python 3 with `capstone` (`python3 -m pip install capstone`), and an installation of the original game, with
`OMIKRON_GAME_DIR` pointing to its folder (the one with `Runtime.exe`). GPU rendering uses Metal on macOS and Vulkan on Windows and Linux.

Some tables and all test references come from the original game and are not in the repository: the build generates them from
`Runtime.exe` and the game's files (`tools/generate.py`, into `build/<preset>/game_data`). The tables are needed to build the engine;
the test references, generated before the tests are built, take a few minutes the first time.

## Building

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
./build/debug/new-omikron          # the game
./build/debug/omikron-viewer       # the development viewers
```

On Windows, from a Visual Studio "Developer PowerShell" prompt: presets `windows-debug` (ASan) and `windows-release`
(static vcpkg dependencies, `x64-windows-static`, a single `.exe` with no DLLs).

On the first `cmake --preset ...`, vcpkg downloads and builds the dependencies listed in `vcpkg.json`
(SDL3, GLM, spdlog, doctest, Dear ImGui); later runs reuse the cache.

## Tests

Tests that read game data need `OMIKRON_GAME_DIR` set when they run; without it they are skipped. Some tests compare the
engine with traces recorded from the original game: they are optional and run only when `OMIKRON_ORACLE_TRACES` points to such
recorded traces (`OMIKRON_ORACLE_TOOLS` additionally enables validation by the external trace tools). Without them, those tests are
skipped, as are the few tests that read captures of the original's rendering when `tests/data` lacks them.

## The game: `new-omikron`

`new-omikron` is the game: a window, the engine at 30 frames per second, the start menu, then the game itself. It reads the game installation from
`--game-dir <folder>`, else `OMIKRON_GAME_DIR`, else the folder remembered in `engine.ini` (`game_dir`), else the system's known locations, where the game
already runs without this project (Windows: GOG and Steam; Linux: the Steam library, Proton; macOS: none), else the player picks it in a dialog.
The folder found or picked is remembered in `engine.ini`. Holding Shift at launch, until the window opens, asks for it again (the choice applies to this
launch, wherever the current folder came from, and is remembered; `--game-dir` and `OMIKRON_GAME_DIR` still take precedence on later launches). Saved
games stay in the installation's `IAM\GAMES`, like the original. The log goes to the console and to `new-omikron.log`, next to `engine.ini` (macOS:
`~/Library/Application Support/Omikron/new-omikron/`, Windows: `%APPDATA%\Omikron\new-omikron\`).
On Windows it is a windowed program (no console): from PowerShell, `& new-omikron.exe ... *> file` does not wait for it to finish; use a pipe
(`2>&1 | Out-File file`) or `Start-Process -Wait`. The version number comes from `git describe` (`vX.Y.Z` tags, `cmake/version.cmake`). Escape opens the
game's pause menu, F11 toggles full screen, F1 shows or hides the ImGui debug panel (hidden by default). Quit through the game's menu ("Quit") or by
closing the window.

Command-line arguments, useful for debugging (details at the top of `src/main.cpp`): `--slot N` (loads a saved game instead of the menu), `--save F`
(another `IAM\GAMES`), `--replay T` (replays the inputs of a trace recorded from the original game, or of a recorded session), `--record D` (records the
session into the new folder D), `--hold M F`, `--open-screen N`, `--frames N` (quits after N frames), `--deterministic` (`dt` = 1 and a fixed seed;
implied by `--slot`, `--replay`, `--screenshot` and `--bench`), `--realtime` (with `--slot`: the original's measured time), `--seed N` (the random seed),
`--run-frames F` and `--screenshot f.bmp` (advances the engine then captures the view off screen), `--bench N [--bench-csv f.csv]` (per-phase timing),
`--debug` (shows the debug panel from the start).

## Development viewers: `omikron-viewer`

With the game installation, two ImGui windows: **3DT Textures** (decoded palettes and pixels) and **3DO Geometry** (model in rest pose,
orbit camera: drag to rotate, wheel to zoom; an area's scenery, animations, `.CTL` drivers). This is **not** the original engine's
rendering; it is for checking the loaders. Escape quits, F1 hides the panel.

- `--model PERSOS/KIL3_FN.3DO`: opens this model (`--texture N` for the texture viewer, `--yaw A --pitch B` for the camera).
- `--area N [--eye X Y Z]`: the scenery of area N; `--anim F ...`: an animation or a `.CTL` driver (see the header of `src/viewer_main.cpp`).
- `--screenshot f.bmp`: renders the model off screen (1024 × 768) into a BMP and quits. `--frames N` quits after N frames.

## Distribution packages

`scripts/package.sh` (macOS, Linux) and `scripts\package.ps1` (Windows) build the release preset and the game package in
`build/<preset>/package` (`cmake/packaging.cmake`): `.dmg` (`new-omikron.app`, ad hoc signed, macOS 13 minimum, Apple Silicon), `.zip` (Windows x64)
or `.tar.gz` (Linux x86-64, glibc 2.35 minimum), each with `README.txt` for players (`packaging/README.txt`), `LICENSE.txt` and
`THIRD_PARTY_LICENSES.txt`. The icon is drawn by `tools/gen_icon.py` (`resources/icon`, generated files committed). The vcpkg triplets in
`cmake/triplets` set the dependencies' minimum macOS version and, on Linux, give SDL3 back audio (PipeWire, PulseAudio, ALSA),
libudev, libdecor and the X11 extensions, all loaded at run time; building them needs the headers
`libpipewire-0.3-dev libpulse-dev libasound2-dev libudev-dev libdecor-0-dev libxcursor-dev libxfixes-dev libxi-dev libxrandr-dev libxss-dev libxext-dev`.
On Linux the binary depends only on glibc (libstdc++ and libgcc linked statically): the Releases package is built on Ubuntu 22.04
with GCC 13 (PPA `ubuntu-toolchain-r/test`; GCC 12 vectorizes the slider's `UpdateCameraMotion`, changing rounding, and the golden test fails).
`scripts/appimage.sh` also turns it into an AppImage (`new-omikron-<version>-linux-x86_64.AppImage`, same binary) from the `.tar.gz`; it
needs `APPIMAGETOOL` (appimagetool, github.com/AppImage/appimagetool) and `APPIMAGE_RUNTIME` (type 2 runtime, github.com/AppImage/type2-runtime).

Publishing a release: set the number in `project(VERSION …)` of `CMakeLists.txt` (committed, through CI), then push an annotated tag
with the same number. `.gitea/workflows/release.yml` creates the tag's Release as a draft (body = tag message; prerelease if
the tag contains "-", for example `v0.1.0-rc1`), attaches the packages built by the runners (macOS, Windows, Linux as `.tar.gz` and AppImage) and
`SHA256SUMS`, then publishes it once all are there (`scripts/release.sh`, `scripts\release.ps1`). Before publishing, the packages are downloaded again and
their digests compared with those computed by the job that built them: an altered upload blocks the release. A tag that does not match
`project(VERSION …)` is rejected. Checking a download: `shasum -a 256 -c --ignore-missing SHA256SUMS` (macOS; `sha256sum` on
Linux), `Get-FileHash <package>` on Windows.

```bash
git tag -a v0.1.0 -m "Release notes"
git push origin v0.1.0
```

## License

GPL-3.0 or any later version (GPL-3.0-or-later, as recommended by the FSF; text in `LICENSE`). Linked libraries keep their own (`THIRD_PARTY_LICENSES.txt`
in the packages). The project is affiliated with neither Quantic Dream nor Eidos and ships no game data.

## Shaders

The sources are GLSL in `src/shaders`. `tools/gen_shaders.py` compiles them to SPIR-V (Vulkan) and MSL (Metal) into
`src/debug/gpu_shader_data.inc`, which is committed: only whoever changes a shader needs the tools (`glslangValidator` and `spirv-cross`,
`vcpkg install "glslang[tools]" spirv-cross --classic`). `tools/gen_shaders.py --check` verifies that the generated file is up to date.

## CI

`scripts/ci.sh [preset]` runs configure, build and test (preset `debug` by default: ASan + UBSan); on Windows, `scripts\ci.ps1 [preset]`
(preset `windows-debug` by default, loads MSVC itself). The Gitea Actions workflow `.gitea/workflows/ci.yml` calls the same script; its
`runs-on` label must match a runner registered on the server.

## Layout

`src/` is split into layers: `platform`, `gpu`, `render`, `formats`, `core`, `vm`, `seq`, `game`, `audio`, `stream`, `input`, `debug`.
`tools/`: Python tooling. `tests/`: unit tests (doctest).

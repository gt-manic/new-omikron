# new-omikron

A modern, cross-platform reimplementation of the engine of *Omikron: The Nomad Soul*.
The engine loads the data of a legitimate installation of the game; it ships none of its assets.

<p align="center">
  <img src="docs/images/screenshot-1.webp" width="35%" alt="A street in Omikron, rendered by new-omikron in widescreen">
  <img src="docs/images/screenshot-2.webp" width="35%" alt="Another district of Omikron, rendered by new-omikron in widescreen">
</p>

To play, download a package for macOS, Windows or Linux from the [Releases](https://github.com/gt-manic/new-omikron/releases) page; you still need your own copy of the game.

## Status

The game is most likely playable from start to end, although no complete playthrough has been done yet. Many places
and situations have been tested and compared with the original game, enough to expect that it can be played through
to the end. Bugs may remain: reports are welcome.

## Running

On the first launch, `new-omikron` opens a window to pick the folder of the game installation (the one with
`Runtime.exe`), unless it is itself in that folder or finds the game in the usual GOG or Steam locations; the folder is
remembered for later launches, and holding Shift at launch asks for it again. It can also be given with `--game-dir
<folder>` or `OMIKRON_GAME_DIR`. Saved games stay in the installation's `IAM\GAMES`, like the original. Escape opens the
pause menu, F11 toggles full screen (kept for the next launch), F1 shows the debug panel. Details, logs, settings and command-line arguments:
[docs/RUNNING.md](docs/RUNNING.md).

## Enhancements

Out of the box, everything is off so you can enjoy the game just as it was in 1999. But if you really insist, a few
extra pages in the Options menu let you turn on, among others:

- **Widescreen** that widens the view instead of stretching it. Some parts stay in 4:3 because they use graphics made for
  that format, and in 16:9 some 3D elements that the original 4:3 framing hides can become visible.
- **60 fps** at the original game speed.
- **Supersampling, MSAA, per-pixel lighting and ambient occlusion.**
- **Right stick aiming** in first-person shooting, with adjustable stick sensitivity.
- **Font scaling** with the resolution and a sharper vector rune font.

All options and their values: [docs/ENHANCEMENTS.md](docs/ENHANCEMENTS.md).

## Build requirements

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

On Windows, build from a Visual Studio "Developer PowerShell" prompt with the `windows-debug` (ASan) or `windows-release`
(a single `.exe` with no DLLs) presets; Windows on ARM and the other details are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md#windows).

On the first `cmake --preset ...`, vcpkg downloads and builds the dependencies listed in `vcpkg.json`
(SDL3, GLM, spdlog, doctest, Dear ImGui); later runs reuse the cache.

## Documentation

- [docs/RUNNING.md](docs/RUNNING.md): game folder, saves, log, keys, command-line arguments, development viewers.
- [docs/ENHANCEMENTS.md](docs/ENHANCEMENTS.md): the enhancement options.
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): Windows presets, tests, shaders, CI, source layout.
- [docs/RELEASING.md](docs/RELEASING.md): distribution packages and publishing a release.
- [docs/CUT_CONTENT.md](docs/CUT_CONTENT.md): cut content, debug leftovers and other curiosities found in the original game.
- [CONTRIBUTING.md](CONTRIBUTING.md): language, comments, messages and tests.

## AI contribution

This project was made possible by AI. The models DeepSeek V4.1 Flash, Claude Sonnet 5.5 and Claude Opus 5.5 took turns
analyzing the original executable, analyzing recordings of the original game and writing the code of `new-omikron`. The
in-game testing was done by a human.

## License

GPL-3.0 or any later version (GPL-3.0-or-later, as recommended by the FSF; text in `LICENSE`). Linked libraries keep their own (`THIRD_PARTY_LICENSES.txt`
in the packages). The project is affiliated with neither Quantic Dream nor Square Enix and ships no game data.

# Development

Building on macOS and Linux is described in the [README](../README.md#building); contribution rules are in
[CONTRIBUTING.md](../CONTRIBUTING.md).

## Windows

Build from a Visual Studio "Developer PowerShell" prompt. Presets:

- `windows-debug`: ASan.
- `windows-release`: static vcpkg dependencies (`x64-windows-static`), a single `.exe` with no DLLs.
- `windows-arm64-release`: cross-compiles for Windows on ARM from an x64 host (Visual Studio component "MSVC Build Tools
  for ARM64/ARM64EC", `arm64-windows-static`). `scripts\ci.ps1 windows-arm64-release` builds it and skips the tests,
  which need an ARM64 machine.

Rendering needs Vulkan on Windows (the engine ships SPIR-V shaders only).

## Tests

Tests that read game data need `OMIKRON_GAME_DIR` set when they run; without it they are skipped. Some tests compare the
engine with traces recorded from the original game: they are optional and run only when `OMIKRON_ORACLE_TRACES` points
to such recorded traces (`OMIKRON_ORACLE_TOOLS` additionally enables validation by the external trace tools). Without
them, those tests are skipped, as are the few tests that read captures of the original's rendering when `tests/data`
lacks them.

## Shaders

The sources are GLSL in `src/shaders`. `tools/gen_shaders.py` compiles them to SPIR-V (Vulkan) and MSL (Metal) into
`src/debug/gpu_shader_data.inc`, which is committed: only whoever changes a shader needs the tools (`glslangValidator`
and `spirv-cross`, `vcpkg install "glslang[tools]" spirv-cross --classic`). `tools/gen_shaders.py --check` verifies that
the generated file is up to date.

## CI

`scripts/ci.sh [preset]` runs configure, build and test (preset `debug` by default: ASan + UBSan); on Windows,
`scripts\ci.ps1 [preset]` (preset `windows-debug` by default, loads MSVC itself). The Gitea Actions workflow
`.gitea/workflows/ci.yml` calls the same script; its `runs-on` label must match a runner registered on the server.

## Layout

`src/` is split into layers: `platform`, `gpu`, `render`, `formats`, `core`, `vm`, `seq`, `game`, `audio`, `stream`,
`input`, `debug`. `tools/`: Python tooling. `tests/`: unit tests (doctest).

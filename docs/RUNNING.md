# Running

## The game: `new-omikron`

`new-omikron` is the game: a window, the engine at 30 frames per second, the start menu, then the game itself.

### Game folder

It reads the game installation from `--game-dir <folder>`, else `OMIKRON_GAME_DIR`, else the engine's own folder when it
holds the game (the executable's folder; for an AppImage, the folder of the `.AppImage` file; for a macOS bundle, the folder
holding `new-omikron.app`), else the folder remembered in `engine.ini` (`game_dir`), else the system's known locations,
where the game already runs without this project (Windows: GOG and Steam; Linux: the Steam library, Proton; macOS: none),
else the player picks it in a dialog. The folder found at a known location or picked is remembered in `engine.ini`; the
engine's own folder is not, so a copy placed in a game folder does not change which game another copy opens.

Holding Shift at launch, until the window opens, asks for it again (the choice applies to this launch, wherever the
current folder came from, and is remembered; `--game-dir`, `OMIKRON_GAME_DIR` and a game in the engine's own folder still
take precedence on later launches).

### Saves, settings and log

Saved games stay in the installation's `IAM\GAMES`, like the original. The engine's own settings are in `engine.ini`. The
log goes to the console and to `new-omikron.log`, next to `engine.ini` (macOS:
`~/Library/Application Support/Omikron/new-omikron/`, Windows: `%APPDATA%\Omikron\new-omikron\`).

On Windows it is a windowed program (no console): from PowerShell, `& new-omikron.exe ... *> file` does not wait for it to
finish; use a pipe (`2>&1 | Out-File file`) or `Start-Process -Wait`.

The version number comes from `git describe` (`vX.Y.Z` tags, `cmake/version.cmake`).

### Keys

Escape opens the game's pause menu, F11 toggles full screen, F1 shows or hides the ImGui debug panel (hidden by default).
F11 and the "Fullscreen" option (Options, Video Enhancement) do the same thing: switch the window at once and remember it
in `engine.ini` (`fullscreen = on | off`) for the next launch. `--fullscreen` or `--windowed` override it for one launch
without changing it. `--slot`, `--replay`, `--screenshot` and `--bench` start windowed unless `--fullscreen` is given.
Quit through the game's menu ("Quit") or by closing the window.

### Command-line arguments

Useful for debugging (details at the top of `src/main.cpp`):

- `--slot N`: loads a saved game instead of the menu.
- `--save F`: another `IAM\GAMES`.
- `--replay T`: replays the inputs of a trace recorded from the original game, or of a recorded session.
- `--record D`: records the session into the new folder D.
- `--hold M F`, `--open-screen N`.
- `--frames N`: quits after N frames.
- `--deterministic`: `dt` = 1 and a fixed seed; implied by `--slot`, `--replay`, `--screenshot` and `--bench`.
- `--realtime`: with `--slot`, the original's measured time.
- `--seed N`: the random seed.
- `--run-frames F` and `--screenshot f.bmp`: advances the engine then captures the view off screen.
- `--bench N [--bench-csv f.csv]`: per-phase timing.
- `--fullscreen`, `--windowed`: window state at launch (otherwise the "Fullscreen" option).
- `--debug`: shows the debug panel from the start.

## Development viewers: `omikron-viewer`

With the game installation, two ImGui windows: **3DT Textures** (decoded palettes and pixels) and **3DO Geometry** (model
in rest pose, orbit camera: drag to rotate, wheel to zoom; an area's scenery, animations, `.CTL` drivers). This is **not**
the original engine's rendering; it is for checking the loaders. Escape quits, F1 hides the panel.

- `--model PERSOS/KIL3_FN.3DO`: opens this model (`--texture N` for the texture viewer, `--yaw A --pitch B` for the camera).
- `--area N [--eye X Y Z]`: the scenery of area N; `--anim F ...`: an animation or a `.CTL` driver (see the header of
  `src/viewer_main.cpp`).
- `--screenshot f.bmp`: renders the model off screen (1024 × 768) into a BMP and quits. `--frames N` quits after N frames.

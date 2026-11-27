#pragma once

struct SDL_GPUDevice;
struct SDL_Window;

namespace omikron::debug {

// Shift held right now according to the OS: SDL only knows keys pressed since its window got focus, and Shift was held before
// launch. Windows and macOS; false elsewhere (a Wayland client has no such state).
bool systemShiftDown();

// Shift held at startup, window open: the OS state, else SDL's. On Linux SDL picks up held keys when the window gets focus, so
// wait for it (half a second at most), presenting black frames (Wayland does not show a window without one).
bool startupShiftDown(SDL_GPUDevice* gpu, SDL_Window* window);

}  // namespace omikron::debug

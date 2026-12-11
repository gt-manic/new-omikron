# Enhancement options

The options new-omikron adds to the original game's Options menu. They sit on three extra pages, reached from the
options root (start menu and Sneak); the original pages carry none of them. Each option's name is the one
shown in the game; its default value, in **bold**, keeps the original behaviour.

Labels follow the installation's language (English or French, read from `IAM\Options`); those in this document are the
English labels. The values Off / On, Low / Medium / High and Near / Far are the words of the game's own table (Non / Oui, Faible /
Intermédiaire / Important, Proche / Loin in French).

## Video Enhancement

| Option | Values | What it changes in the game |
|---|---|---|
| Fullscreen | **Off**, On | Switches the window to full screen or back at once, and the game starts that way at the next launch. F11 (or the window's own controls) switches too and moves this option with it. |
| Widescreen | **Off**, On | Widens the field of view at the sides on a widescreen display, instead of stretching the 4:3 image. The interface keeps its proportions in a centered 4:3 frame; the HUD sticks to the real screen edges. |
| Frame Rate | **30 fps**, 60 fps | The game's frames per second. At 60, motion is smoother and advances at the same speed; what the original computes per frame rather than per unit of time (camera damping, for example) goes faster, as in the original on a 60 Hz display. |
| Texture Filtering | **Bilinear**, Nearest | `Nearest` shows 3D textures as sharp pixels instead of smoothing them. |
| Supersampling | **Off**, 2x, 4x | Draws the 3D world at 2 or 4 times the resolution on each axis, then scales it down: a finer image, edges and textures included. Costly for the GPU. |
| MSAA | **Off**, 2x, 4x, 8x | Smooths the edges of 3D objects, more cheaply than Supersampling (can be combined with it). Only the values the GPU accepts are offered. |
| Enhanced Lighting | **Off**, On | Lights characters and objects per pixel rather than per vertex, without harsh saturation in brightly lit areas. Scenery is unchanged. |
| Ambient Occlusion | **Off**, On | Darkens corners, the base of walls and contact points between objects. |
| Smooth Light Transitions | **Off**, On | Fades in and out (over half a second) the lights that reach a character or an object, instead of switching them abruptly. |
| Film Grain | **Off**, Low, Medium, High | Adds animated film grain over the 3D world; the interface and texts stay sharp. |
| Crowd Detail | **Original**, Near, Far, Max | Keeps the detailed models of passers-by and vehicles farther away: distances doubled (`Near`), quadrupled (`Far`) or maximum detail at any distance (`Max`). |

## Joypad Enhancement

| Option | Values | What it changes in the game |
|---|---|---|
| Right Stick Aiming | **Off**, On | During first-person shooting, the right stick aims and the left stick strafes instead of turning. |
| Left Stick Sensitivity | 0 to 100 (**50**) | Sets the left stick's dead zone: the higher the value, the sooner it reacts. |
| Right Stick Sensitivity | 0 to 100 (**50**) | Sets the right stick's aiming speed, from 4 times slower to 4 times faster. No effect when Right Stick Aiming is off. |

By default, the gamepad buttons are laid out as in the Dreamcast version of the game.

## Interface Enhancement

| Option | Values | What it changes in the game |
|---|---|---|
| Subtitles | Off, **On** | `Off` hides the text of voiced lines and messages; dialogue advances on its own at the end of the voice. Choices and unvoiced texts stay shown. |
| Font Scaling | **Off**, On | Scales texts with the resolution, instead of their fixed size designed for 640 x 480. |
| Vector Rune Font | **Off**, On | Redraws the rune fonts (menus and Sneak) from the game's vector font: sharper letters once scaled up. |
| Loading Logo | Off, **On** | `Off` hides the logo shown at the bottom right while the neighbouring area loads. |

These settings are saved in `engine.ini`, separately from the game's saved games.

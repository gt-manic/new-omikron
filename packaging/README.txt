new-omikron
===========

A modern, cross-platform reimplementation of the engine of Omikron: The Nomad
Soul (1999). It runs the original game's data; it contains none of it.

Project page, new versions and bug reports:
https://github.com/gt-manic/new-omikron

new-omikron is not affiliated with, endorsed by or connected to Quantic Dream
or Square Enix. Omikron: The Nomad Soul is a trademark of its respective owners.


What you need
-------------

- A legitimate copy of Omikron: The Nomad Soul, installed (the PC version,
  for example from GOG or Steam). On macOS and Linux, copy or install the
  Windows version of the game anywhere you like; new-omikron reads it and
  keeps saved games in it, like the original.
- Windows 10 or later (x64 or ARM64), macOS 13 or later (Apple Silicon), or
  a 64-bit Linux distribution with glibc 2.35 or later (for example Ubuntu
  22.04, Debian 12, Fedora 36 and later).
- A GPU with Vulkan (Windows, Linux) or Metal (macOS).


First launch: finding the game
------------------------------

On the first launch, new-omikron opens a window asking for the game folder:
select the folder that contains the IAM folder (for example "Omikron - The
Nomad Soul"). It skips this when it finds the game by itself: when
new-omikron itself (new-omikron.exe, the .AppImage file or new-omikron.app)
is in the game folder, next to the IAM folder; on Windows, a game installed by
GOG or Steam; on Linux, a game in your Steam library (run through Proton).
Otherwise, on macOS, it always asks.
The choice is remembered. To change it later, hold Shift while starting
new-omikron and keep it down until its window opens: it asks for the folder
again. You can also edit or delete the game_dir line of engine.ini (see below),
or start new-omikron with:

    new-omikron --game-dir "<folder>"


Saved games, settings and log
-----------------------------

- Saved games stay where the original game keeps them: IAM\GAMES inside the
  game folder. The game folder must be writable to save.
- new-omikron's own settings (engine.ini) and its log (new-omikron.log) are in:
    Windows: %APPDATA%\Omikron\new-omikron\
    macOS:   ~/Library/Application Support/Omikron/new-omikron/
    Linux:   ~/.local/share/Omikron/new-omikron/
  If something goes wrong, new-omikron.log says what happened.


Controls
--------

The original game's keys and mouse, and a game controller. Escape opens the
pause menu, F11 toggles full screen (kept for the next launch; --fullscreen
or --windowed choose at launch), F1 shows the debug panel. The options
screen has three extra pages: "Video Enhancement" (widescreen, lighting,
film grain, and more), "Joypad Enhancement" (right stick aiming, stick
sensitivity) and "Interface Enhancement" (subtitles, font scaling, and more).


macOS: first launch
-------------------

new-omikron is not notarized by Apple, so macOS blocks it the first time.
Copy new-omikron.app to Applications, open it once, then go to System
Settings > Privacy & Security and click "Open Anyway". Alternatively, in
Terminal:

    xattr -dr com.apple.quarantine /Applications/new-omikron.app


Linux: AppImage or archive
--------------------------

new-omikron for Linux comes in two forms, with the same program inside:

- new-omikron-<version>-linux-x86_64.AppImage: a single file. Make it
  executable (chmod +x, or Properties > Permissions in your file manager) and
  run it. It needs FUSE, present on most desktops; without it, run it with
  --appimage-extract-and-run.
- new-omikron-<version>-linux-x86_64.tar.gz: an archive to extract anywhere.

new-omikron runs from wherever you extract it. To add it to your application
menu, copy new-omikron to a folder in your PATH (for example ~/.local/bin),
new-omikron.png to ~/.local/share/icons/ and new-omikron.desktop to
~/.local/share/applications/.


License
-------

new-omikron is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version (LICENSE.txt). It comes with ABSOLUTELY NO WARRANTY. The libraries it
includes keep their own licenses (THIRD_PARTY_LICENSES.txt).

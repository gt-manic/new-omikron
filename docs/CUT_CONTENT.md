# Cut content and other ghosts

Rebuilding a 1999 game one function at a time means reading every corner of `Runtime.exe` and of the data files, including
the corners nobody was ever meant to see. This page collects the leftovers we tripped over along the way: places that
were cut, items you were supposed to get, the team's own debug tools, and first drafts of features that shipped in another
form. None of it changes how new-omikron plays; it is here because it is fun.

How we know: the executable was scanned for functions that nothing calls (no call, no jump, no pointer anywhere in the
file: 643 of them, about 70 KB), and the `IAM` data was cross-checked against the files actually shipped. When this page
says "never", it means "nothing in the shipped game refers to it", not "we played until the end and looked very hard".

## The museum that never opened

Lahoreh was meant to have a museum. Its interior is still listed in `IAM\AREA`, with names and everything:

| Area | Name |
|---|---|
| 100 | Lahoreh Musée Guichet (ticket office) |
| 102 | Lahoreh Musée Hall |
| 82, 103 to 107 | Salle 1 to 6 (exhibition rooms) |
| 108 | Musée Joyau (the jewel room) |
| 109 | Musée Surveillance (the security room) |
| 110 | Musée Sous Sol (the basement) |
| 111 | Musée Sas Secret (a secret airlock) |

Only the records survived: the scenery and effect files they point to (`LGUICHET`, `LMPRINCI`, `LMSALLE1`, `LMJOYAU`,
`LMSURVEI`, `LMUSEEB`, `LMUSESAS`…) were never shipped. A jewel room, a security room and a secret way in: it is hard
not to read this as the setting of a heist.

The two doors that led there are still in Lahoreh's street data, as trigger zones with real coordinates:

- **"Porte Musée"** (zone 1288) is the northernmost point of the whole district, roughly 90 m past the library's second
  door and some 300 m north of where you arrive from the Jaunpur tunnel. It leads to the ticket office, but it starts
  disabled and no script ever enables it.
- **"Porte Sas Secret Musée"** (zone 1289) sits about 25 m from it and **15 m below street level**, which fits a
  burglar's entrance from underneath. This one is enabled from the start; the airlock behind it leads to the hall and the
  rooms, which simply do not exist in the shipped files.

Projected onto `IMAGES\lahoreh.bmp` (the slider map) with the game's own map coordinates, every real door lands on a street
edge, while both museum doors land **beyond the top edge of the map**, past the library square. The shipped map no longer
shows that part of town at all. Whether the 3D scenery still extends that far has not been checked.

## Other places that were cut

The same `IAM\AREA` table names more interiors whose files never shipped:

- the **twelve tombs of Mayerem Hamest** (`TOMBO01` to `TOMBO10`, `GTOMBO11`, `GTOMBO12`);
- an **airlock for the Pamoka prison** (`SPRISSAS`);
- **archives 04** (`ARCHIV04`, `ACSA4`);
- a **secret passage in the Lahoreh monastery** (area 120, whose only door is switched off and never switched back on);
- **Jenna's cave** (`CAVE-JEN`, area 228, which nothing refers to).

A static walk over the area graph suggests that the tombs, the museum basement, the monastery passage and Jenna's cave
cannot be reached at all. That walk ignores quest conditions and elevators, and has been caught being wrong elsewhere,
so take it as a strong hint rather than a proof.

## Things you were supposed to get

Out of the 1 002 entries of `IAM\OBJECT`, 996 are given, sold, placed or shown somewhere. The other six:

- **Three personal weapons for reincarnations.** When you take over a new body, the script usually hands you that
  character's own item ("Bonus <name>" in the debug labels). Three bonuses are never handed out; the script gives the
  ordinary weapon instead:
  - Bahimy'l's **Double Waver**, which even has its own model (`DBWAVER.3DO`), never displayed;
  - Kuma'r's **Octogun** ("Kumar's Octogun");
  - Jayli'n's **Megazooka**.
- **Kay'l's small box.** `GLOBAL` holds a working combination, *small box + Kay'l's small key = small box opened*. The key
  exists and is used elsewhere, but the box is never given, placed or sold, so the combination can never happen. Both box
  models, closed and open, are on disk.
- **Two documents**: a memo with the access code to the archives (9411), and a variant of one of Telis' advice notes.
  Both are only ever *removed* from your lists, never added.

On top of that, 71 models in `MESHES\OBJETS` match no object at all; about 55 of their names appear nowhere else in the
game (`COUTEAU`, `STYLET`, `DRONE2`, `MITRAIL2`, a handful of guns and gloves, `armure`…).

## The developers' own settings file

The executable contains a 4 KB settings loader that nothing calls. It reads an INI file with one profile per team
member: `[User] id=` can be **GUEST, ANTOINE, FABIEN, FRANCOIS, MANU, OLIVIER or CHRISTOPHE**. After that come about
sixty switches nobody outside the studio could ever flip:

- for fights: `disable_fight_ai`, `disable_fight_damages`, `no_fight_guard`;
- for looking under the hood: `display_doors`, `display_zone`, `display_path`, `display_nearestperso`,
  `displaycameracone`, `displayframerate`, `displayfightcol`, `debug_sound`;
- for building a test scene: `default_character`, `default_background`, `add_perso1` to `add_perso10`;
- `viewer`, which turns the scenario off entirely: a scene viewer, not a demo mode;
- `tekkencam`. Yes, really. It writes the setting that, in the shipped game, is the fight camera's orbit on the
  Options screen: the "Tekken camera" became a regular option.

Since the loader is never called, all these keep their default values in the retail game.

## Debug keys

A keyboard handler that is also never called gives an idea of the studio's day-to-day tools:

| Key | Effect |
|---|---|
| F1 | Snap the camera back behind the player (in a fight: toggle the orbiting fight camera) |
| Ctrl+F10 | Screenshot, saved as `somk0000.tga`, `somk0001.tga`… |
| Ctrl+F11 | Record *every* frame as `scapomk0000.tga`… and switch to a fixed time step, which is how you shoot a smooth video on a 1999 PC |
| 2 / 3 (held) | Move the player down / up through the scenery |
| 1 | Wireframe |

## Leftovers of the scene-script toolkit

The scene scripts (`.SCX`) were authored with an in-house tool that shared its script library with the game. The editing
half of that library came along into the executable, unused: functions that rename the object or camera targeted by a
command, add a scene, sprite, animation, path or sound file to a script, renumber every command after a resource list is
reorganized, invent unique object names (`object1`, `object2`…), and turn memory pointers back into indices, which is
only needed to *write* an `.SCX` file. The game itself only ever does the opposite. There is no editor interface and no
file writer, just the plumbing.

A few things in there:

- The "clean up" functions build their renumbering table and then fill it with the identity: every resource keeps its
  number. Whatever used to remove unused entries is gone, and the loops that apply the table are still running for
  nothing (well, they would be, if anyone called them).
- One function's entire body is the error message *"no Script_AddXYZPtr anymore !"*.
- The function that checks whether an animation is still used by a script reports failures with *"Internal error,
  AnimInScript, anim not found, C-YA Antoine (et maudissez Hakim)"*: "see you, Antoine (and curse Hakim)".
- The script commands that would display and animate 3D sprites (`Display3DSprite`, `Display3DSpriteOnPath`, scaling,
  rolling, palette and frame changes) are fully written, and the files still contain such commands, notably in the
  soul-transfer vortex. The game never dispatches them; the vortex you see is drawn by the scene-effects system instead.

## First drafts of shipped features

- **Turning with inertia.** An unused function gives the first-person view a turning *speed* that builds up over a few
  frames and caps at a per-character limit, the limit still being loaded from the data. The shipped game turns by a fixed
  angle per turn command instead, through the same path as the mouse, so one sensitivity setting serves both.
- **The menu clouds.** The rippling clouds behind the start menu come from a source file called `I2D_Bump.c`: it is 2D
  bump mapping, `CLOUD.BMP` being a height map lit by a light that circles above it, then copied to the screen with a
  wave. The shipped code is hand-unrolled, eight pixels at a time, counting down. The original plain-C versions are still
  in the executable, unused; because they loop the other way, they would draw the whole thing rotated by half a turn.
- **Old screen callbacks.** Earlier versions of the shop's buy and sell actions, of the Multiplan's transfer and delete,
  and of the save screen's handlers sit next to their replacements, never called.
- **Collision template.** The combat animation banks carry four `col` bones with a single key each, apparently the template
  the 3D artists used to place the hit spheres. The engine never reads them; the real spheres are stored in each model.
- **A shadow that never shows.** Every character carries its own copy of `shadows.3DO`, and a soul transfer links the one
  of the body you leave into the scene. In every capture we checked, it is never drawn.

## Hiding in plain sight

- **Mecadogs.** An unused table of character types lists "Mecadog" next to "Zombie" and "Spectre". It sounds like a
  cut enemy, but mechanical dogs are real: they attack you during a Tetra shooting sequence.
- **Driving the slider yourself.** The Sneak's slider tab has a "Manual" button that lets you fly the slider by hand.
  It works in the original game; it is just very easy to never notice.
- **A date in every save.** Saved games and the starting state carry a signature that reads 19991004 in decimal: October
  4, 1999, the exact timestamp of the shipped `Runtime.exe`. Nothing ever reads it.

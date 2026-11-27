# pl_mpeg

Décodeur MPEG-1 (vidéo, son MP2, démultiplexeur système) en un seul en-tête C, de Dominic Szablewski
(<https://github.com/phoboslab/pl_mpeg>), sous licence MIT (le texte de la licence est en tête de `pl_mpeg.h`).

Version vendue : commit `c871f2be022ece7ef4f64230b4fb8e1fb9eb6023` (30/12/2025), fichier `pl_mpeg.h` non modifié.
Sert aux vidéos `FLIS\*.mpg` du jeu (`src/formats/mpeg_movie`). `pl_mpeg.c` ne fait que compiler l'implémentation.
SHA-256 de `pl_mpeg.h` : `3a8cb30c83c2a1147719c30fe0c8b93da2987aa43140077c575b39aaa75fc2c9`. Son en-tête public emploie `size_t` et `FILE` sans inclure `<stddef.h>` / `<stdio.h>` : les fichiers qui l'incluent les incluent avant.

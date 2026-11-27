# Contributing

## Language

Everything in the repository is written in English: comments, documentation, log and error messages, test names, commit
messages. Text shown to the player follows the language of the game installation.

## Comments

A comment says what the code cannot: why it is written this way, what the original does that is not obvious, a trap. It does
not restate the code.

- **Short.** One line in most cases. A few lines at the top of a module or above a subtle function. Get to the point: no
  preamble, no history of how the behaviour was found.
- **Self-contained.** Do not refer to files outside the repository (reverse-engineering notes, format specs, oracle sessions,
  dates, who decided what). A reader with only the repository must be able to follow.
- **Original functions by name and address.** The link to `Runtime.exe` is what lets anyone with the game and a disassembler
  check the code. Put it on the `ORIG_ADDR` line:

  ```cpp
  Result<size_t> decompressLzss(std::span<const uint8_t> src, std::span<uint8_t> dst) {
    ORIG_ADDR(0x004b4b40);  // DecompressLZSS
  ```

  Elsewhere, cite an original function or global as `Name` or `Name (0x4b4b40)`, once, where it helps.
- **Deviations are marked.** Where the engine intentionally differs from the original, say so in one or two lines starting
  with `Deviation:`, with what the original does, so nobody "fixes" it back:

  ```cpp
  // Deviation: the original reads past the end of the buffer here; we stop.
  ```

- **Layouts keep their offsets.** Fields read from game files or mirrored from original structures keep their offset in a
  trailing comment (`// +0x3C`), with a few words when the name is not enough.

### Before / after

```cpp
// Before
// Décompresse un flux LZSS d'Omikron (Structures de conteneur/3DT.md §4) dans `dst`.
// Renvoie le nombre d'octets écrits. Contrairement à l'original, qui ne vérifie rien, toute
// lecture ou écriture hors des tampons, ou référence avant le début de la sortie, est une erreur.

// After
// Decompresses an LZSS stream into `dst` and returns the number of bytes written.
// Deviation: the original checks nothing; out-of-bounds reads, writes and back-references fail here.
```

## Messages

Log and error messages are short English sentences, prefixed by the subsystem: `fail("LZSS: truncated reference")`.

## Tests

Test names are English and describe the behaviour checked: `TEST_CASE("BMP: color key is black at 5 bits per channel")`.

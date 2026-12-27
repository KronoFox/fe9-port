# Making mods

A mod is a folder in `mods` of the user folder (with `play.cmd`: `data\mods`). In the game: mod menu
(**F1**) → **Mods** → **New Mod**. From a prompt: `fe9_host.exe --new-mod "My Mod"`.

```
data\mods\My Mod\
  mod.ini            version, priority, settings of its own
  data\              characters.ini, classes.ini, items.ini, text.ini
  files\             files that replace the disc's, under the same path
  textures\          textures (MODS.md)
  code\              C or C++ sources  ->  code.dll
```

Every part is optional. Mods are applied by `priority`, then by name; a later mod wins. Mods that change
different things work together, also when both change the same character or the same function. The Mods
page switches each one, from the next start of the game on, and shows what is wrong with them.

## Data

A new mod lists everything in the game with its present values, each line behind a `;`. Remove the `;`
and change the value.

```ini
[Ike]
class = Hero
bases.str += 2
growths = 80 55 20 55 60 40 45 40

[Iron Sword]
might = 7
uses = 60

[*]                  ; every entry of this file
growths.hp += 10
```

- Names are the English ones or the game's own (`PID_IKE`, `IID_IRONSWORD`). An English name that
  several entries share changes all of them.
- `=`, `+=`, `-=`, `*=`. On the lists `skills`, `traits` and `effective`, `+=` and `-=` add and remove
  words: `skills += Adept`. One rank: `ranks.lance = C`.
- `raw.5C = 3` changes the byte at hex offset 5C of the entry, for what has no name yet
  (docs/formats/fe8data.md).
- `text.ini` holds the shared texts, one `LABEL = text` per line, `\n` for a new line.

`fe9_host.exe --check-mods` reads all mods, prints each problem with file and line, and ends with exit
code 1 if there is one.

## Files

`files\zmap\bmap01\map.cmp` replaces `zmap/bmap01/map.cmp`. The game keeps several files twice, loose and
inside an archive such as `system.cmp`; the port puts the new file into both.

## Code

`build-mod.cmd "My Mod"` builds `code\*.c` and `code\*.cpp` in a second. Restart the game to load it.

```c
#include <fe9mod.h>

/* fn_8003A398: movement of a unit */
FE9_HOOK(s8, fn_8003A398, u8 *unit) {
    const int move = fn_8003A398_orig(unit);
    return move ? move + fe9_mod_setting_int("extra_move", 1) : 0;
}
```

`port/include/fe9mod.h` is the whole interface: hooks, a function per frame, settings from `mod.ini`, the
log (`fe9.log` in the user folder). Several mods may hook one function; each `_orig` calls the next.
Game functions and data have the names of the decompilation: `build/port-gfx/hostgen/selection.tsv` says
which source holds a function, [MOD_HOOKS.md](MOD_HOOKS.md) lists the useful ones.

- Game memory holds 32-bit pointers: in a struct write `PTR32(u8) next;`, not `u8 *next;`.
- A function that the game keeps in a table or calls back goes in as `fe9_mod_callback(fn)`.
- Code runs with the rights of the game. Load only code you trust.

## Changing the game itself

`build.cmd` builds everything; only what changed is done again. In the game's sources a change goes between
`#if TARGET_PC` and `#endif`, so that the decompilation still matches; what it calls lives in
`port/dol-extra/`. Settings: `fe9_setting_bool("section.key", 0)`; a row in the mod menu: `GRow`
(`port/include/fe9/gamemenu.h`). Short examples of all of it: `extras.cpp` and `encounter.cpp`.
Tests: `tools/port/regress.py` ([REGRESS.md](REGRESS.md)).

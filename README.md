# Ecliptic

An emulator for the **Tapwave Zodiac** (2003-2005), the Palm OS 5 handheld game console. To our
knowledge it is the first emulator for this device.

Ecliptic is a high-level emulator. It runs the ARM code of *Tapwave Native Applications* (the
format used by the Zodiac's commercial games) on [Unicorn](https://www.unicorn-engine.org/), and
reimplements on the host the OS interface those applications use: the 612-entry `TwGlue`
function table (Palm OS data/memory/event/VFS managers, TwGfx, TwInput, TwSnd, TwMidi, TwJpg,
zlib...). Each application's 68k launch code runs on a small 68k Palm OS layer ("PACE-lite",
Unicorn m68k), so launch stubs, feature checks and `Call68KFunc` callbacks behave as on the
device. Text uses the device's own ROM fonts. See [docs/](docs/) for the research notes and the
architecture.

## Building (Windows, MSYS2 mingw64)

```
pacman -S mingw-w64-x86_64-{gcc,cmake,ninja,SDL2,libjpeg-turbo,zlib,unicorn}
cmake -S . -B build -G Ninja
ninja -C build
```

## Running

```
build/ecliptic.exe GAME.prc --card CARD_DIR [--rom zodiac_1.1.rom]
```

- `GAME.prc`: a Tapwave Native Application. With `--experimental-palm68k`, a classic Palm OS
  68k application can run too (experimental; exit status 2 if it fails to start or faults).
- `--card`: a host directory used as the SD card (created empty if missing). Game data goes in
  `PALM/Programs/<name>-<CRID>/`. Data that is not on the card is also looked for next to the
  PRC: in a `<name>-<CRID>` folder beside it, in `../Programs/<name>-<CRID>/` (a `Launcher` +
  `Programs` layout or a copied `PALM` folder), or loose beside it. So most games run straight
  from the folder they came in. New files, such as saves, are created on the card.
- `--rom`: an optional Zodiac ROM image, which provides the system databases. The 1.1 ROM is the
  gzipped `ROMZ` resource inside Tapwave's `zodiac_1.1_update.prc`.

On Windows, starting Ecliptic without a game (for example with a double-click) asks for one. The
window has a menu bar: File (open a game, restart), Options (SD card folder, ROM, window size)
and Help (controls). Choices made in the menus are saved in `ecliptic.ini` next to the executable,
and fill in whatever the command line leaves out. Without a saved card, the card is a `card`
folder next to the executable.

Controls: arrows or WASD = analog stick / 5-way, Enter = stick press, I/L/K/J = action buttons
A/B/C/D (also X = B, Z = C), Q/E = triggers, Tab = Function, Esc = Home, mouse = pen.

Gamepad (any controller SDL recognises; the first one connected is used): left stick = analog
stick, d-pad = 5-way, L3 = stick press, Y/B/A/X (top/right/bottom/left; △/○/✕/□ on PlayStation)
= action buttons A/B/C/D, LB or LT / RB or RT = triggers, Start = Function, Back = Home.

Every control takes two keys and two gamepad buttons, which can be changed in Options > Controls
(click a box, then press the key or button; right-click clears it). Only the changes from the
defaults are saved in `ecliptic.ini`, as `key.<control>`, `key.<control>.alt`, `pad.<control>` and
`pad.<control>.alt`, with SDL's names (for example `key.C=P`, `pad.L=leftshoulder`); the controls
are `up down left right select A B C D L R F home`. The left stick always drives the analog stick.

The window title shows the frame rate: `fps` counts the distinct frames the game drew in the
last second (0 on a still screen), `presents/s` the window refreshes.

Testing options: `--headless`, `--exit-after MS`, `--screenshot FILE.bmp`,
`--keys "R,left,A"` (`--key-start`, `--key-interval`), `--pen "START:END:X:Y,..."` (scripted pen
presses in ms and native pixels), `--input-log FILE` (what the game reads from the controls, and
the raw gamepad stick), `--trace`, `--blocks FILE`,
`--no-68k` (start the native code directly, skipping the 68k launch code).

Development helpers (expect the local `games/` layout, not part of the repository):
`tools/play.py SLUG`, `tools/smoke.py`, `tools/mkcard.py`, `tools/contact.py`.

## Bring your own assets

This repository contains only source code and documentation. No games, ROMs, SDK files or
screenshots of copyrighted software are included: you need your own legally obtained copies.

## License

MIT, see [LICENSE](LICENSE). Tapwave, Zodiac and Palm OS are trademarks of their respective owners;
this project is not affiliated with them.

# Sierra AGI (King's Quest) on Game & Watch

An interpreter for Sierra's *Adventure Game Interpreter* games, running as a
normal retro-go emulator tab ("Sierra AGI"). It runs the original game data
files, so you need your own copy of the game.

* AGI **v2** (King's Quest I/II/III, Space Quest I/II, Black Cauldron, ...):
  implemented and **tested with King's Quest I (AGI 2.917)**.
* AGI **v3** (King's Quest IV, ...): LZW + picture-nibble loaders are
  implemented but **untested** (no v3 game data was available while writing).
  Report problems with the game and `--version` you packed.

## 1. Pack a game

AGI games are many files (`LOGDIR`, `VOL.*`, ...). `tools/pack_agi.py` joins
them into one `.agi` file that the existing ROM system treats as one ROM:

```
python3 tools/pack_agi.py "/path/to/KingsQuest1/KQ 1" -o roms/agi/KQ1.agi --title "King's Quest I"
```

The interpreter version is detected from the game's `AGIDATA.OVL`/`AGI`
files; override with `--version 2.917` if detection fails. Several games can
live side by side in `roms/agi/`. Each game gets a 16 KB save slot.

## 2. Build (Zelda, 16 MB flash)

```
make -j8 GNW_TARGET=zelda EXTFLASH_SIZE_MB=16 flash
```

AGI data is stored uncompressed and read in place from external flash. KQ1 is
about 340 KB. The interpreter itself uses ~0.5 MB of the emulator RAM overlay.

## 3. Controls

| Button | In game | Keyboard open |
|---|---|---|
| D-pad | walk (hold; diagonals work) | move cursor |
| A | open the text keyboard (confirm in windows) | type key |
| B | ESC (opens the AGI menu bar) | backspace |
| START | TAB (inventory) | ENTER (submit command) |
| SELECT | F3 (repeat last command) | close keyboard |

Menus, the inventory screen and message boxes use the D-pad plus A (select /
dismiss) and B (cancel). The keyboard opens automatically when the game asks
for text (`get.string` / `get.num`).

**WORDS** on the keyboard opens a picker built from the game's own vocabulary
(`WORDS.TOK`): choose a first letter, then add words to the command. That makes
"get dagger" a handful of presses instead of typing.

Retro-go's own features work as usual: PAUSE/SET opens the retro-go menu,
PAUSE+A / PAUSE+B load / save a quick-save (only accepted between interpreter
cycles; if a message box is up, close it first). The game's own
**File > Save / Restore** also use the cartridge's save slot. There is a single
slot per game.

## 4. Layout of the code

```
Core/Src/porting/agi/
  agi.h        public types, platform interface
  agi_res.c    bundle, directories, VOL access (v2/v3), LZW, logic messages,
               dictionary + parser, OBJECT file
  agi_pic.c    picture (vector) decoder: lines, fills, pens
  agi_gfx.c    320x200 canvases, cels/sprites with priority, text, windows,
               menus, inventory, status/input lines
  agi_vm.c     logic bytecode VM, all commands, object motion/collision,
               rooms, interpreter cycle, save state
  agi_snd.c    4-voice (3 square + noise) sound synthesiser
  main_agi.c   Game & Watch port: LCD, audio, buttons, on-screen keyboard
linux/agi/     headless PC test harness (see below)
tools/pack_agi.py, tools/gen_agi_bitmaps.py
```

The core (`agi_*.c`) has no hardware dependencies; everything platform
specific is the small `agi_plat_*` interface at the bottom of `agi.h`.

## 5. PC test harness

No SDL or ARM toolchain needed:

```
make -C linux/agi
cd linux/agi && ./agi_host ../../roms/agi/KQ1.agi smoke_kq1.txt   # writes .ppm screenshots
```

Scripts can run cycles, press keys, type commands, hold the D-pad, schedule
keys/screenshots while a modal window is open, snapshot/restore state, dump
the priority screen and record audio. See the comment at the top of
`agi_host.c`. The core was also fuzzed (random walking/typing for tens of
thousands of cycles) under AddressSanitizer + UBSan without findings.

## 6. Known limitations

* Not compiled for ARM in the environment this was written in (no
  `arm-none-eabi-gcc`). The Game & Watch port was syntax-checked against the
  repository headers only; **please test on hardware** and report the first
  compiler/link/runtime error you see.
* Pen/"splatter" brush shapes in pictures are an approximation of the
  original tables (affects only fine texture in some backgrounds).
* Cycle timing is `AGI_CYCLE_MS_PER_DELAY` (50 ms per `v10` unit, i.e. 10
  cycles/s at the game's "Normal" speed) and `AGI_CYCLE_MS_FAST` in `agi.h`;
  these and the default object step size are not measured against original
  hardware. The game's own Speed menu (Fast/Normal/Slow) still works.
* Menu / message-box geometry follows the original closely but not
  pixel-exactly. Joystick, mouse and PC-speaker-only sound are not emulated.
* Sound is the 4-voice PCjr/Tandy style stream in the game data, mixed to
  mono.

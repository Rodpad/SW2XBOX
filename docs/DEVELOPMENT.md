# SW2XBOX for developers

How the emulator works, its files and options, the test tools and how to build it. To play games with it, see the
[README](../README.md).

## How it works

- FEXCore builds as static libraries with devkitA64 (GCC) + libounce (`patches/fex-horizon*.patch`).
- JIT code lives in `jitCreate` memory: FEX writes through the RW view and runs the RX view, publishing
  each block and link patch with kaiHEN.
- 32-bit guest memory sits behind a base register, through a software page table instead of host page
  mappings. Pages with no host memory (device windows, nothing) take a slow path out of the JIT instead
  of a page fault, and the call-return stack is a ring with no guard pages.
- `headless/` runs hakuX's native core (kernel, devices, XBE loader, FEX CPU). Built with `video/`, it
  adds hakuX's Vulkan renderer on OunceVK, audio output and input, and the front end the SW2 emulators
  share ([SW2UI](https://github.com/Rodpad/SW2UI), `sw2ui/`): the game list with box art, settings and the
  in-game menu, drawn with Vulkan over the game's own presents (`ui/`).

## The app, its files and options

Started from the homebrew menu it opens the game list (`sdmc:/roms/xbox`, or the folder chosen in
Settings > Library; `.iso` and `.xiso`). A starts a game, + opens the settings. Quitting a game comes back
to the list.

| Buttons in a game | What it does |
|---|---|
| L + R + both stick presses, or L + R + − | Open/close the in-game menu (also the on-screen Menu button by touch) |
| L + R + Up | Cycle the display mode: VRR → 60 Hz → 120 Hz |
| L + R + Down | Start/stop recording the controller (agent/input-rec.bin, for replay benchmarks) |
| + and − together | End the game (in the agent loop's waiting screen: leave the app) |

By default the pads map by position (B/A/Y/X are the Xbox's A/B/X/Y, L white, R black, + Start, − Back);
each player's buttons can be changed in Settings > Controls, for all games or one.

The front end keeps its files in `sdmc:/switch/sw2xbox`: `ui.json`, `settings/<game>.settings.json` (a game's
own settings), `playtime.json`, `controller-profiles.json`, `art/` (box art) and `screenshots/`. The emulator's
options are in `settings.json`, the values for all games:

```json
{"display": "vrr", "stats": true, "stats_level": 2, "precompile": true, "cpu_clock": "max", "resolution": 1}
```

Box art comes from ScreenScraper, only when asked for, and needs a build with a ScreenScraper developer ID
(`tools/make_ss_dev.sh`; never committed). The updater looks at the releases of
`Rodpad/SW2XBOX`.

- `display`: `vrr` (default: 120 Hz panel, VRR where available, lowest latency), `120` or `60`.
  Docked it asks for 1080p at 120 Hz, then 4K at 60, then 1080p at 60.
- `stats`, `stats_level`: the overlay: 1 the frame rate, 2 everything (frame times, 1% low, display mode,
  latency, clock), 3 with the frame-time graph.
- `resolution`: 1 to 4 times the Xbox's own; a change applies at once, also in a running game.
- The picture (Settings and the in-game menu, Picture and Effects tabs): anti-aliasing (`aa`: 1 FXAA, 2 SMAA),
  CRT and scaling filters, scanlines, NTSC signal, curvature, corners, vignette, scale, overscan, TV borders
  and CRT presets that set several of them. With all of them off the frame goes to the screen as before.
- `motion`: 1 black frame insertion, 2 frame generation, 3 frame generation with less delay.
  The screen runs at a fixed 120 Hz while one is on; on a 60 Hz screen it does nothing.
- `precompile`: build the pipelines recorded by earlier runs at boot (progress shown on screen), so
  play doesn't stall on new shaders.
- `cpu_clock`: `max` (default: the CPU at its highest rate, 1702 MHz, through the clock service while
  a game runs, as SW2PS2's "Maximum"; the rate it had comes back at the end, and the CPU drops to stock
  for the rest of the run if the SoC passes 80 °C) or `stock`. The overlay shows the CPU clock and SoC
  temperature.

Performance work is kept general: nothing is keyed to Halo. The CPU clock, the JIT and page-table
paths, code-change tracking (`NC_SMC_LINES`: 64-byte lines on a code page, so a game storing data
next to its code no longer throws the page's code away), the device paths and the logging apply to
every title. The only title-specific parts are the public mods and widescreen patches, chosen per title
from their databases.

Settings > App > Font also lists your own fonts: .ttf and .otf files in `/switch/sw2xbox/fonts/` on the card.

Testing the front end without a Switch: `tests/ui/run.sh` runs it on a PC with a script of button presses and
saves screenshots. In a run on the console, `SW2XBOX_NOFRONT=1` leaves it out (the old menu), `SW2XBOX_FRONT=1`
opens the list, and `SW2XBOX_UIKEYS="2:A,5:SHOT"` presses its buttons. `SW2XBOX_OPTS="20:motion=2,40:motion=0"`
changes settings at those seconds of a game (the names in settings.json), for measuring a run with nobody there.

Disk writes and code tracking (every title):

- Writes of 4 KiB or more to the cache partitions (Partition3/4/5) go to a writer thread
  (`NC_WRITE_BEHIND=0` turns it off); reads, opens and other file calls wait for them. Dead or
  Alive 3 copies its data files into the cache while it runs; done in place, each write held the
  CPU 16–18 ms (52–59 fps on the title screen, 59.9 steady with it).
- Disc reads (overlapped, in place once landed) and moved pages report the memory they wrote
  (`nc_vm_dma.wrote`, video/source/dirty.c), so textures defined from it are defined again: unset
  before, Dead or Alive 3's character-select faces, streamed into one buffer, showed the previous
  one's (Hitomi's came out blue). The log's `sw2-dirty` line counts them. Halo regression pending.
- Line tracking applies only on a code page whose code was dropped by data stores 8 times
  (`NC_SMC_LINES_AFTER`, 0 = every page), and only for the guest CPU's own stores.

Shaders: every pipeline a game makes is added to its record
(`sdmc:/switch/sw2xbox/hle/hle_pipelines/<title>-<timestamp>.bin`, once a second) and compiled into
the pipeline cache (`hle/hle_pipeline_cache`, at a clean exit); the next boot builds them before the
game starts. `tools/warmup.sh "GAME" MINUTES` runs a game's intro and attract demo unattended on a
scratch hard disk to fill both. Background shader building (`HAKUX_HLE_ASYNCPIPE=1`; the front end's
`async_shaders` setting) builds new pipelines on worker threads and skips their draws meanwhile
instead of the frame waiting (Dead or Alive 3's demo: 105 stutters off, 29 on).

Testing: `tools/send-test.sh FILE.nro` starts a named build through hbmenu's NetLoader as the one test
file (waits for the send, reads the card back); `tools/push-test.sh FILE.nro` puts it there by FTP for
the agent loop (never during a send); `tools/console-lock.sh take OWNER MINUTES` reserves the Switch: send-test, push-test and bench-run refuse while another `CONSOLE_OWNER` holds it; `tools/wait-up.sh [ID.stream]` returns the moment a run's game has started ("GAME UP"), the first thing to tell whoever plays. `EXPECT=FILE.nro` makes bench-run refuse to count a run on any
other build. `tools/bench-run.sh ID NRO [ENV]` queues one self-stopping run through the agent loop and
fetches its log and screenshots (`IMAGE` names the game, default Halo; `STREAM=1` also streams every
log line to the Mac over TCP, `SW2XBOX_LOGSTREAM`, so a crash leaves its log; `tools/bench.py LOG
take` gives the replay's average fps, 1% low and worst frame). Don't use `SYNC=1`
(`SW2XBOX_SYNCLOG`) for benchmarks: it costs ~10%.

Environment switches for testing (`"env"` in an agent request): `SW2XBOX_IMAGE`, `SW2XBOX_CPU`,
`SW2XBOX_REPLAY`, `SW2XBOX_PRESS`, `SW2XBOX_LOGSTREAM`, `SW2XBOX_NV2A_LOG`, `SW2XBOX_DISPLAY`, `SW2XBOX_NO4K`,
`SW2XBOX_SC_IMAGES`, `SW2XBOX_SKIP_UNCHANGED`, `SW2XBOX_NOPCACHE_SAVE`, `SW2XBOX_SCATTER`,
`SW2XBOX_NOBOOTPROGRESS`, `SW2XBOX_ASYNC_SHADERS` (0 or 1: "Background shader building"),
`SW2XBOX_SHOTS` (screenshot seconds), `SW2XBOX_SHOT_PENDING` (shots while
pipelines build), `HAKUX_HLE_PSFRAME` (one frame's materials logged), `HAKUX_HLE_NOCACHE`.
`SW2XBOX_PRESS` takes tenths of a second and holds: `60:A` (a 150 ms press), `30-120/3:A` (every
3 s), `88.0-89.0:RIGHT` (held), `86.0-86.4:LX=100` (a stick), `88:RIGHTx5` (five separate taps: a menu moved exactly five steps, where a held d-pad auto-repeats). `SW2XBOX_NODIM=1` keeps the screen from dimming and the console from sleeping while a title runs (not while the front end's menu pauses it). An agent request's `"menu": 1` (bench-run `MENU=1`) sends a hand-play run's + and - back to hbmenu.

[PORTING.md](PORTING.md) has the details.

No games, BIOS files, keys or other copyrighted material are included, and none are needed for anything
in this repository.

## Layout

| Path | What |
| --- | --- |
| `patches/fex-horizon.patch` | all changes to FEX (rfandango/FEX 52018bf) |
| `patches/hakux-fex-local.patch` | hakuX's own local changes to that FEX tree |
| `patches/hakux-horizon.patch` | changes to hakuX's native core for Horizon (rfandango/hakuX e11ee60) |
| `patches/upstreams.txt` | the upstream commits |
| `tools/setup_third_party.sh` | fetches FEX and hakuX into `third_party/` and applies the patches |
| `headless/` | the headless core: `sw2xbox-headless.nro`, a JIT self-test, then the title, logged |
| `tests/` | off-console tests of the guest memory and slow path (`tests/run_host_tests.sh`, any clang host) |
| `tools/build-fexcore.sh` | builds FEXCore's static libraries into `build-fexcore/` |
| `fextest/` | on-console test: runs two x86 programs through the JIT, flat memory vs page table |
| `probe/` | on-console probe of the Horizon / kaiHEN features an emulator needs |
| [`docs/PORTING.md`](PORTING.md) | porting notes |

## Building

Needs devkitPro's devkitA64, libounce and kaiHEN's `libkaihen`
(portlibs/switch2), plus CMake and Ninja.

```
tools/setup_third_party.sh
tools/build-fexcore.sh
make -C fextest
make -C probe
make -C headless
tests/run_host_tests.sh
```

The apps log to nxlink (`nxlink -s`) and to `sdmc:/switch/sw2xbox/`.

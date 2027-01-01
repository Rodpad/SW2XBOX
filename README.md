# SW2XBOX

> **SW2XBOX is in alpha.** Expect bugs, and games that don't start or don't run well yet. Please
> [test as much as you can and report issues](#help-test-it).

An original Xbox emulator for the Nintendo Switch 2. It runs as a homebrew app under kaiHEN, with a game
list, box art, settings and an in-game menu built for the console.

**No games are included. You need your own copies of your Xbox games.** You don't need an Xbox BIOS or any
other system files.

![SW2XBOX's game list](docs/screenshot.png)

## Games that play well

Playable at full frame rate, from early gameplay testing:

- Burnout 2
- Burnout Revenge
- Crash Bandicoot
- Dead or Alive 3
- Halo: Combat Evolved (with an optional [120fps mode](#120fps-mode))
- Sega GT 2002
- Super Monkey Ball Deluxe

**The first time you play a game, performance is spotty while its shaders compile.** They are saved and
loaded again in later sessions, so it gets smoother as you play.

Other games may work too. Most haven't been tried yet, so [please test yours and report back](#help-test-it).

## What you need

- A Nintendo Switch 2 running [kaiHEN](https://github.com/ouncebrew/kaihen), with the homebrew menu (hbmenu).
- Your own Xbox games as `.iso` or `.xiso` disc images. Compressed or split images and extracted game
  folders don't work.

## Installing

1. Download `sw2xbox.nro` from the [latest release](https://github.com/Rodpad/SW2XBOX/releases/latest).
2. Copy it to `/switch/sw2xbox/` on the SD card.
3. Copy your games to `/roms/xbox/` on the SD card. Folders inside it are searched too, and you can choose
   a different folder in **Settings > Library > ROM folder**.
4. Open **SW2XBOX** from the homebrew menu, pick a game and press A.

To update, copy the new `sw2xbox.nro` over the old one. Saves, settings and box art are kept separately, in
`/switch/sw2xbox/`, so they stay as they are. The app can also update itself from **Settings > App > Check
for updates**.

## Controls

Buttons match the Xbox controller by position. You can change them for each player in
**Settings > Controls**, or for one game in its in-game menu.

| Xbox | Switch 2 |
|---|---|
| A / B / X / Y | B / A / Y / X |
| Left / right trigger | ZL / ZR |
| White / Black | L / R |
| Start / Back | + / − |
| Sticks, stick presses and D-pad | The same |

**While playing**

| Press | To |
|---|---|
| L + R + both sticks, or L + R + − | Open or close the in-game menu |
| L + R + D-pad up | Switch between VRR, 60 Hz and 120 Hz |
| + and − together | Quit the game and go back to the list |

You can also touch the screen and tap the Menu button that appears. On a single Joy-Con held sideways,
SL + SR + stick press opens the menu.

**In the game list**

| Press | To |
|---|---|
| A | Play |
| L / R | Switch between All, Favourites and Recent |
| ZL / ZR | Page up or down |
| X | Search |
| − | Add to favourites |
| + | Open the settings |
| Left / right stick press | Change the sorting / the view |
| B twice | Exit |

## 120fps mode

**Only Halo: Combat Evolved features this for now. More games will be added later.** Halo runs at 30 FPS on an
Xbox. Here it can run at 60 FPS or up to 120 FPS, at the game's normal speed.

**You need Halo: Combat Evolved (USA) (Rev 2), which is version 1.09 of the game.** It's the later North
American (NTSC) release. The part number is printed on the disc:

- Game of the Year, part no. X10-18964
- Best of Platinum Hits, part no. X11-04644
- Not For Resale, part no. X10-16812

Earlier North American discs (1.02 and 1.08, part no. X08-54601) and the European, Australian and Japanese
releases have a different version, so the option doesn't appear for them.

To turn it on:

1. Start Halo, then press **L + R + −** to open the in-game menu.
2. Press **R** until you reach the **Picture** tab.
3. Set **Display** to **VRR** or **120 Hz**. Docked, your TV needs to support 120 Hz.
4. Set **Frame rate patch** to **120 FPS**. If it's greyed out, the screen isn't in a 120 Hz mode.
5. Go to the **Game** tab and choose **Reset**. The patch starts with the game.

SW2XBOX remembers the choice for Halo. To go back, set it to **Off** and reset again.

**Finish your level before you stop playing with a patch on.** Halo's last checkpoint from that session isn't
loaded the next time the game starts. The levels you've completed stay saved.

Some other games already show a **Frame rate patch** option too. Those patches are experimental and haven't been
tested on a Switch 2 yet.

## Features

- **Your games:** a list or a grid with search, sorting, favourites and recent games. Box art and descriptions
  download from [ScreenScraper](https://www.screenscraper.fr) when you ask for them, without an account.
- **Settings for all games or just one**, changed in the settings or while you play.
- **Sharper picture:** 1x to 4x resolution, and FXAA or SMAA anti-aliasing. Resolution changes apply straight
  away. Higher ones need more power.
- **Retro TV look:** CRT presets, filters, scanlines and curvature, and 10 TV borders.
- **120 Hz and VRR** on the Switch 2's screen and on TVs that support them, or 4K on TVs at 60 Hz.
- **Smoother motion:** black frame insertion or frame generation, on a 120 Hz screen.
- **[120fps mode](#120fps-mode)** in Halo: Combat Evolved, with more games to come.
- **Console options:** region, PAL60, language, widescreen and 480p / 720p / 1080i, for games that support them.
- **Up to four controllers**, with button mapping, controller profiles and vibration.
- **Themes, fonts and touch controls** throughout.

## Known problems

- Save states aren't included yet. Saving inside a game works as on the Xbox.
- Each game's first start after an update can take longer, while its saved shaders are rebuilt.
- Half-Life 2 starts and plays, but slowly.
- Frame generation is demanding. It can turn itself off at high resolutions.

## Help test it

**Please test as many games as you can, and report what you find.** Every report helps decide what gets fixed
next. Crashes, missing graphics, sound problems and slow parts are all worth reporting, and so are games that
work well.

Open an [issue](https://github.com/Rodpad/SW2XBOX/issues) with:

- the game's name, region and version
- what happened, and where in the game
- whether you were playing handheld or docked, and any settings you changed
- `/switch/sw2xbox/video.log` from the SD card, or `previous-video.log` from the same folder if you've opened
  the app again since

## For developers

[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) explains how the emulator works, its files and options, the test
tools and how to build it. [docs/PORTING.md](docs/PORTING.md) has the porting notes.

## Credits

- [hakuX](https://github.com/rfandango/hakuX), the emulator core, which includes parts of
  [xemu](https://github.com/xemu-project/xemu).
- [FEX](https://github.com/FEX-Emu/FEX), which translates the Xbox's processor code.
- [SW2UI](https://github.com/Rodpad/SW2UI), the front end shared with SW2PS2, SW2NES and SW2SNES.
- [Duimon](https://github.com/Duimon/Retroarch-Overlays), for the TV borders (CC BY-NC-ND 4.0, unmodified).
- [ScreenScraper](https://www.screenscraper.fr), for box art and game descriptions.
- kaiHEN, libounce, OunceVK and the other libraries, fonts and shaders listed in the
  [third-party notices](ui/romfs/licenses/THIRD_PARTY_NOTICES.txt).

## Licence

SW2XBOX is licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)). The components it
includes keep their own licences, which ship inside the app.

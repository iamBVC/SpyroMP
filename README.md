# SpyroMP

A native Windows x64 build of **Spyro the Dragon** (PlayStation, 1998), made
from a community decompilation of the game, with an added **online co-op
mode**: several players go through the story together, each on their own PC.

![Two players in the Artisans home world, with the player list showing each one's health, lives and ping](media/preview.png)

> **No game data is included.** You need your own copy of the original disc
> (*Spyro the Dragon*, USA release) to run anything. See
> [Legal notice](#legal-notice).

---

## Contents

- [What this is](#what-this-is)
- [Features](#features)
- [Requirements](#requirements)
- [Setup](#setup)
- [Building](#building)
- [Running the game](#running-the-game)
- [Online co-op](#online-co-op)
- [Configuration](#configuration)
- [Command-line options](#command-line-options)
  - [Starting in a level](#starting-in-a-level)
- [Repository layout](#repository-layout)
- [How it works](#how-it-works)
- [Known limitations](#known-limitations)
- [Credits](#credits)
- [Legal notice](#legal-notice)

---

## What this is

The game's code comes from
[open-spyro](https://github.com/theMagicalKarp/open-spyro), a community decompilation of the original
PlayStation executable into C (plus a small set of hand-written assembly
routines). This repository takes that code and runs it natively on Windows:

1. the game's C is compiled to WebAssembly (wasi-sdk),
2. the WebAssembly is translated back into C (wasm2c),
3. that C is compiled with MSVC together with
   [PsyZ](https://github.com/Xeeynamo/psyz), a reimplementation of the
   PlayStation SDK on top of SDL3 (GPU rendering, audio, input).

The result is a single `spyro.exe`. The game's levels, models, textures, sound
and music are read at run time from **your** disc image; they are never part
of this repository.

## Features

- Native Windows x64 executable, no emulator.
- Any window size, resolution scaling up to 8x, widescreen (16:9, 21:9, or
  any aspect up to 8:3).
- Keyboard or gamepad, with remappable keys and an optional right-stick
  camera.
- Memory card saves in a standard 128 KiB `.mcd` file.
- **Online co-op** (UDP, one player hosts, up to 16 players):
  - every player sees the others' dragons, with their names above them;
  - a player list with each player's health (Sparx's colour), lives and
    ping (the round trip to the host, in milliseconds), hidden while you
    are the only one in the game;
  - shared progress: gems, dragons and eggs collected by anyone count for
    everyone;
  - enemies and other level actors are kept in sync, along with the riders,
    boulders, platforms and mines spawned during play;
  - gems dropped by enemies and chests land in the same place for everyone;
  - the group always travels together: when one player enters a portal, the
    others follow with the same flight and treasure tally;
  - the other players' flame breath, Sparx and sounds (positioned in 3D and
    fading with distance);
  - **proximity voice chat**: `V` turns your microphone on and off, and you
    are heard from where your dragon is;
  - each player keeps their own lives and respawns at their own checkpoint;
  - **bots**: `StartBot.bat` adds a companion that plays by itself.

## Requirements

- Windows 10 or 11, 64-bit, with an internet connection for the first build.
- Your own disc image of *Spyro the Dragon* (USA), as a `.cue` file with its
  `.bin`.

Everything else is installed by `build.ps1` when it is missing:

| Program | Installed with |
| --- | --- |
| Visual Studio 2022 Build Tools, C++ compiler (or any Visual Studio 2022 with *Desktop development with C++*) | winget |
| CMake 3.21 or newer | winget |
| Ninja | winget |
| Python 3.10 or newer | winget |
| Git for Windows (for Git Bash) | winget |
| The toolchain: wasi-sdk 34, wabt 1.0.42 (`wasm2c`), SDL3 3.4.16 | `tools/setup_toolchain.sh`, into `build/toolchain/` |

Programs are installed only after you confirm (or straight away with
`-Yes`); Windows may ask for permission. winget comes with Windows 10/11 as
*App Installer*. If you prefer, install the programs by hand: the script tells
you exactly what is missing.

## Setup

1. **Clone the repository**

   ```powershell
   git clone https://github.com/iamBVC/SpyroMP.git
   cd SpyroMP
   ```

2. **Add your disc.** Copy your `.cue` and `.bin` files into the `disc/`
   folder. The first `.cue` found there is used, so no configuration is needed.
   The folder is git-ignored apart from its `.gitkeep`.

3. **Optional: create your settings.** Copy `spyro.example.toml` to
   `spyro.toml` (git-ignored) and edit it. Every key is optional.

4. **Build** (next section). The first build installs whatever is missing,
   including the toolchain (about 600 MB of downloads, a few minutes). Deleting
   the `build` folder deletes the toolchain too; the next build installs it
   again.

## Building

From PowerShell in the repository folder:

```powershell
.\build.ps1
```

This loads the MSVC environment by itself, configures CMake with Ninja and
builds a Release executable at `build\win64\spyro.exe`. Missing programs
and the toolchain are installed first (see [Requirements](#requirements));
anything it cannot fix by itself, it explains. The full output of the last build is in `build\build.log`.

| Option | Effect |
| --- | --- |
| `-Config RelWithDebInfo` / `-Config Debug` | another build type |
| `-Yes` | install missing programs without asking |
| `-Setup` | run the toolchain setup again, with its checks |
| `-Clean` | delete `build\win64` first (the toolchain is kept) |
| `-Run` | start the game after building |

## Running the game

```powershell
.\build\win64\spyro.exe
```

The game boots as on the console: logo, title screen, then *New game* or
*Load game* from the memory card.

**Autosave.** About a second after you come back from a level to its home world
(levels 10, 20, 30, 40, 50 and 60), the game saves by itself in the slot you
started or loaded the game from, over the save that was there. There is no
message on screen; the log has an `autosaved in slot` line. A game started
without a memory card, or straight in a level from the settings, has no slot, so
it is not saved.

Default keyboard controls (changeable in `spyro.toml`):

| PlayStation | Keys |
| --- | --- |
| D-pad | `W` `A` `S` `D` or the arrow keys |
| Cross (jump) | `K` or `Space` |
| Square (charge) | `J` or `left Shift` |
| Circle (flame) | `L` or `left mouse button` |
| Triangle | `I` or `right mouse button` |
| L1 / R1 | `Q` / `E` |
| L2 / R2 (camera) | `U` / `O` |
| Start | `Enter` |
| Select | `Backspace` |
| Microphone on/off (online) | `V` |

In `[input.keyboard]` each button takes up to 4 names. The mouse buttons are
`mouse_left`, `mouse_middle`, `mouse_right`, `mouse_x1` and `mouse_x2`; the
microphone key can't be one of them.

A connected gamepad works without any setup. The backquote key `` ` `` (or
L3+R3) toggles a diagnostics overlay.

## Online co-op

One player **hosts**, the others **join** with the host's address. Everyone
needs their own copy of the game, and the same `spyro.exe` as the host: each
build carries an id made from its code, and the host refuses a player whose
build is different. Both see it in the player list (and the log): the host
names the player refused, and the player is told to get the host's version.
Share the package made by `Package.bat` again after every rebuild.

### Hosting

```powershell
.\build\win64\spyro.exe --host --name YourName
```

Start or load a game from the title menu as usual. The host's save is the
group's save: its progress becomes everyone's.

The host must accept **UDP port 47300** (or the port set in `spyro.toml`).
The first time you host, the game looks for its Windows Firewall rule
("SpyroMP UDP 47300") and, if it is missing, asks Windows to add it: accept
the administrator prompt once, and the rule stays for later games. If you
decline, players from other PCs may not get in. For players outside your
local network, also forward that UDP port on your router to this PC (give
the PC a fixed address in the router, so the forward keeps pointing at it).

### Joining

```powershell
.\build\win64\spyro.exe --join HOST_ADDRESS --name YourName
```

`HOST_ADDRESS` is an IP address or host name, optionally followed by
`:port`. A joining game waits on the title screen, with its controls disabled,
until the host is in play. It then loads straight into the host's level with
the group's progress.

### Helper scripts

- `StartHost.bat` hosts a game; it asks for the host's name.
- `StartClient.bat` joins one; it asks for the player's name and the
  server's IP address (`IP` or `IP:port`).

Both offer the last value typed (kept in `name.txt` and `host.txt`,
git-ignored): press Enter to reuse it.

- `StartBot.bat` sends a bot into the game you host on this PC (see *Bots*
  below). `StartBot.bat NAME HOST` gives it another name, or another host's
  address. Start it again for more bots, each with its own name.
- `TestHost.bat` and `TestClient.bat` test multiplayer on one PC: start both,
  and the client joins `127.0.0.1`. They play as `TestHost` and `TestClient`.

Each run writes its full output to `logs\<script>_<date>_<time>.log`
(git-ignored). If the game crashes, the log ends with a `native: crash:` line.

- `Package.bat` puts the built `spyro.exe`, the disc image in `disc/`,
  `StartHost.bat`, `StartClient.bat`, `StartBot.bat` and a short guide for players
  (`tools/package/README.md`) in `dist\SpyroMP_<date>.zip`. `dist/` is
  git-ignored. See the legal notice below before sharing it.

### What is shared, and what is not

| Shared by the group | Kept by each player |
| --- | --- |
| gems, dragons, eggs and the totals | lives and health |
| collected gems and defeated enemies | the last checkpoint reached |
| freed dragons (the statue disappears at once for everyone) | the camera and the controls |
| the current level (the group travels together) | the memory card |
| dialogues and the endings (they play for everyone) | the pause, inventory and save menus |
| flight levels: the clock, the targets and the results | the scene of a dragon they freed |
| bosses: their phase, health, moves and camera shots | |

**Voice chat.** Press `V` to turn your microphone on, and again to turn it
off. It is off when the game starts, and while it is off it is closed: nothing
is recorded. With nobody else in the game the key does nothing, and when the
last of the others leaves, your microphone is turned off: press `V` again once
someone is back. While it is on it stays on, even with the game in the background,
but only speech is sent, not the silence between sentences. The player list
shows your microphone's state, and a green loudspeaker marks whoever is
talking, in the list and above their dragon. A voice comes from the side its
dragon is on, fades with distance and is gone at about the far end of a large
area; players in another level are not heard. It keeps working in the pause
menu and during dialogues. Use headphones: there is no echo cancellation, so
a microphone near the loudspeakers sends the others' voices back to them.
Voices travel through the host, unencrypted, on the same UDP port as the game,
at about 80 kbit/s per speaker and listener. `voice`, `voice_key`,
`voice_volume` and `voice_mic` in `[multiplayer]` change it or turn it off.

If the others hear you too softly or too loudly, set `voice_mic_gain` in
`[multiplayer]`: 1 leaves your microphone as it is, 2 doubles it, 0.5 halves
it (0.1 to 8). A compressor turns loud peaks down, both on your microphone
and on the voices you hear, so raising the gain or `voice_volume` does not
make a voice distort. The one on your microphone is set by
`voice_comp_threshold` (in dB, -6 by default: the level above which it acts)
and `voice_comp_ratio` (4 by default: 4 dB above it come out as 1 dB; 1 turns
it off). A lower threshold or a higher ratio evens out whispers and shouts
more, but makes the voice quieter: make up for it with `voice_mic_gain`.
Whatever the settings, a fixed limiter keeps the peaks below full scale. None of
this can repair a microphone that already distorts in Windows: lower its
level there.

**Flight levels.** The group flies together on the host's clock. A target
one player takes (a ring, arch, boat, plane or chest) is taken for everyone.
When the run ends for one player (time up, a crash, or the victory lap), it
ends for everyone with the same results, and the choice made there (try
again, or leave) is everyone's.

**Dying.** A player who dies with a spare life left respawns at the
checkpoint and loses it, as in the original game. A player with no spare life
left gets no game over: their dragon disappears and they wait (the player
list shows them as `DEAD`) while the others go on. When the group leaves the
level they come back with 1 spare life. When nobody in the level is left
alive, everyone there respawns at the start of the level with 1 spare life.

**Bots.** A bot is a player that plays by itself, in a game with no window and
no sound: its terminal says what it is doing. It follows the host the way the
host went, jumps and glides included, and is put back next to them when it
gets lost, stuck or falls. It attacks the enemies near the host, with the flame
and then, if that does nothing, with a charge. When it is hurt it hunts the
animals that leave a butterfly. It changes level with the group, and in a
flight level it flies behind the host. It frees no dragons, starts no
dialogues, takes no keys and enters no portals: those are left to you. Gems it
runs over count for everyone. It never runs out of lives, and it does not count
as a player left alive: if all the people are out of lives, they respawn. It
saves nothing. Each bot is a whole copy of the game, so it uses the PC's
processor and graphics card.

**Quitting.** Quit Game in the pause menu (in a world's home) takes only that
player back to the title screen; the others keep playing.

**Pausing.** The pause menu stops only the game of the player who opened it,
host included. The others keep playing, and see that player's dragon standing
still where it was. Enemies and bosses near it are run by someone else
meanwhile, and a flight level's clock does not stop. The same goes for the
inventory, a fairy's save menu and the scene of a freed dragon: only the player
who freed it watches the scene. For the others the statue disappears at once,
the dragon counts as freed, and they respawn where they did before.

**Enemies.** Each enemy is run by the game of the player nearest to it, and
the others follow it: not only where it is, but what it is doing (asleep,
charging, taking aim, how far along its path) and what it does next. Its
defeat plays in every game. An enemy right next to your dragon sees your
dragon, whoever runs it.

**Bosses.** A boss goes after the nearest player: that player's game runs it
and the others follow it move by move, so everyone sees the same fight and
the same defeat. A player who hits the boss takes it over for a few seconds,
so the hit is judged from where they stand (behind Doctor Shemp, in
Blowhard's sight). The boss's shots and rocks fly in every game, and they hurt
any player they reach. Its camera shots, and the moments it freezes the
controls, are only for the players near it: a player far from the fight
keeps their own camera and controls.

**Joining late.** A player who joins, arrives in a level later than the
others, or respawns, finds the actors the group defeated in this visit of
the level gone (after a few seconds, the pods Metalhead draws his power from
included), and a boss at the point the group reached, or gone if it was
defeated. If the player whose game runs the boss dies, another player's game
goes on with the fight from there; the player who died finds the gates and
fences the fight has opened still open. A defeated enemy whose gems nobody has picked up yet leaves them
in every game, so anyone can pick them up; they then count for the group
and go from the other games.

**Doors, switches and moving scenery.** Doors, bridges and platforms that
someone has opened or moved, and switches and other fixed props someone has
set off, are found that way by a player who joins or
arrives later, and by one who was elsewhere when it happened (after a few
seconds). A piece that was changed in more than one game is left as each
game has it. Checkpoints are each player's own.

**Things spawned during play.** The few things a level spawns while it runs
that matter to the game are the same in every game: Blowhard's rim riders,
the boulders thrown in Tree Tops and Metalhead, Metalhead's floating
platforms, Gnorc Cove's mines and barrels, and the swooper a knocked brawler
in Dry Canyon lets go. The game of the player nearest to whatever spawned
them runs them, and the others show them where it has them; hitting one
counts in every game. Shots, sparks, debris and other short effects stay each
game's own.

**Eggs.** An egg thief caught by one player is caught for everyone, and the
egg counts once, for the group.

**Saves.** Each player saves only on their own memory card, and the autosave
works in every player's game when the group goes back to a home world. A game
that joins another uses a card of its own, the usual one with `_mp` added to its
name: `card1_mp.mcd` next to `card1.mcd` (in `%APPDATA%\SpyroMP\spyro\`, or
where `spyro.toml` or `--memcard` puts it). It saves the group's progress there,
in slot 1 unless it loaded another, as soon as it has taken it, so single-player
saves are never touched.

## Configuration

Settings are read from `spyro.toml` in the repository root (the executable
finds it from `build\win64` by itself), or from the files passed with
`--config`. Command-line options override them. `spyro.example.toml` documents every
key. The main sections:

| Section | What it sets |
| --- | --- |
| `disc` | the `.cue` to use (default: the first one in `disc/`) |
| `[memcard]` | the memory card files for ports 1 and 2 |
| `[input]`, `[input.analog.*]`, `[input.camera]` | pad type, stick response, right-stick camera |
| `[input.keyboard]` | the keys for each pad button |
| `[video]` | resolution scale, aspect ratio, HUD placement |
| `[multiplayer]` | `mode` (`off`, `host`, `join`), `address`, `port`, `name`, and the voice chat (`voice`, `voice_key`, `voice_volume`, `voice_mic`, `voice_mic_gain`, `voice_comp_threshold`, `voice_comp_ratio`) |
| `[debug]`, `[debug.start]` | frame limiter, logging, overlay, booting straight into a level ([IDs](#starting-in-a-level)) |

Any key can also be set from the command line with
`--set KEY=VALUE`, for example `--set video.aspect=21:9`.

## Command-line options

| Option | Effect |
| --- | --- |
| `--host` | host an online game |
| `--join HOST[:PORT]` | join the host at that address |
| `--name NAME` | your name in the player list |
| `--bot` | with `--join`: a bot plays, with no window, sound or memory card |
| `--disc FILE.cue` | use this disc image |
| `--memcard FILE.mcd` / `--memcard2 FILE.mcd` | memory card for port 1 / 2 (`none` = empty) |
| `--resolution-scale N` | render scale 1 to 8, or `auto` |
| `--aspect W:H` | aspect ratio (`4:3`, `16:9`, `21:9`, ... or `auto`) |
| `--set KEY=VALUE` | set any configuration key |
| `--config FILE.toml` / `--no-config` | read this settings file / none |
| `--fast` | no frame limiter |
| `--log-level LEVEL` | `debug`, `info`, `warn` or `error` |

Testing and automation options: `--headless`, `--frames N`, `--screenshot`,
`--capture`, `--shot N`, `--press N:BUTTONS[:HOLD]`, `--warp N:LEVEL`,
`--deterministic`, `--ram-dump`, `--wav`. Their full description is at the top
of `src/native/host/main.c`.

### Starting in a level

To test a level, set `debug.start.level` to its ID: the game skips the logo,
title and intro, and starts a new game there.

```powershell
.\build\win64\spyro.exe --set debug.start.level=21
```

| World | Home | Level 1 | Level 2 | Level 3 | Boss | Flight |
| --- | --- | --- | --- | --- | --- | --- |
| Artisans | `10` Artisans | `11` Stone Hill | `12` Dark Hollow | `13` Town Square | `14` Toasty | `15` Sunny Flight |
| Peace Keepers | `20` Peace Keepers | `21` Dry Canyon | `22` Cliff Town | `23` Ice Cavern | `24` Doctor Shemp | `25` Night Flight |
| Magic Crafters | `30` Magic Crafters | `31` Alpine Ridge | `32` High Caves | `33` Wizard Peak | `34` Blowhard | `35` Crystal Flight |
| Beast Makers | `40` Beast Makers | `41` Terrace Village | `42` Misty Bog | `43` Tree Tops | `44` Metalhead | `45` Wild Flight |
| Dream Weavers | `50` Dream Weavers | `51` Dark Passage | `52` Lofty Castle | `53` Haunted Towers | `54` Jacques | `55` Icy Flight |

Gnasty's World is laid out differently: `60` Gnorc Gnexus (home), `61` Gnorc
Cove, `62` Twilight Harbor, `63` Gnasty Gnorc (boss), `64` Gnasty's Loot.

To test a level online, only the host sets it; a player who joins is taken to
the host's level:

```powershell
.\build\win64\spyro.exe --host --name TestHost --set debug.start.level=63
```

```powershell
.\build\win64\spyro.exe --join 127.0.0.1 --name TestClient
```

The same setting can go in `spyro.toml`, where it applies to every start,
`TestHost.bat` included, until it is removed (or set to 0, the title screen):

```toml
[debug.start]
level = 63
```

To start with some progress instead of a new game, add `debug.start.direct` and
`debug.start.save`, the path of a save image: the 1536 (0x600) bytes of one save
slot, laid out as in `include/save_game.h`. The level is still
`debug.start.level`. Online, the host's save counts; a player who joins has
theirs ignored.

```powershell
.\build\win64\spyro.exe --set debug.start.level=21 --set debug.start.direct=true --set debug.start.save=progress.sav
```

## Repository layout

| Path | Contents |
| --- | --- |
| `src/main/`, `src/overlays/`, `include/` | the decompiled game code (C) and its headers |
| `asm/` | the routines kept as assembly, and the game's data sections |
| `src/native/game/` | native-only game code: multiplayer (`mp/`), debug helpers |
| `src/native/host/` | the Windows host: entry point, config, input, overlay, networking (`mp_net.c`), voice chat (`voice.c`) |
| `src/native/handasm/` | the assembly routines translated to C |
| `config/` | symbol addresses and the overlay and WAD layout |
| `cmake/`, `CMakeLists.txt`, `build.ps1` | the build |
| `tools/` | toolchain setup and the build helper `spyrotool` (Python) |
| `third_party/` | PsyZ, Dear ImGui, ImPlot, tomlc17 |
| `disc/` | where your disc image goes (git-ignored) |

## How it works

- **Memory.** The game runs in a WebAssembly memory laid out like the
  PlayStation's address space, so its pointers and fixed addresses work
  unchanged.
- **Data.** The executable's and overlays' read-only and initialised data are
  generated at build time from `asm/**/data/` and built into the executable.
  Everything else (levels, models, textures, sound, music, cutscenes) is
  streamed from your disc image, as on the console.
- **Multiplayer.** Every frame each player sends a compact state packet: the
  dragon's state block, the flame breath, health, lives and recent sound
  events. Other players are drawn by briefly swapping their state into the
  game's single Spyro record and calling the game's own drawing routines.
  Shared progress is the set of things taken in each level, and the counters
  are worked out from it, so nothing is counted twice, not even a gem two
  players touch at once. Each enemy is simulated by the player nearest to it
  and its position, animation and inner state are sent to the others; hits and
  pickups travel as events.
  The details are in the comments of `src/native/host/mp_net.c` and
  `src/native/game/mp/`.

## Known limitations

- Saves made online with builds before network version 14 can hold more gems
  and dragons than a level has. Each level's count puts itself right when you
  enter that level while hosting or joined (flight levels at once).
- An enemy too far from your dragon to be drawn does not play its defeat: it
  is gone when you get there.
- A lift that goes up and down on its own can be at a different point in each
  game.
- Of the actors spawned during play, only the kinds listed under "Things
  spawned during play" are shared; other spawns (shots, debris, effects)
  differ from game to game. A boulder or platform that another player's game
  has and this one does not yet is shown here; one this game spawned that the
  other player's has not is hidden. For a moment after the player who runs
  them changes, each game may show its own.
- Doors and props reach the state another player left them in, but not
  always the way there: a door opened elsewhere is found open (or opening)
  a few seconds later, without the scene that plays when it opens. A prop
  that moves on its own after being set off (rather than standing still) is
  not shared.
- If a player disconnects during a boss fight, another takes the boss over
  only after about a second.
- If the host quits, the game ends for everyone; there is no host migration.
- What happened in a level while you were paused (an enemy or a boss defeated)
  is found done when you come back, without its scene.
- Only the USA release of the disc is supported.

## Test status

The online tests ran on one PC, with two copies of the game and, for many of
them, a simulated slow network: up to 150 ms each way (give or take 60 ms) and
15% of the packets lost.

| What | Status |
| --- | --- |
| Toasty | fought from start to defeat by a simulated player, as host and as client; the player running him dying, and joining during the fight and after it, tested too |
| Doctor Shemp | the same: his three phases and all his attacks |
| Metalhead | the same |
| Gnasty Gnorc | the thieves, the chase, the defeat and the ending tested, fought by the host and by the client |
| Blowhard | his three phases, fought to defeat; the host, the client or both dying in the second one, with and without a checkpoint |
| Jacques | tested through his phases |
| Flight levels, deaths, egg thieves, joining late | tested, also on the simulated network |
| Pausing while the others play | tested with the host and a client pausing in levels, the host in a flight level, and one of them during the fights with Toasty, Doctor Shemp, Blowhard and Metalhead |
| Freeing a dragon | by the host and by a client: the other player never leaves the game |
| Enemies | their state compared once a second between two games in 11 levels, some on the simulated network: the same but for moments around a change |
| Gems and dragons | three players taking the same ones at the same moment, also on the simulated network: counted once |
| The balloon | taken by the host and by the client: the group arrives together |
| Dying after a boss's first stage | tested against Toasty, Doctor Shemp, Blowhard and Metalhead: the fight goes on; not completed against Jacques and Gnasty Gnorc |
| Autosave | tested alone and with two players |
| Dropped gems | same place in every game: tested with two players in 8 levels, also on the simulated network, with a third joining after the drops, and after the player who dropped them left |
| Bots | following a host that wanders at random in 7 levels, fighting and recovering health in 6, flight level, changing level, three at once; not against the bosses |
| Voice chat | tested with a recorded voice; not with two real microphones |
| Mouse buttons as controls | the settings are accepted; the clicks are not tested |
| Playing over a real internet connection | played by hand in the Artisans levels; the faults found there are fixed, and the fixes tested only on one PC |

### Test commands

These environment variables drive the game for tests. Set them in PowerShell
before starting it; they last until that window is closed, or until
`Remove-Item Env:NAME`.

| Variable | Effect |
| --- | --- |
| `SPYROMP_NET_SIM=delay:jitter:loss` | every packet this game sends leaves DELAY ms late, give or take JITTER ms, and LOSS percent are dropped |
| `SPYROMP_TEST_GEMS=1` | logs where every dropped gem is, every 150 frames |
| `SPYROMP_TEST_DUMP=MS` | every MS milliseconds of the PC's clock (whole seconds), logs where the dragon, the level's actors and its moving scenery are, the counters and the looping sounds: the same instants in every game on the PC, to compare them |
| `SPYROMP_TEST_PICKUP=-SECONDS` | takes the nearest gem and frees a dragon at each multiple of SECONDS of the PC's clock |
| `SPYROMP_TEST_HURT=N` | leaves a bot with little health at frame N |
| `SPYROMP_TEST_FIGHT=frame:role:period` | from FRAME on, plays the fight in Toasty's, Doctor Shemp's, Blowhard's, Metalhead's and Gnasty Gnorc's levels, only while hosting or joined. ROLE: 1 fights, hitting every PERIOD frames; 2 stays where it is; 3 stays near the boss without hitting it. In the other levels, but for flight levels, it goes from one enemy to the next |

For example, a host that beats Toasty on its own, over a slow network:

```powershell
$env:SPYROMP_NET_SIM = "100:40:5"
$env:SPYROMP_TEST_FIGHT = "600:1:90"
.\build\win64\spyro.exe --host --name TestHost --deterministic --set debug.start.level=14
```

`--deterministic` ignores the keyboard and the gamepad. Add `--headless` to
hide the window, and `--frames 3000` to end the run by itself. The fight's
progress is logged on `mp: fight:` lines.

## Credits

- **[open-spyro](https://github.com/theMagicalKarp/open-spyro)** — the decompilation of *Spyro the Dragon* this project is
  built on.
- **[PsyZ](https://github.com/Xeeynamo/psyz)** — the PlayStation SDK
  reimplementation used to run the game.
- **[Dear ImGui](https://github.com/ocornut/imgui)** and
  **[ImPlot](https://github.com/epezent/implot)** — the overlay and player
  list.
- **[tomlc17](https://github.com/cktan/tomlc17)** — the settings file parser.
- **[wasi-sdk](https://github.com/WebAssembly/wasi-sdk)**,
  **[wabt](https://github.com/WebAssembly/wabt)** and
  **[SDL3](https://github.com/libsdl-org/SDL)** — the toolchain and platform
  layer.

The versions in use are listed in [third_party/README.md](third_party/README.md).

## Legal notice

**This is an unofficial, non-commercial fan project.** It is not affiliated
with, authorised or endorsed by Sony Interactive Entertainment, Insomniac
Games, Activision or any other rights holder.

- ***Spyro the Dragon*** — the game, its name, characters, artwork, music,
  sound and all related trademarks — belongs to its respective owners. No
  claim of ownership is made over any of it.
- **No game assets are distributed.** The disc image is excluded from this
  repository (`.gitignore` blocks `.bin`, `.cue`, `.iso` and `.chd` files and
  the contents of `disc/`). To play you need your own legally obtained copy of
  the game.
- **The game code.** The C sources and assembly in this repository are a
  decompilation of the original game, modified to run natively and to add
  multiplayer. They are derived from the original work. The maintainers of
  this repository claim no copyright or other rights over them, original or
  modified.
- **No license is granted by this repository** over the game or the code
  derived from it. Any original additions by this repository's maintainers are
  dedicated to the public domain under
  [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/), as far as the
  law allows, in the same spirit as the open-spyro project.
- **Built executables are not to be shared.** `spyro.exe` embeds the game's
  original data sections, so it should only be built and used by people who
  own the game.
- **Third-party components** in `third_party/` keep their own licenses, found
  in each folder: PsyZ (MIT), Dear ImGui (MIT), ImPlot (MIT) and tomlc17 (MIT).
  The toolchain downloaded by `tools/setup_toolchain.sh` (wasi-sdk, wabt,
  SDL3) is under its own licenses.

If you are a rights holder and have a concern about this repository, please
open an issue and it will be addressed promptly.

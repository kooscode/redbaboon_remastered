# RedBaboon Remastered

<p align="center">
  <a href="https://discord.gg/8zApSbvTpZ"><img src="docs/images/discord_oxos_xodk.png" width="112" alt="OXOS and XODK"></a>
  <br><b><a href="https://discord.gg/8zApSbvTpZ">Join the OXOS and XODK Discord server</a></b>
</p>

<p align="center">
  <img src="docs/images/remaster_real_xbox.jpg" width="720" alt="RedBaboon Remastered: a sunset dogfight at 720p, captured from a real Xbox">
  <br><sub>A sunset dogfight at 720p, captured from a real Xbox.</sub>
</p>

A 3D arcade dogfighting game for the original Xbox: 1930s alternate-history air combat over a jungle island, in a
dark, serious world of intelligent apes. Remastered from the ground up on **[XODK](https://github.com/kooscode/xodk)**,
the Xbox Open Development Kit.

You are Captain "Red" Baboon, a scarred ace in a heavy crimson fighter. The Silverback Syndicate's sky pirates are
raiding Isla Platano: shoot them down with your machine guns ("bananas", the squadron calls them) and rockets, fly the
canyon past the ancient idols, and bring down their war zeppelin, the Silverback.

## Try it now

Download the latest build from [Releases](https://github.com/kooscode/redbaboon_remastered/releases/latest):

- **xemu:** `RedBaboon.iso`. Load it with Machine > Load Disc. Turn on xemu's "Use DSP" audio setting, or the reverb,
  equalisers and radio effects are not heard; for 720p, set the AV pack to HDTV and turn the HD modes on in the dashboard.
- **Xbox:** `default.xbe`. Copy it into a folder of its own on the console (e.g. `F:\Games\RedBaboon\default.xbe`) and
  start it from your dashboard. 720p and 1080i need the HDTV AV pack and the dashboard's HD settings; otherwise it runs at
  480p.

## Remastered on XODK

<a href="https://github.com/kooscode/xodk"><img src="docs/images/made_with_xodk.svg" width="240" align="right" alt="Made with XODK"></a>

The original RedBaboon ran on nxdk and pbkit at 480p. The remaster moved it onto
[XODK](https://github.com/kooscode/xodk), and XODK is what made this remaster possible:

- **720p and 1080i:** up from 480p, in 16-bit colour with the GPU's own dithering.
- **Full NV2A hardware graphics:** XODK's OpenGL 1.5, with ARB vertex programs and all eight register combiner stages.
  Planes lit per pixel through normal maps, a reflective sea, light shafts, lit clouds, rain drawn on the GPU.
- **The whole APU:** the effects play on its hardware voices, and everything runs through its DSP: a reverb per
  place, equalisers, the radio's distortion and a master compressor.
- **Modern C++:** C++23 on LLVM 21, with threads. Everything is generated on a loading thread behind a 60 fps loading
  screen.
- **SDL3 and the console:** controllers through SDL3; settings, launching and the debug log through XODK.

### The original and the remaster

<table>
<tr>
<th width="50%">The original (nxdk, 480p)</th>
<th width="50%">Remastered (XODK, 720p)</th>
</tr>
<tr>
<td width="50%"><img src="docs/images/original_loading.jpg" alt="The original loading screen: the logo and a progress bar" width="450"></td>
<td width="50%"><img src="docs/images/remaster_loading.jpg" alt="The remaster's loading screen: the Captain's portrait flickering over a survey map of the island" width="450"></td>
</tr>
<tr><td colspan="2" align="center"><sub>The loading screen: the remaster's is drawn from the terrain, with the Captain's portrait flickering over it</sub></td></tr>
<tr>
<td width="50%"><img src="docs/images/original_title.jpg" alt="The original title screen over the island" width="450"></td>
<td width="50%"><img src="docs/images/remaster_title.jpg" alt="The remaster title screen over the volcano" width="450"></td>
</tr>
<tr><td colspan="2" align="center"><sub>The title screen</sub></td></tr>
<tr>
<td width="50%"><img src="docs/images/original_island.jpg" alt="The original over the island coast" width="450"></td>
<td width="50%"><img src="docs/images/remaster_island.jpg" alt="The remaster over the island coast, lit per pixel" width="450"></td>
</tr>
<tr><td colspan="2" align="center"><sub>Over the island</sub></td></tr>
<tr>
<td width="50%"><img src="docs/images/original_canyon.jpg" alt="The original canyon run" width="450"></td>
<td width="50%"><img src="docs/images/remaster_canyon.jpg" alt="The remaster canyon run, in the canyon's shadow" width="450"></td>
</tr>
<tr><td colspan="2" align="center"><sub>The canyon run</sub></td></tr>
<tr>
<td width="50%"><img src="docs/images/original_raider_down.jpg" alt="The original: a pirate shot down" width="450"></td>
<td width="50%"><img src="docs/images/remaster_raider_down.jpg" alt="The remaster: a pirate going down in smoke and fire" width="450"></td>
</tr>
<tr><td colspan="2" align="center"><sub>A pirate going down</sub></td></tr>
</table>

### From the afternoon into the night

The light moves on as the mission goes, and every mission brings its own weather:

<table>
<tr>
<td width="50%"><img src="docs/images/remaster_golden_hour.jpg" alt="Golden hour over the sea, sun glitter on the water" width="450"><br><sub>Golden hour: sun glitter and Fresnel reflections on the sea</sub></td>
<td width="50%"><img src="docs/images/remaster_dusk.jpg" alt="Dusk over the sea" width="450"><br><sub>Dusk: the last light, navigation lights on</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/images/remaster_night_rain.jpg" alt="Night flight in the rain" width="450"><br><sub>Night, in the rain: drawn entirely on the GPU</sub></td>
<td width="50%"><img src="docs/images/remaster_storm.jpg" alt="A thunderstorm lit by lightning" width="450"><br><sub>A thunderstorm, lit by lightning</sub></td>
</tr>
</table>

<sub>The screenshots on this page are from xemu; the one at the top is from a real Xbox.</sub>

## The game

- One level, "Raid on Isla Platano": three waves of pirates, an optional canyon run and a zeppelin boss, about 8-12
  minutes, at three difficulties (EASY, MEDIUM, HARD; in the options).
- Everything is made by code at start-up: meshes, textures, the survey map, the font, the music and the sound. The game
  is a single `default.xbe` with no data files.
- The light goes from the afternoon through golden hour, sunset and dusk into a moonlit night as the mission goes on,
  so the zeppelin is fought by moonlight. Each mission has its own weather (clear, cloud, mist, rain, thunderstorms),
  which can turn as the fight goes on.
- A dark war score (war drums, low brass, cellos and basses, a low choir) whose layers build with the fight, all from
  the game's own synthesizer.
- Runs in [xemu](https://xemu.app) and on any original Xbox that runs homebrew (720p and 1080i need the HDTV AV pack
  and the dashboard's HD settings).

## Controls

| Input | Action |
|---|---|
| Left stick | Pitch and turn (the plane banks into turns and levels its wings when released) |
| Right stick | Up: boost, down: brake; left/right: rudder |
| Right trigger | Machine guns |
| Left trigger | Rocket |
| A | Stunt: loop, Immelmann turn or barrel roll, by the left stick's direction |
| B | Next target |
| X (hold) | Target view |
| Y (hold) | Look back |
| White / Black | Chase / close chase camera |
| Start | Pause (Options: difficulty, resolution, effects quality, invert, volumes) |
| Back | Objective and score; on the title screen, quit to the dashboard |
| Y (title screen) | Options |

The full list is in [docs/design.md](docs/design.md) §3; the game shows it too, before the mission starts.

## Building

The game builds with plain GNU make against the [XODK](https://github.com/kooscode/xodk) SDK as released: version 0.1.14,
from [XODK's releases](https://github.com/kooscode/xodk/releases). It needs LLVM 21 (on Ubuntu 26.04:
`sudo apt install clang-21 lld-21 llvm-21`). Once:

```sh
git submodule update --init   # OXOS, for the xemu rig
make                          # the first build downloads XODK 0.1.14 into third_party/xodk_sdk, checks it, then builds
```

The download uses `curl`, or `gh` with your GitHub login when that fails; with the zip already at hand,
`make XODK_ZIP=xodk_v0.1.1_linux_x86_64.zip`. A zip whose SHA-256 does not match is deleted and the build stops.

To build against another XODK SDK (one you unzipped yourself, or an XODK source tree's `build/sdk/xodk` when working on
XODK itself), set `XODK_SDK` to the folder that holds `xodk.mk`, in a `local.mk` next to the Makefile (not in git) or on
the command line.

| Command | What it does |
|---|---|
| `make xodk_sdk` | fetches the XODK SDK release into `third_party/xodk_sdk` (the first `make` does it too) |
| `make` | builds the game: `build/RedBaboon/default.xbe` |
| `make iso` | `build/RedBaboon.iso`, an XISO to load in xemu |
| `make test` | builds and runs the host tests: flight model, a headless simulation of whole missions, supply crates, the seed parser, the difficulty levels, the settings file |
| `make preview` | renders the procedural meshes and textures to PNG files in `build/preview/` |
| `make audio_render` | renders the effects, music states and battle scenes to WAV files in `build/audio/` |
| `make audio_game` | runs the game's audio through a whole mission on the PC: `build/audio/game_path.wav` |
| `make xemu` | runs the game in xemu at 720p (`tools/xemu/run.py`; `ARGS=...` adds options) |
| `make clean` | deletes `build/` |

Everything a build writes goes under `build/`.

### Your own portrait

The loading screen shows a portrait of the Captain that the build paints by code. To show an image of your own
instead, save it as `assets/portrait.png` and run `make`: the build crops its middle square, scales it to 512 x 512
and uses its alpha channel as the outline it blends with (without one, a near-black background is keyed out, so a
portrait lit out of black needs no alpha). Any 8- or 16-bit, non-interlaced PNG works; take the file away to go back
to the painted one. `build/preview/portrait.png` and `portrait_16bit.png` show what the game gets.

## Running your own build

- **xemu:** load `build/RedBaboon.iso` (Machine > Load Disc). For 720p, set the AV pack to HDTV and turn the HD modes
  on in the dashboard. `tools/xemu/run.py build/RedBaboon` does both on the [OXOS](https://github.com/kooscode/oxos)
  serial kernel, keeps the debug log, and takes screenshots and recordings with a virtual controller
  (`--steps "wait:30,shot,START,record:20"`, `--autoplay`).
- **Xbox:** copy `build/RedBaboon` to a folder of its own on the console and start it from your dashboard.
- **Self-play:** an `autoplay.txt` next to `default.xbe` makes the game fly itself, for testing and recordings;
  `seed=fixed` in it gives the same mission every run, `weather=storm` and `time=90` a weather and a time of day,
  `difficulty=easy` a difficulty (HARD without it) ([docs/design.md](docs/design.md) §9).
- **Frame readout:** hold both triggers and click the right stick for the frame, submit and swap times in a corner.
- **Trace build:** `make trace` builds `build/RedBaboonTrace/default.xbe`, which keeps its latest run's log in
  `E:\UDATA\52420001\log.txt` on the console (up to 4 MB, made anew each start), with a `render: frames:` line every
  5 s (frame, CPU and GPU time by pass, free memory). A plain `make` writes no log file ([docs/design.md](docs/design.md) §9).

## Source layout

| Folder | What |
|---|---|
| `src/core/` | vector maths and the mesh and image types shared by everything |
| `src/render/` | the renderer on XODK's OpenGL: vertex programs, register combiners, the deco font |
| `src/audio/` | synthesizer, sound effects, music, mixer, and the APU's voices and DSP effects |
| `src/content/` | the procedural content: island, sea, planes, zeppelin, props, textures, HUD art |
| `src/game/` | flight model, AI, weapons, mission, camera, HUD and menus |
| `src/platform/` | controller input through SDL3; settings, launching and the log on XODK |
| `tests/host/` | host tests and audio checks, with null renderer, audio and input |
| `tools/preview/` | host preview of the procedural content (a small software rasteriser) |
| `tools/xemu/` | the xemu rig: run, screenshots, recordings, a virtual controller |
| `docs/` | design, C++ style, the xemu rig |
| `third_party/xodk_sdk/` | the [XODK](https://github.com/kooscode/xodk) SDK release the build downloads (not in git) |
| `third_party/oxos/` | [OXOS](https://github.com/kooscode/oxos) (submodule; the xemu rig uses `../OXOS` or `OXOS_DIR`) |

The code follows [docs/cpp_style.md](docs/cpp_style.md).

## The original

RedBaboon (v0.03, nxdk and pbkit, 480p) is in the `master` branch; its cover art is `docs/images/cover.jpg` and a
recording on a real Xbox `docs/images/gameplay.jpg`.

## How the original was made

RedBaboon was built 100 % by [Claude Code](https://claude.com/claude-code): design, code, art, music, sound and
testing, in about 18 hours from the first commit to the first release. It is about **28,000 lines of C++** (24,600 for
the game itself) and 218 lines of Cg shaders, with no hand-made assets and no human-written code.

**A studio of agents.** A lead session wrote the design document, the style guide and the interfaces between the
parts, then ran four specialist agents in parallel, each in its own git worktree and owning one folder:
**graphics** (the pbkit renderer), **content** (every mesh and texture, generated by code), **audio** (synthesizer,
music, effects, the AC'97 and APU drivers) and **game** (flight model, AI, mission, HUD, menus). The lead merged their
branches, sorted out conflicts between them and decided what to work on next.

**A creative director.** A separate agent played a demanding game critic. It watched each hardware recording,
listened to its audio, graded the build against a creative brief and a detail checklist, and wrote a review with
timestamps and concrete fixes for each agent. Six rounds took the game from **5.5 to 8.5 out of 10**, where the
director called it done.

**Fast iteration in xemu.** The xemu rig boots the open-source [OXOS](https://github.com/kooscode/oxos) kernel
straight into a fresh build in about 10 seconds, with the game's debug log on the serial port, screenshots over QMP
and a virtual controller, so the agents could test without a human. That came to over **100 xemu boots** and hundreds
of screenshots.

**Hardware in the loop.** Then every build that mattered ran on a real Xbox, unattended. A Modxo modchip lets the PC
power the console on and off, netboot the OXOS kernel with an FTP app, install the build, launch it and read its
serial log, while a capture card records the console's video and audio. That came to **89 power cycles and installs**
and **32 recordings** (4.7 GB). The console caught what an emulator never would: frames drawn into the buffer being
shown, a sound bug that left some boots silent, a stack overflow, and frame-time spikes. The game reached a steady 60
fps on the real hardware, with sound on every boot.

<a href="https://github.com/kooscode/oxos"><img src="docs/images/oxos_boot.jpg" width="240" align="right"
    alt="The OXOS boot screen"></a>

$\color{#39FF14}\textbf{Made possible by OXOS.}$ None of this test loop would exist without
[OXOS](https://github.com/kooscode/oxos), the open-source Xbox kernel. The stock kernel throws away a game's debug
output. OXOS's serial kernel sends it, with its own log and a full register and stack dump on any crash, out of COM1 to
the PC, on the console and in xemu alike. Its netboot and FTP app put each build on the console with no one there, and
its open BIOS images boot xemu without an MCPX boot ROM. Every hardware bug above was tracked down from those serial
logs: they were the only view inside the game running on a real Xbox. Thank you, OXOS!

## Credits and license

RedBaboon is GPL-2.0 ([`LICENSE`](LICENSE)). Tested on the [OXOS](https://github.com/kooscode/oxos) kernel. The
remaster is built with [XODK](https://github.com/kooscode/xodk) (its OpenGL, SDL3, APU and runtime); the original was
built with [nxdk](https://github.com/XboxDev/nxdk) and [nxdk-sdl3](https://github.com/Ryzee119/nxdk-sdl3).

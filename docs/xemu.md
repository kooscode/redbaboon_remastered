# Running RedBaboon Remastered in xemu

`tools/xemu/run.py` boots [xemu](https://xemu.app) on the [OXOS](https://github.com/kooscode/oxos) serial kernel
straight into a build of the game, as a console with the HDTV AV pack and the 480p, 720p and 1080i modes turned on
in its EEPROM, so the game comes up at 720p. The build folder becomes an XISO in the DVD drive (made with XODK's
`extract-xiso`), OXOS starts its `default.xbe` at power-on, and the game's debug output goes to a serial log.

To just play the game in your own xemu, `make iso` and load `build/RedBaboon.iso` (Machine > Load Disc) instead; set
the AV pack to HDTV and the dashboard's HD modes on for 720p.

## What it needs

- xemu (`~/.local/bin/xemu` or on `PATH`) and the PC's X display: screenshots and recordings grab xemu's window by its
  X11 id with ffmpeg, at the window's size (1280 x 720 by default).
- OXOS: `../OXOS` beside this repository, or `OXOS_DIR` (the serial kernel `build/kernel/oxdk_serial/bios_256k.bin`,
  the xemu dashboard disk, and its tests' virtual gamepad, which needs write access to `/dev/uinput`).
- XODK's SDK (`XODK_SDK`, or `../XODK/build/sdk/xodk`) for `extract-xiso`.

## Use

```sh
make xemu                                                          # build, then a screenshot after 40 s
tools/xemu/run.py build/RedBaboon --steps "wait:30,shot:title,START,wait:2,shot:briefing"
tools/xemu/run.py build/RedBaboon --autoplay --steps "wait:25,record:30:flight"
tools/xemu/run.py build/RedBaboon --keep-open                      # leave xemu running after the steps
```

Steps, comma-separated, run in order: `wait:SECONDS`, `until:TEXT[:SECONDS]` (until the serial log has TEXT),
`shot[:NAME]` (OUT/NAME.png), `record:SECONDS[:NAME]` (OUT/NAME.mp4, video only), a button (`A B X Y BLACK WHITE BACK
START LS RS UP DOWN LEFT RIGHT LT RT`, `:N` times, `@SECONDS` held, `A+B` together) and `axis:LX:-32768` (sticks).
`--autoplay [SEED]` adds an `autoplay.txt` to the disc (the game flies itself; `fixed` is the default seed), `--sky
weather=storm --sky time=90` add a weather and a starting time of day to it (docs/design.md §9), `--widescreen` sets
the EEPROM's widescreen flag, `--out` picks the folder (default `build/xemu/run/`; the serial log is `serial.log`
there). xemu's "Use DSP" is on, as the game is meant to be heard (the APU's DSP effects: the reverb, the equalisers,
the radio, the compressor); `--no-dsp` turns it off, for diagnosis only: the game then plays every voice's direct
sound, dry.

The machine's xemu is shared with other work: run the rig under the shared lock,
`flock -w 1800 /tmp/xemu.lock tools/xemu/run.py ...`. Every wait in the script has a timeout and xemu
is stopped by its own process id.

## What xemu says about speed

xemu shows the frame rate the vsync allows (60 in nearly every run) and nothing about the GPU's real cost: it renders
the NV2A's work on the PC's GPU. It does not dither 16-bit colour either, so its screenshots band where a console's
picture does not. The frame readout (both triggers + right stick click) and the debug log's lines (`fps`, `draws`,
`triangles`, slow frames, `render: memory:`) are what to read on a console.

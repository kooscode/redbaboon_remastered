#!/usr/bin/env python3
"""Runs the game in xemu on the OXOS serial kernel, as a console with the HDTV AV pack (480p, 720p and 1080i on in
the EEPROM), and takes screenshots and recordings of xemu's window at the video mode's size, with a virtual
controller pressing buttons between them.

usage: run.py BIN_DIR [--out DIR] [--steps STEPS] [--autoplay [SEED]] [--sky KEY=VALUE] [--widescreen] [--scale N]
              [--size WxH] [--keep-open]

BIN_DIR holds default.xbe (build/RedBaboon). The disc xemu boots is made from it, with an autoplay.txt added when
--autoplay asks (the game then flies itself: "fixed" for the same mission every run; --sky weather=storm and
--sky time=90 add the weather and the starting time of day to it). STEPS, comma-separated, run in
order:
  wait:SECONDS              wait
  until:TEXT[:SECONDS]      wait until the serial log has a line with TEXT (at most SECONDS, default 180)
  shot[:NAME]               save OUT/NAME.png (default shot_N), the window's picture at its full size
  record:SECONDS[:NAME]     record the window to OUT/NAME.mp4 (default clip_N), video only
  BUTTON[:N][@SECONDS]      press a button N times (held SECONDS, default 0.12): A B X Y BLACK WHITE BACK START
                            LS RS UP DOWN LEFT RIGHT LT RT; buttons joined by + are pressed together
  axis:NAME:VALUE           set a stick axis: LX LY RX RY, -32768..32767 (0 centres it)
Default steps: wait:40,shot. The serial log (the game's debug output) goes to OUT/serial.log.

Where several xemus may start at once, run it under a shared lock: flock -w 1800 /tmp/xemu.lock tools/xemu/run.py ...
Every wait here has a timeout; xemu is stopped by its own process id at the end.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
OXOS = os.environ.get("OXOS_DIR") or os.path.normpath(os.path.join(ROOT, "..", "OXOS"))
XODK_SDK = os.environ.get("XODK_SDK") or os.path.normpath(os.path.join(ROOT, "..", "XODK", "build", "sdk", "xodk"))
KERNEL = os.path.join(OXOS, "build", "kernel", "oxdk_serial", "bios_256k.bin")
HDD = os.path.join(OXOS, "third_party", "xemu_dashboard", "xemu_dashboard.qcow2")
EEPROM_CACHE = os.path.join(ROOT, "build", "xemu", "eeprom_hd.bin")
XEMU = shutil.which("xemu") or os.path.expanduser("~/.local/bin/xemu")

sys.path.insert(0, os.path.join(OXOS, "tests"))
from controller_test import xemu_env  # noqa: E402
from virtual_gamepad import XEMU_PORT1_BINDING, VirtualPad  # noqa: E402

BUTTONS = {"A": ("A", 1), "B": ("B", 1), "X": ("X", 1), "Y": ("Y", 1), "BLACK": ("RB", 1), "WHITE": ("LB", 1),
           "BACK": ("BACK", 1), "START": ("START", 1), "LS": ("LS", 1), "RS": ("RS", 1), "UP": ("HATY", -1),
           "DOWN": ("HATY", 1), "LEFT": ("HATX", -1), "RIGHT": ("HATX", 1), "LT": ("LT", 255), "RT": ("RT", 255)}
AXES = {"LX", "LY", "RX", "RY"}
# EEPROM user settings: the video flags at 0x94 (widescreen 0x00010000, 720p 0x00020000, 1080i 0x00040000,
# 480p 0x00080000); the section 0x60-0xBF sums to 0xFFFFFFFF through its first dword.
VIDEO_FLAGS = 0x94
FLAG_WIDESCREEN = 0x00010000
FLAGS_HD = 0x00020000 | 0x00040000 | 0x00080000
SUBPROCESS_TIMEOUT = 60
WINDOW_TIMEOUT = 60


def config_text(eeprom, hdd, iso, size, scale, dsp):
    return ("[general]\nshow_welcome = false\nskip_boot_anim = true\n\n"
            f"[audio]\nuse_dsp = {'true' if dsp else 'false'}\n\n"
            "[display.ui]\naspect_ratio = 'auto'\n\n"
            f"[display.window]\nvsync = false\nstartup_size = '{size}'\n\n"
            f"[display.quality]\nsurface_scale = {scale}\n\n"
            "[sys]\nmem_limit = '64'\navpack = 'hdtv'\n\n"
            f"[sys.files]\nbootrom_path = ''\nflashrom_path = '{KERNEL}'\neeprom_path = '{eeprom}'\n"
            f"hdd_path = '{hdd}'\ndvd_path = '{iso}'\n" + XEMU_PORT1_BINDING)


def make_eeprom(work):
    """An EEPROM with the HD modes on, made once by a paused xemu (it writes a new one when the file is missing)."""
    if os.path.exists(EEPROM_CACHE):
        return
    os.makedirs(os.path.dirname(EEPROM_CACHE), exist_ok=True)
    eeprom = os.path.join(work, "new_eeprom.bin")
    cfg = os.path.join(work, "init.toml")
    with open(cfg, "w") as f:
        f.write(config_text(eeprom, HDD, "", "1280x720", 1, False))
    p = subprocess.Popen([XEMU, "-config_path", cfg, "-S"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(200):
            if os.path.exists(eeprom) and os.path.getsize(eeprom) == 256:
                break
            time.sleep(0.1)
    finally:
        p.terminate()
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            p.kill()
    if not os.path.exists(eeprom):
        sys.exit("xemu wrote no EEPROM")
    shutil.copyfile(eeprom, EEPROM_CACHE)


def set_video_flags(path, bits):
    data = bytearray(open(path, "rb").read())
    flags, = struct.unpack_from("<I", data, VIDEO_FLAGS)
    struct.pack_into("<I", data, VIDEO_FLAGS, flags | bits)
    struct.pack_into("<I", data, 0x60, 0)
    total = 0
    for i in range(0x60, 0xC0, 4):
        total += struct.unpack_from("<I", data, i)[0]
        total = (total & 0xFFFFFFFF) + (total >> 32)
    struct.pack_into("<I", data, 0x60, ~total & 0xFFFFFFFF)
    open(path, "wb").write(data)


def make_disc(bin_dir, work, autoplay, sky):
    disc = os.path.join(work, "disc")
    shutil.copytree(bin_dir, disc)
    if autoplay is not None:
        with open(os.path.join(disc, "autoplay.txt"), "w") as f:
            f.write(f"seed={autoplay}\n" if autoplay else "")
            for setting in sky:
                f.write(setting + "\n")
    iso = os.path.join(work, "game.iso")
    subprocess.run([os.path.join(XODK_SDK, "bin", "extract-xiso"), "-c", disc, iso], check=True,
                   stdout=subprocess.DEVNULL, timeout=SUBPROCESS_TIMEOUT)
    return iso


def is_started_by(pid, ancestor):
    for _ in range(16):
        if pid == ancestor:
            return True
        try:
            with open(f"/proc/{pid}/stat") as f:
                pid = int(f.read().rsplit(")", 1)[1].split()[1])
        except (OSError, ValueError, IndexError):
            return False
    return False


def find_window(xemu_pid):
    """The X11 id and size of the main window of the xemu we started, or None."""
    tree = subprocess.run(["xwininfo", "-root", "-tree"], capture_output=True, text=True,
                          timeout=SUBPROCESS_TIMEOUT).stdout
    for line in tree.splitlines():
        if '"xemu |' in line and '("xemu"' in line:
            window = line.split()[0]
            owner = subprocess.run(["xprop", "-id", window, "_NET_WM_PID"], capture_output=True, text=True,
                                   timeout=SUBPROCESS_TIMEOUT).stdout
            if "=" in owner and is_started_by(int(owner.split("=")[1]), xemu_pid):
                return window
    return None


def wait_window(xemu):
    deadline = time.time() + WINDOW_TIMEOUT
    while time.time() < deadline:
        window = find_window(xemu.pid)
        if window:
            return window
        if xemu.poll() is not None:
            break
        time.sleep(0.5)
    sys.exit("xemu has no window")


def grab(window, out, seconds=None):
    command = ["ffmpeg", "-loglevel", "error", "-y", "-f", "x11grab", "-window_id", window]
    if seconds:
        command += ["-framerate", "30", "-i", os.environ["DISPLAY"], "-t", str(seconds), "-c:v", "libx264",
                    "-pix_fmt", "yuv420p", "-crf", "20", out]
    else:
        command += ["-i", os.environ["DISPLAY"], "-frames:v", "1", out]
    subprocess.run(command, check=True, timeout=(seconds or 0) + SUBPROCESS_TIMEOUT)


def wait_serial(serial, text, seconds):
    """Waits until the serial log holds text (the game's debug output), at most seconds."""
    deadline = time.time() + seconds
    while time.time() < deadline:
        try:
            with open(serial, "rb") as f:
                if text.encode() in f.read():
                    return
        except OSError:
            pass
        time.sleep(0.25)
    sys.exit(f"no {text!r} in the serial log within {seconds:g} s")


def run_steps(steps, xemu, pad, out, serial):
    window = None
    shots = 0
    clips = 0
    for item in filter(None, (part.strip() for part in steps.split(","))):
        item, _, hold = item.partition("@")
        parts = item.split(":")
        name = parts[0]
        if name == "wait":
            time.sleep(float(parts[1]))
        elif name == "until":
            wait_serial(serial, parts[1], float(parts[2]) if len(parts) > 2 else 180.0)
        elif name in ("shot", "record"):
            window = window or wait_window(xemu)
            if name == "shot":
                shots += 1
                path = os.path.join(out, (parts[1] if len(parts) > 1 else f"shot_{shots}") + ".png")
                grab(window, path)
            else:
                clips += 1
                path = os.path.join(out, (parts[2] if len(parts) > 2 else f"clip_{clips}") + ".mp4")
                grab(window, path, float(parts[1]))
            print(path, flush=True)
        elif name == "axis" and parts[1] in AXES:
            pad.set(parts[1], int(parts[2]))
        elif all(button in BUTTONS for button in name.upper().split("+")):
            buttons = name.upper().split("+")
            for _ in range(int(parts[1]) if len(parts) > 1 else 1):
                for button in buttons:
                    pad.set(*BUTTONS[button])
                time.sleep(float(hold) if hold else 0.12)
                for button in buttons:
                    pad.set(BUTTONS[button][0], 0)
                time.sleep(0.25)
        else:
            sys.exit(f"unknown step {item!r}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("bin_dir")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "xemu", "run"))
    ap.add_argument("--steps", default="wait:40,shot")
    ap.add_argument("--autoplay", nargs="?", const="fixed", help="add autoplay.txt (seed: fixed, 0x..., or '')")
    ap.add_argument("--sky", action="append", default=[], metavar="KEY=VALUE",
                    help="with --autoplay: weather=NAME, time=PERCENT or another line (terrainviews=1) for "
                         "autoplay.txt (repeatable)")
    ap.add_argument("--widescreen", action="store_true", help="the EEPROM's widescreen flag (16:9 at 480p)")
    ap.add_argument("--scale", type=int, default=1, help="xemu's render scale (1 = the console's resolution)")
    ap.add_argument("--size", default="1280x720", help="xemu's window size")
    ap.add_argument("--no-dsp", dest="dsp", action="store_false",
                    help="xemu's 'Use DSP' off (diagnosis only): the APU's DSP effects are not heard")
    ap.add_argument("--keep-open", action="store_true", help="leave xemu running after the steps, until closed")
    a = ap.parse_args()
    if not os.environ.get("DISPLAY"):
        sys.exit("needs the PC's X display ($DISPLAY): xemu's window is what is grabbed")
    if not os.path.isfile(os.path.join(a.bin_dir, "default.xbe")):
        sys.exit(f"{a.bin_dir}: no default.xbe")
    os.makedirs(a.out, exist_ok=True)
    work = tempfile.mkdtemp(prefix="redbaboon-xemu-")
    xemu = None
    pad = None
    try:
        make_eeprom(work)
        eeprom = os.path.join(work, "eeprom.bin")
        shutil.copyfile(EEPROM_CACHE, eeprom)
        set_video_flags(eeprom, FLAGS_HD | (FLAG_WIDESCREEN if a.widescreen else 0))
        hdd = os.path.join(work, "hdd.qcow2")
        shutil.copyfile(HDD, hdd)
        iso = make_disc(a.bin_dir, work, a.autoplay, a.sky)
        cfg = os.path.join(work, "xemu.toml")
        with open(cfg, "w") as f:
            f.write(config_text(eeprom, hdd, iso, a.size, a.scale, a.dsp))
        pad = VirtualPad()  # before xemu starts, so xemu binds it to controller port 1
        serial = os.path.join(a.out, "serial.log")
        if os.path.exists(serial):
            os.remove(serial)  # an older run's log would satisfy an until: step at once
        env = xemu_env(window=True)  # the shots grab its window
        xemu = subprocess.Popen([XEMU, "-config_path", cfg, "-device", "lpc47m157", "-serial", f"file:{serial}"],
                                stdout=open(os.path.join(a.out, "xemu.log"), "w"), stderr=subprocess.STDOUT, env=env)
        run_steps(a.steps, xemu, pad, a.out, serial)
        if a.keep_open:
            xemu.wait()
    finally:
        if xemu is not None and xemu.poll() is None:
            xemu.terminate()
            try:
                xemu.wait(10)
            except subprocess.TimeoutExpired:
                xemu.kill()
        if pad is not None:
            pad.close()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()

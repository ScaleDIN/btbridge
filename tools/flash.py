#!/usr/bin/env python3
"""Button-free flashing for the BTBridge dongle (ESP32-S3, T-Dongle-S3 clone).

    python tools/flash.py            # flash firmware/build output (default)
    python tools/flash.py dl         # put the device into ROM download mode and leave it there
    python tools/flash.py reset      # leave ROM download mode -> boot the app
    python tools/flash.py monitor    # print the app's CDC console (Ctrl-C to quit)
    python tools/flash.py restore    # write backup/factory_full_16MB.bin back (original firmware)
    python tools/flash.py ota [dir]  # 1.2.0+: update over the console while it keeps working (no flash mode;
                                     # same protocol as the browser console, firmware/main/ota.c)

Only one Espressif board may be plugged in: any ESP32-S3 running its own firmware shows up as 303A:1001 too, so the
tool refuses when it sees more than one (see one_board).

How it works: the app exposes a TinyUSB CDC port (VID 303A, PID != 1001). Opening it at
1200 baud makes the app set a flag in RTC memory and reboot; the custom bootloader then hands
the USB PHY back to USB-Serial-JTAG and enters ROM download mode (VID 303A PID 1001).
If the app crash-loops, the bootloader goes there by itself after 3 unconfirmed boots.

Board quirks (learned the hard way):
  * An RTS reset over USB-Serial-JTAG always re-enters download mode on this board, so we leave
    download mode with esptool's "watchdog-reset" instead.
  * We connect esptool in-process the instant the ROM port appears; esptool then disables the
    RTC/super watchdogs, which keeps download mode alive for as long as we need it.
"""
import sys, time
from pathlib import Path
import serial
from serial.tools import list_ports
import esptool
from esptool.cmds import detect_chip

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "firmware" / "build"
if len(sys.argv) > 2:          # optional: flash.py flash <build dir>
    BUILD = Path(sys.argv[2]).resolve()
ESPRESSIF_VID, ROM_PID = 0x303A, 0x1001


def ports():
    rom = app = None
    for p in list_ports.comports():
        if p.vid == ESPRESSIF_VID:
            if p.pid == ROM_PID:
                rom = p.device
            else:
                app = p.device
    return rom, app


def touch(port):
    """Open at 1200 baud without wiggling DTR/RTS."""
    s = serial.Serial()
    s.port, s.baudrate, s.dtr, s.rts = port, 1200, False, False
    s.open()
    time.sleep(0.05)
    s.close()


def try_connect(port, window=3.0):
    """Keep trying to sync with the ROM on `port` for `window` seconds."""
    t0 = time.time()
    while time.time() - t0 < window:
        try:
            return detect_chip(port, 115200, "no-reset", connect_attempts=1)
        except Exception:
            time.sleep(0.02)
    return None


def one_board():
    """Refuse when more than one Espressif USB device is plugged in. Any ESP32-S3 running its own firmware over
    its built-in USB port shows up as 303A:1001, the same as this dongle in ROM download mode, so with two boards
    connected the flash could land on the wrong one (seen 2026-12-06: another project's board was picked first)."""
    found = [p for p in list_ports.comports() if p.vid == ESPRESSIF_VID]
    if len(found) > 1:
        lines = "\n".join(f"  {p.device}  303A:{p.pid:04X}  {p.description}" for p in found)
        sys.exit("more than one Espressif USB device is connected; unplug all but the BTBridge dongle and try "
                 "again (the tool can't tell which one it is):\n" + lines)


def connect_rom(timeout=60):
    """Return a connected esptool object for the chip in ROM download mode."""
    one_board()
    t0 = time.time()
    touched_at = 0.0
    while time.time() - t0 < timeout:
        rom, app = ports()
        if rom:
            esp = try_connect(rom)
            if esp:
                print(f"connected to ROM on {rom}")
                return esp
        elif app and time.time() - touched_at > 20:
            print(f"app on {app}: sending 1200-baud touch")
            try:
                touch(app)
                touched_at = time.time()
            except serial.SerialException as e:
                if time.time() - touched_at > 20:
                    print("  touch failed (port busy? close any serial monitor), retrying:", e)
                touched_at = time.time() - 19   # retry in ~1 s, print at most every 20 s
        time.sleep(0.02)
    sys.exit("device not found in app or ROM download mode. Is it plugged in? "
             "Last resort: hold the button while plugging it in.")


def wait_app(timeout=20):
    t0 = time.time()
    while time.time() - t0 < timeout:
        _, app = ports()
        if app:
            return app
        time.sleep(0.2)
    return None


def run_esptool(esp, *args):
    argv = ["--chip", "esp32s3", "--before", "no-reset", *args]
    print("> esptool", " ".join(argv))
    try:
        esptool.main(argv, esp=esp)
    except serial.SerialException:
        if "watchdog-reset" not in args:
            raise
        # the USB port vanishes mid-close when the chip reboots; that's expected



def flash_args():
    toks = (BUILD / "flash_args").read_text().split()
    return [t.replace("_", "-") if t.startswith("--") else t for t in toks]


def cmd_flash():
    if not (BUILD / "flash_args").exists():
        sys.exit("no build found: run  powershell -File tools\\idf.ps1 build  first")
    import os
    os.chdir(BUILD)
    esp = connect_rom()
    run_esptool(esp, "--after", "watchdog-reset", "write-flash", *flash_args())
    app = wait_app()
    print(f"app is up on {app}" if app else
          "app CDC port did not appear yet (if it crash-loops, it drops into download mode after 3 boots)")


def cmd_restore():
    img = ROOT / "backup" / "factory_full_16MB.bin"
    esp = connect_rom()
    run_esptool(esp, "--after", "watchdog-reset", "write-flash", "0", str(img))
    print("Original firmware restored.")


def cmd_monitor():
    print("waiting for app console... (Ctrl-C to quit)")
    while True:
        app = wait_app(3600)
        if not app:
            continue
        try:
            with serial.Serial(app, 115200, timeout=0.2) as s:
                print(f"--- {app} ---")
                while True:
                    d = s.read(256)
                    if d:
                        sys.stdout.write(d.decode(errors="replace"))
                        sys.stdout.flush()
        except serial.SerialException:
            print("\n--- port went away ---")
            time.sleep(0.5)


def cmd_ota():
    """Send BUILD/btbridge.bin over the app console into the spare app slot (firmware/main/ota.c)."""
    import base64, hashlib, re
    img = (BUILD / "btbridge.bin").read_bytes()
    _, app = ports()
    if not app:
        sys.exit("no BTBridge console port found (is it running the app, 1.2.0 or later?)")
    with serial.Serial(app, 115200, timeout=0.1) as s:
        buf = b""

        def reply(timeout=20.0):
            nonlocal buf
            t0 = time.time()
            while time.time() - t0 < timeout:
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    line = line.decode(errors="replace").strip()
                    if line.startswith("OTA "):
                        return line
                    if line:
                        print(f"\r  dongle: {line}")     # e.g. a Bluetooth event during the transfer
                buf += s.read(512)
            sys.exit("no answer from the dongle")

        def send(text):
            s.write(text.encode() + b"\r\n")

        s.reset_input_buffer()
        send(f"ota begin {len(img)} {hashlib.sha256(img).hexdigest()}")
        r = reply()
        if not r.startswith("OTA ready"):
            sys.exit(r)
        chunk = min(int(r.split()[2]), 1536)
        t0, off, inflight, window = time.time(), 0, 0, 4
        while off < len(img) or inflight:
            while off < len(img) and inflight < window:
                send(f"ota data {off} {base64.b64encode(img[off:off + chunk]).decode()}")
                off += min(chunk, len(img) - off)
                inflight += 1
            r = reply()
            inflight -= 1
            m = re.match(r"OTA ok (\d+)", r)
            if not m:
                send("ota abort")
                sys.exit(r)
            print(f"\r{int(m.group(1)) * 100 // len(img)}%", end="", flush=True)
        dt = time.time() - t0
        print(f"\r{len(img) // 1024} KB in {dt:.1f} s ({len(img) / 1024 / dt:.0f} KB/s)")
        send("ota end")
        r = reply(60)
        print(r)
        if not r.startswith("OTA done"):
            sys.exit(1)
    time.sleep(2)
    app = wait_app()
    print(f"app is up on {app}" if app else "app port did not come back yet")


def main():
    cmd =sys.argv[1] if len(sys.argv) > 1 else "flash"
    if cmd == "flash":
        cmd_flash()
    elif cmd == "dl":
        esp = connect_rom()
        run_esptool(esp, "--after", "no-reset", "chip-id")
        print("staying in ROM download mode (watchdogs disabled). `flash.py reset` to leave.")
    elif cmd == "reset":
        esp = connect_rom()
        run_esptool(esp, "--after", "watchdog-reset", "chip-id")
        print("app on", wait_app())
    elif cmd == "monitor":
        try:
            cmd_monitor()
        except KeyboardInterrupt:
            pass
    elif cmd == "restore":
        cmd_restore()
    elif cmd == "ota":
        cmd_ota()
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()

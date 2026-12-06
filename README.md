# BTBridge

**Use Bluetooth keyboards and mice anywhere a USB one works, including the BIOS.**

BTBridge is firmware for ESP32-S3 boards, made for a small USB dongle with a screen. You pair your Bluetooth LE keyboard and
mouse with the dongle; the computer only sees an ordinary wired USB keyboard and mouse. That means they work
in BIOS/UEFI setup, boot menus and on machines where you can't (or don't want to) pair Bluetooth, with no
drivers or software on the computer.

<p align="center">
  <img src="docs/img/home.png" width="240" alt="Home screen: paired devices and their state">
  <img src="docs/img/passkey.png" width="240" alt="Pairing code screen with its 30-second bar">
</p>

- Keyboard and mouse at the same time (up to 3 devices connected, 8 remembered), input merged into one
  keyboard and one mouse
- Works in BIOS/UEFI setup (USB boot protocol), checked on two different PCs
- About 2 ms added delay; devices reconnect in under a second when they wake up
- Media keys (volume, play/pause, …) and the Caps Lock light on the keyboard work
- Everything is done with the dongle's single button: pairing, forgetting devices, flipping the screen,
  firmware updates. Or from the [browser console](https://scaledin.github.io/btbridge/console.html), with the
  dongle out of sight: pair, see and forget devices, update.
- Battery level of each device on the screen, with a warning when one runs low

**[Install it from your browser →](https://scaledin.github.io/btbridge/)** (Chrome or Edge)

## What you need

- **Best: the dongle with a screen.** An ESP32-S3 dongle with a 0.96" LCD sold as **"Pocket-Dongle-S3-0.96"**,
  often listed as "T-Dongle-S3" or "ESP32-S3 dongle 0.96 inch LCD". It has a USB-A plug, a 80x160 colour
  screen and one button. The screen shows pairing codes, the paired devices and the menus.
- **Or the genuine LilyGO T-Dongle-S3** (LilyGO name on it): the same screen and menus, but its screen is wired
  differently, so install the **LilyGO T-Dongle-S3** firmware. Not sure which one you have? With the wrong
  firmware the screen just stays dark; put it in flash mode again and install the other.
- **Or any other ESP32-S3 board** with 4 MB of flash or more and a native USB port: dev boards like the
  ESP32-S3-DevKitC (use the port marked **USB**, not UART), Seeed XIAO ESP32S3 and
  similar. Install the **generic** firmware. Without a screen, keyboards pair without a code, and holding the
  button for 5 s forgets all devices; the [console](#getting-diagnostic-information) shows what's happening.
  The generic firmware has so far only run on the dongle itself (where it paired a keyboard that otherwise
  asks for a code, without one); reports from other boards are welcome. Boards with only a UART/serial-chip
  port won't work (the keyboard needs the ESP32-S3's own USB).
- Other ESP32 chips can't do this: the S2 has no Bluetooth, the C3/C6 can't be a USB keyboard and the
  original ESP32 has no USB.
- **Bluetooth LE devices.** The ESP32-S3 only speaks Bluetooth Low Energy. Most current keyboards and mice
  are LE, but some older or cheaper ones are "Bluetooth Classic" only and will never show up. If a device
  says Bluetooth 4.0 or later and works with an iPad, it's almost certainly LE.

## Installing

### First install, from the browser (easiest)

1. Hold the button while you plug the dongle in, then let go. That's the chip's flash mode; the screen stays
   dark. (On a dev board, hold BOOT while plugging in, or hold BOOT and press RESET.)
2. Open **https://scaledin.github.io/btbridge/** in Chrome or Edge, click **Install** for your board and
   pick the port called *USB JTAG/serial debug unit*.
3. When it's done, close that window and click **Restart the board** (or unplug the dongle and plug it back
   in).

### Updating

Plug the dongle in normally, open the
**[BTBridge console](https://scaledin.github.io/btbridge/console.html)** in Chrome or Edge, click **Connect**
(pick the *BTBridge console* port), then **Update**. The page shows the version you have and the newest one and
picks the right build for your board.

From firmware 1.2.0 on, that's all: the page sends the update while the dongle keeps working (your keyboard and
mouse too), and the dongle restarts into the new version by itself. If the new version doesn't start properly,
the dongle goes back to the old one.

**Updating from 1.1.x (once):** older firmware can't update itself, so the page puts the dongle in flash mode
(no button). From then until the update is done, **keyboards and mice connected through the dongle don't work**,
and the next two steps need a click: have another mouse or keyboard ready (a laptop's own works; the windows also
work with Tab, the arrow keys and Enter). Then:

1. Click **Install** and pick the port called *USB JTAG/serial debug unit*. If it offers "Erase device", leave
   it unticked.
2. When it's done, close that window and click **Restart the dongle**. The console page reconnects and shows the
   new version. (If the restart doesn't work, unplug the dongle and plug it back in.)

Your paired devices and settings are kept. Without the console page: tap the button 3 times, hold it for 1.5 s
on the "Flash mode?" screen, then continue on the installer page from step 2 of the first install.

### From the command line

With Python 3: download the image from the
[latest release](https://github.com/ScaleDIN/btbridge/releases/latest) (`btbridge-v<version>.bin` for the
Pocket-Dongle, `btbridge-tdongle-v<version>.bin` for the LilyGO T-Dongle-S3, `btbridge-generic-v<version>.bin`
for other boards), put the board in flash mode (above), then:

```
python -m pip install esptool
python -m esptool --chip esp32s3 --after watchdog-reset write-flash 0 btbridge-v1.2.0.bin
```

This writes the complete image, so it also clears paired devices and settings. The dongle restarts into
BTBridge by itself.

### From source

See [DEVELOPMENT.md](DEVELOPMENT.md#building-from-source). Once BTBridge runs, `python tools/flash.py`
reflashes it over USB without touching the button.

## Using it

### Pairing

1. Put your keyboard or mouse into pairing mode (usually a long press on a Bluetooth or connect key).
2. Tap the dongle's button once. It searches for 60 s and connects to the nearest device in pairing mode.
3. If a 6-digit code appears, **type it on the keyboard and press Enter within 30 seconds**. The bar under the
   code shows the time left; Bluetooth doesn't allow more. (The generic build has no screen and pairs
   without a code.)

**Dongle out of sight, or no screen?** Pair from the
[browser console](https://scaledin.github.io/btbridge/console.html) instead (Chrome or Edge): click
**Connect**, then **Pair a new device**. Progress, the pairing code in big digits with its 30 s countdown, and
the result show on the page. The same page lists the paired devices (connected or asleep, battery) with a
**Forget** button for each, and **Forget all**. On a board without a screen, **Pair with code** is for a keyboard that refuses to pair
without one: that attempt asks the keyboard for a code, and the page shows it.

<p align="center">
  <img src="docs/img/paired.png" width="240" alt="Paired screen">
</p>

Paired devices reconnect by themselves whenever they're switched on or wake up.

### The button

| Press | Does |
|---|---|
| **1×** | Pair a new device (again = cancel) |
| **2×** | Flip the screen upside down (remembered) |
| **3×** | "Flash mode?": hold 1.5 s to enter flash mode for an update; a tap cancels |
| **Hold 1.5 s** | "Forget device" menu |
| **Hold 5 s** | Generic build (no screen): forget every paired device |

In the **Forget device** menu, tap to move to the next entry and hold 1.5 s to forget the highlighted device,
forget all of them, or go back. It closes by itself after 15 s.

<p align="center">
  <img src="docs/img/forget.png" width="240" alt="Forget device menu">
  <img src="docs/img/flashmode.png" width="240" alt="Flash mode confirmation">
</p>

Before giving the dongle to someone else: hold the button, tap to "Forget all", hold (or **Forget all** in
the browser console).

### The screen

One line per paired device: the connected ones with a battery level and a dot that flickers while it sends
input, the others as "asleep" (press a key or move the mouse to wake them). The badge at the top right shows
the computer's state: **PC** (normal), **BIOS** (the computer asked for the simple boot protocol), sleep, or
no USB. **CAPS** appears while Caps Lock is on.

## Troubleshooting

| Problem | Try |
|---|---|
| The code screen ran out before I finished | Tap the button and pair again; type the 6 digits and Enter within 30 s. |
| "No device found" | Make sure the device is in pairing mode and is Bluetooth LE (see above). Keep it close. |
| The first key after the keyboard wakes up is lost | Normal for Bluetooth keyboards: the waking key only wakes it. At a boot screen, tap a key first, then press Del/F2. |
| A device you reset shows up twice | Some devices get a new address when re-paired. Forget the old "asleep" entry. |
| Screen stays dark after an update | Unplug the dongle and plug it back in. |
| Something went badly wrong | Hold the button while plugging in and install again from the browser. A firmware that keeps crashing also drops into flash mode by itself after three tries. |

### Getting diagnostic information

BTBridge has a text console on its USB connection (a second, serial "port" next to the keyboard and mouse).

- **In the browser:** open the [BTBridge console](https://scaledin.github.io/btbridge/console.html) in Chrome
  or Edge, click **Connect**, pick the BTBridge port, then **Get diagnostics** and **Copy**.
- **With any serial terminal** (PuTTY, screen, Arduino's Serial Monitor, `python -m serial.tools.miniterm`):
  open the BTBridge port at 115200 baud and type `diag`. Don't use 1200 baud: that is the signal that
  restarts BTBridge into flash mode.
- **From a checkout of this repository:** `python tools/flash.py monitor`, then type `diag`.

`diag` prints the firmware version and board, the chip, how the computer is using USB (normal or BIOS mode),
the paired and connected devices with battery and connection timing, and the measured delay. Paste it into an
[issue](https://github.com/ScaleDIN/btbridge/issues) together with what you did and what happened. It
includes the Bluetooth addresses of your paired devices; remove them if you prefer.

More commands for digging deeper: `bt` (devices), `scan` (which Bluetooth LE devices are nearby: is yours
visible at all?), `btlog 1` (every report a device sends, for keys that come out wrong; `btlog 0` stops it),
`usblog` (what the computer did on USB), `crash` (why the dongle last restarted by itself, if it did). When a device connects, the console prints its *report map*, the
description of what its keys send; include it when one device misbehaves.

## Limits

- Bluetooth LE only (no Bluetooth Classic devices).
- Up to 3 devices connected at the same time and 8 remembered. Pairing a 9th forgets the one used least recently.
- More than 6 keys held at once count as too many (a USB boot keyboard limit, the same as many wired ones).
- Power, sleep and wake keys are forwarded but haven't been tried with a real keyboard yet.

## More

- [DEVELOPMENT.md](DEVELOPMENT.md): how it works, measurements, the USB console, building, and the rules that
  keep the dongle flashable without the button
- Bug reports and device reports (worked / didn't, which board) are welcome as
  [issues](https://github.com/ScaleDIN/btbridge/issues); add the [diagnostics](#getting-diagnostic-information).

## License

[MIT](LICENSE). The screen uses the [Inter](https://rsms.me/inter/) font (SIL Open Font License) and
[Tabler Icons](https://tabler.io/icons) (MIT); see
[firmware/components/board/fonts](firmware/components/board/fonts/README.md). Built on Espressif's ESP-IDF
(Apache 2.0).

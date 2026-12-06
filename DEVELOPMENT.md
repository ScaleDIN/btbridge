# BTBridge development notes

The development log: how each stage was built and verified, measurements, the rules that keep the dongle
flashable without the button, and the gotchas found on the way. For installing and using BTBridge, see the
[README](README.md).

## Building from source

Needs ESP-IDF 5.5 and Python 3 with esptool (5.x) and pyserial (Pillow too for `tools/lcdshot.py` and
`tools/gen_gfx.py`).

```
idf.py -C firmware build             # any ESP-IDF 5.5 setup
python tools/flash.py                # flash: no button needed once BTBridge runs (see Stage 0)
python tools/flash.py monitor        # the USB console
```

On Windows with a PlatformIO-installed ESP-IDF, `tools\idf.ps1` sets up the environment (see "Everyday commands").
For the very first flash, put the dongle in flash mode by holding the button while plugging it in.

**Three variants**, one source:
- **Pocket-Dongle-S3-0.96** (default): `idf.py -C firmware build` → `firmware/build`. 16 MB layout
  (`partitions.csv`), LCD on the pins in `board.h`.
- **Generic ESP32-S3, no screen**: `CONFIG_BTBRIDGE_HEADLESS` (`firmware/main/Kconfig.projbuild`), set by
  `firmware/sdkconfig.generic`: 4 MB layout (`partitions_generic.csv`, same NVS offset so switching keeps the
  bonds), no PSRAM, LCD pins left alone (screens are still drawn into RAM, so `shot` works), pairing with
  IO capability NoInputNoOutput (Just Works), hold 5 s = forget all instead of the on-screen menu.
  ```
  idf.py -C firmware -B firmware/build_generic -D SDKCONFIG=build_generic/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.generic" build
  python tools/flash.py flash firmware/build_generic
  ```
  Tried on the Pocket-Dongle (2026-11-28): boots, USB and bonds fine, reconnects, button-free reflash back to the
  dongle build works. **Just Works with a code keyboard verified 2026-11-28:** a Microsoft Designer Keyboard (which
  asks for a passkey with the dongle build) paired without a code (`BT secured ... auth mode 0x1` = bonded, no MITM)
  and typed fine; the bond keeps working after switching back to the dongle build. It dropped once ~6 s after the
  first pairing (reason 0x08, supervision timeout) and came back under a new address (Microsoft keyboards change
  address when paired again); the stale entry had to be forgotten. Not yet tried on another board, or the
  crash-loop test. Console `bt` lists bonded devices with their names (from NVS), so `unpair <addr>` can pick the
  right one without a screen.
- **Genuine LilyGO T-Dongle-S3**: `CONFIG_BTBRIDGE_TDONGLE`, set by `firmware/sdkconfig.tdongle`. Same 16 MB layout,
  screen and UI as the default build, on LilyGO's pins (LCD SCLK 5, MOSI 3, CS 4, DC 2, RST 1; backlight GPIO38,
  on when LOW; APA102 LED on 40/39, kept dark), no PSRAM. `diag` says "LilyGO T-Dongle-S3 build".
  ```
  idf.py -C firmware -B firmware/build_tdongle -D SDKCONFIG=build_tdongle/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.tdongle" build
  python tools/flash.py flash firmware/build_tdongle
  ```
  First run 2026-12-03 on a genuine T-Dongle-S3 (factory image in `backup/tdongle/`, read in 64 KB blocks with
  smaller retries: whole reads drop out at ~0x5F000): boots healthy, USB up, 1200-baud flash mode and watchdog
  restart work, the screen looks right by eye with the Pocket-Dongle's panel settings (orientation, offset,
  colours); a keyboard and a mouse paired and work. Not yet: the crash test. In the installer (`manifest-tdongle.json`,
  `docs/firmware/tdongle/`) and `release.py` (`dist/btbridge-tdongle-v<ver>.bin`) since 2026-12-03, at 1.1.3. A
  Pocket-Dongle build on a T-Dongle (or the reverse) runs but leaves the screen dark.

Releases: bump `PROJECT_VER` in `firmware/CMakeLists.txt`, build all three variants, then `python tools/release.py`. It
writes the browser installer's files (`docs/manifest*.json`, `docs/firmware/<variant>/`) and one full image per
variant in `dist/` for the GitHub release, and prints the `gh release create` line.

**Browser tools (docs/):** `index.html` = ESP Web Tools installer (first install, from the ROM port).
`console.html` = Web Serial console that also pairs, lists/forgets devices and updates.
**Update from 1.2.0 on (no flash mode):** two app slots (`partitions*.csv`: otadata 0x10000, ota_0 0x20000, ota_1
after it; NVS/PHY unchanged). The page downloads `firmware/<variant>/btbridge.bin`, sends `ota begin <size>
<sha256>`, then `ota data <offset> <base64>` lines (1536 bytes each, 4 in flight, each answered `OTA ok <total>`),
then `ota end` (`firmware/main/ota.c`). The dongle writes the spare slot while USB HID and Bluetooth keep running
(erasing one 4 KB sector at a time), checks the hash, the image and its project name, switches the boot slot and
restarts: keyboards and mice are gone only for that restart. Rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`):
the new image starts once in "pending verify" and keeps itself only when rescue confirms health (8 s); a crash or
replug before then and the bootloader starts the old slot (diag `ota: ... last update in ota_1 was undone`; the
page reports it). The console reads lines up to 2 KB (`console_getline`), assembled across USB packets.
**Why the first update to 1.2.0 still needs flash mode:** 1.1.x has one app slot and no update code, and a
partition table can only change from flash mode. The page tells 1.1.x apart by the missing `ota: running` diag
line, warns that keyboards and mice on the dongle go silent, and uses the old flow below. The installer writes
`ota_data_initial.bin` too, so an install always starts slot 0 even after a console update ran slot 1.
**Update before 1.2.0 (flash mode):** the page closes
the console and reopens the same port at 1200 baud (the flash-mode trigger, as `tools/flash.py`), then shows an
ESP Web Tools Install button for the running variant. ESP Web Tools' RTS reset afterwards lands in ROM download
mode again on this chip, so `docs/restart.js` ("Restart the dongle/board", also on `index.html`) does esptool's
`--after watchdog-reset` itself over the already-permitted ROM port: SLIP SYNC, then WRITE_REG to
RTC_CNTL_WDTWPROTECT/WDTCONFIG1/WDTCONFIG0 (0x600080B0/9C/98); the chip resets on the last write and the port
vanishes. The console then reopens the app port by itself (`navigator.serial` "connect" event; the ROM port, PID
0x1001, is ignored). The page depends on console text,
so keep this wording (or update the page):
- `diag` fenced by `=== BTBridge diagnostics ===` / `=== end ===`, with `firmware <ver> (<board name>)` (variant:
  "generic", then "LilyGO" (T-Dongle), then "Dongle" in the name) and the `  bonded: <addr> "<name>" keyboard mouse (connected)` and
  `  connected: "<name>" ... battery <n>%` lines from `bt_print_status`, and (1.2.0) `ota: running <slot>, spare
  <slot>` (update without flash mode) / `, last update in <slot> was undone`. The page sends `diag` itself and hides
  those blocks from its log. Update answers: `OTA ready|ok|done|error|aborted ...` (ota.c).
- Pairing panel: `BT pairing for`, `BT connecting`, `BT PASSKEY`, `BT connected`, `BT pairing FAILED`,
  `BT connect failed`, `BT pairing timed out`, `BT pairing cancelled` (1.1.2; printed for `pair stop` and the
  button). `BT connected|disconnected|removed|forgot` refresh the device list. `pair code` (`bt_pair_code`) makes one pairing attempt
announce a display (`ESP_IO_CAP_OUT`) so a keyboard gets a code even in the headless build; the bt task restores
the default IO capability once the attempt is over.

**Diagnostics:** console `diag` prints version/variant, chip and real flash size, uptime, reset reason, USB state +
`usblog`, the last crash, Bluetooth status and latency in one block. **Crashes:** panic output goes to UART0,
which isn't wired on the dongle, so `firmware/main/crashlog.c` wraps `esp_panic_handler` and keeps the reason,
task and backtrace in RTC memory across the panic reset; console `crash` prints it (decode with
`xtensa-esp32s3-elf-addr2line -pfiaC -e firmware/build/btbridge.elf <addresses>`). It survives panic resets,
not a power-off or a trip through flash mode. `docs/console.html` is a Web Serial console (Chrome/Edge) with
a "Get diagnostics" button; it opens the port at 115200 (never 1200, which means "flash mode").

## Status

**Stage 2 — BLE keyboard/mouse host (mouse verified 2026-11-18, keyboard + media keys 2026-11-19).**
Bluedroid + ESP-IDF `esp_hidh` (HID-over-GATT central).
**Verified with an "M87 BT2" BLE keyboard** (VID 245a PID 8276; combo map: boot-like keyboard ID 1 + LED
output, NKRO bitmap ID 6, consumer ID 2, system control ID 3, pointer ID 4): paired with Just Works (it did
not ask for a passkey), all letters/digits/modifiers/several keys at once,
Caps Lock light on the keyboard follows the PC, media keys reach Windows, auto-reconnect after dongle reboot
(usable 1.9–2.0 s after power-on when the keyboard is awake) and after the keyboard slept (0.8 s from the
first key press — **that waking key itself is lost**, a normal BLE keyboard trait: at boot, tap a key, then
press Del/F2). Keyboard latency with logging off: median **1.8 ms**, p99 2.7 ms (same as the mouse).
Keyboard quirk, not a dongle issue: its Fn+F1–F6 don't match its manual in either mode (Fn+Tab toggles
plain F-keys ↔ brightness−/brightness+/My Computer / Home / Calculator/Player); Fn+F7–F12 match. Codes are passed
through unchanged; no remap (decided 2026-11-19).
**Verified with a Microsoft Bluetooth Mouse 3600** (VID 045e PID 0916, 16-bit deltas, report ID 0x1A):
pairing (Just Works), cursor, left/right/middle click, wheel/tilt, battery level, and automatic reconnect
after power-cycling the mouse. Its report map is in the unit tests. Crash-loop safety net re-tested: passes.
**Measured 2026-11-18 (console `lat`, `bt`), Microsoft Mouse 3600:**
- Dongle latency, BLE notification → host collected the USB report (1024 reports): median **1.9 ms**,
  p99 2.5 ms, max 2.5 ms (BT stack → handler 0.4 ms, convert/queue 0.5 ms, USB poll wait ≤ 1.1 ms).
- Radio: connection interval **7.5 ms** (the BLE minimum; peripheral latency 60 only applies while idle).
- Reconnect after a dongle reboot with the mouse awake: USB enumerated 1.2 s, BT ready 1.0 s, mouse seen
  2.7 s (the mouse only notices the old link is gone after its 3 s supervision timeout), link 2.8 s,
  encrypted 3.0 s, **HID ready 5.4 s** — 2.4 s of that was GATT discovery + reads at Bluedroid's slow default
  initial connection interval. Reports sent before that finishes are dropped ("drop notif ... not registered").
- **Reconnect speed-up (same day):** connect at 7.5–15 ms (now 7.5–11.25 ms, see below) from the start (`esp_ble_gap_set_prefer_conn_params`
  before opening) + GATT database cached in NVS (`CONFIG_BT_GATTC_CACHE_NVS_FLASH`). Device seen → usable:
  2.7 s before → **1.6 s** on the first connect (fills the cache) → **0.77 s** on every cached reconnect
  (3 runs: 0.77 / 0.78 / 0.78 s; encrypted → HID ready 0.6 s, was 2.4 s). No more dropped reports.
  At a cold PC boot: BT is ready 1.0 s after power-on, so a keyboard you touch right away is usable at ≈ 1.8 s.
  The remaining 0.6 s is esp_hidh re-reading characteristic values (report map etc.); caching those ourselves
  would be the next step if ever needed.
**Keyboard + mouse together (2026-11-19), M87 keyboard + Logitech M650 L B** (VID 046d PID b032, 12-bit X/Y,
Secure Connections bonding): 3 minutes of simultaneous use, no disconnects or freezes, both links at 11.25 ms,
latency median 1.7 ms / p99 2.2 ms / max 2.7 ms. Both reconnect by themselves after a dongle reboot.
Findings from getting there (keep these):
- **The Bluedroid GATT server must stay enabled** (`CONFIG_BT_GATTS_ENABLE=y`). With it off, Bluedroid
  silently drops every ATT *request* a peripheral sends us (`gatt_data_process` only calls
  `gatt_server_handle_client_req` when GATTS is compiled in), so the peripheral's 30 s ATT transaction timeout
  expires and it disconnects (reason 0x13). The Logitech queries the host's GATT database after connecting and
  dropped every 30 s (a ~0.4 s freeze each time); keyboards/MS mouse never ask, so they were unaffected.
- With **two links up, the ESP32-S3 controller refuses every connection update below 15 ms** ("Invalid
  Param" 0x12; updates to >= 15 ms work, and the interval chosen when a link is *created* is not limited).
  Not fixable from our side (closed controller; CE-length options ORIGINAL/CE/SD and answering the peripheral's
  L2CAP request "unacceptable" made no difference). Harmless in practice: both devices keep working. So new
  links are created at **7.5–11.25 ms** (`esp_ble_gap_set_prefer_conn_params(…, 6, 9, …)`) instead of 7.5–15 ms,
  otherwise the second device ends up at 15 ms.
- **Background reconnect scan is 10 % duty (30 ms / 300 ms) while any device is connected**, 60 % otherwise
  (pairing, nothing connected) — so a paired-but-switched-off device costs connected devices little air time.
- Diagnostics: `bgscan 0|1` (turn the background reconnect scan off/on — careful, a device that drops then
  can't reconnect), `connupd <addr> <min> <max> <latency> <timeout>` (request parameters on one link).
**BIOS verified (2026-11-19):** on this PC the BIOS setup opened with the BLE keyboard (Del/F2 through the dongle)
and both the M87 keyboard (arrows, Enter, Esc, Caps Lock) and the Logitech mouse pointer worked in it.
The console `usblog` keeps USB events in RAM (mount, suspend/resume, SET_PROTOCOL, reports sent in boot
protocol) — but this PC cuts USB power on every restart, including leaving the BIOS, so the BIOS session itself
was not captured: whether this firmware uses boot or report protocol is unknown (both work).
**Second BIOS (2026-11-19): Lenovo ThinkPad X1 Carbon Gen 12** — the firmware selects **boot protocol** (LCD showed
BOOT), and keyboard + mouse both worked, so the 3-byte boot mouse / plain boot keyboard path is verified too.
**Passkey entry verified 2026-11-28** with a keyboard that asks for a code: it paired, but only after a few tries: the earlier tries ran out of time. Bluetooth allows a fixed 30 s
to type the code (SMP timeout, enforced by the keyboard too), so the code screen now shows a 30 s bar (amber for the
last 10 s).
**Not yet verified:** system keys (power/sleep/wake) from a real
keyboard, three devices at once.
- **The button** (the dongle's only button; everything a user needs works without a PC). Taps are
  counted and act 350 ms after the last one. Gestures changed 2026-11-19 (new layout not yet tried by hand):
  - 1× = pairing mode on/off
  - 2× = flip the screen 180° (saved; same as console `rotate`)
  - 3× = **"Flash mode?"** screen: **hold 1.5 s = flash mode** (bar fills); a tap or 5 s without input cancels.
  - **hold 1.5 s = "Forget device" menu** (a bar fills while held; let go earlier = nothing). In the menu:
    tap = next entry (each paired device, "Forget all", "Back"), **hold 1.5 s = do the highlighted entry**
    (the line fills red, or green for Back; letting go early does nothing). Closes itself after 15 s.
    The hold that opens the menu does nothing else; let go first.
- **Pair:** tap the button or console `pair` → 60 s pairing mode; the dongle connects to the strongest
  advertising HID device (`pair aa:bb:cc:dd:ee:ff` = only that one). Put the keyboard in pairing mode first.
  Keyboards get **passkey entry**: the 6-digit code appears big on the LCD (and in the console) — type it
  on the BT keyboard, then Enter, within 30 s (the bar under the code). Mice pair without a code (Just Works).
- **Screen** (`firmware/main/ui.c`): home = one line per paired device (connected first: icon, name,
  activity dot while it sends input, battery bar + %; others greyed "asleep"; "+N more" when they don't
  fit), a PC / BIOS / sleep / no USB badge and CAPS. Pairing shows a countdown, then "Paired" or "Not paired"
  with the reason in plain words (wrong code, timed out, device refused, no device found); a red banner
  when a device drops below 15 % battery. Titles, big numbers and icons are anti-aliased (Inter + Tabler
  Icons, `components/board/fonts/README.md`), small text stays the crisp 5x7 pixel font. Names of devices
  that are not connected come from NVS (saved on every connection).
  Console: `shot` dumps the screen, `python tools\lcdshot.py COM19 out.png [scale] ["command" wait]` saves
  it as a PNG; `uitest ok <name> | fail <reason> | lowbat <name> <pct>` shows the result/battery screens;
  `uitest passkey` shows the code screen for 30 s; `uitest confirm | holdbar | flashscreen` show the button screens as still images (`lcd` resumes).
- **Paired-device limits:** 3 connected at once, 8 remembered (`CONFIG_BT_SMP_MAX_BONDS`), 5 lines on the
  screen. Bluedroid silently drops a bond when a 9th is added (whichever sits last in its list — usually the
  new one), so when pairing starts with all 8 slots taken the dongle forgets the **least recently used**
  device that isn't connected and says so on the pairing screen (not tested yet: needs 8 devices).
  To forget a device yourself: hold the button 1.5 s (forget menu), or console `unpair <aa:bb:cc:dd:ee:ff>` / `unpair all`.
  Some devices (e.g. the Logitech M650) come back with a new address after being reset and re-paired; the
  old entry then stays as "asleep" until you `unpair` it.
- **Bonds** are kept in NVS; bonded devices reconnect automatically (background scan whenever a bonded
  device isn't connected). Up to 3 devices at once (e.g. keyboard + mouse); their input is merged.
- **Only a pairing adds a device.** The reconnect scan also connects to directed advertisements and
  private-address HID devices that match no bond (in case Bluedroid hasn't resolved a bonded device's address
  yet), so it once bonded a "BluetoothMouse3600" that was reconnecting to its own PC
  (2026-11-29). Now a reconnect that starts a key exchange is refused (`BT refused <addr>: ...`): it gets no
  slot, the link is closed once `esp_hidh_dev_open()` has returned (`BT closing refused`), any bond it created
  is removed afterwards (`BT removing new bond`), and that address is ignored until the next pairing. The
  refused list (4 addresses) is saved in NVS namespace `btrefused`, so after a reboot the device is ignored
  without connecting (no bond written and removed on every boot); one write per newly refused device, cleared
  when pairing starts and by "forget all"; `bt` shows `  refused: <addr> ...` lines. Side effect: a bonded
  device that lost its keys (reset) is refused too and has to be paired again. Devices that change their
  private address (RPA) get past the list, but each new address is refused the same way.
  **Never cut a link while `esp_hidh_dev_open()` runs** (it reads the device, posts OPEN, then still
  subscribes to the reports). The first version disconnected on the key event: a failed read in IDF's
  `ble_hidh.c` then freed the device name twice → crash → the mouse retried after every boot → crash loop
  → rescue flash mode (2026-11-30). Closing from `on_open` instead hung `bt_task` for good (the library waited
  for an answer to a request that had failed). Removing a bond also drops its link, so close first, then
  remove. **`firmware/components/esp_hid`** is a patched copy of IDF 5.5.5's component (overrides it; see
  its README): failed reads return NULL, and failed notify/CCC requests are not waited for. IDF only looks
  for components when CMake runs, so `firmware/CMakeLists.txt` lists `components/` and
  `bootloader_components/` as configure inputs: adding or removing a folder there re-runs CMake on the next
  build by itself (before that, the old IDF copy kept being compiled until a manual `reconfigure`).
- **Reports:** each device's report map is parsed (`firmware/main/hid_parse.c`) and every input report is
  converted to the boot keyboard/mouse format (report IDs, NKRO bitmaps, 12/16-bit mouse deltas handled;
  more than 6 keys = rollover).
- **Media keys + system control** (volume, play/pause, calculator, …; power/sleep/wake) are forwarded
  unchanged as extra report IDs on the USB **mouse** interface (ID 1 mouse, 2 consumer, 3 system control).
  No extra USB endpoint: the S3 has only 5 IN endpoints and keyboard + mouse + CDC already use 4. The keyboard
  interface is untouched (BIOS); in boot protocol only the 3-byte mouse report is sent. Windows shows
  "HID-compliant consumer control device" + "HID-compliant system controller"; COM19 unchanged.
  Console test: `media e9` (Volume Up). One media and one system key at a time (first device holding one wins).
  Host lock LEDs are written back to the keyboard's LED output report.
- On disconnect all keys/buttons from that device are released (no stuck keys).
- Console: `bt`, `pair [addr]`, `unpair <addr|all>`, `scan [secs]`, `btlog 1` (raw input reports),
  `lat [reset]` (latency + startup timeline), `reboot`, `rotate [0|180]` (display orientation, saved in NVS).
  On connect the console prints the device's report map(s) — useful when debugging a device.

**Stage 1 — USB keyboard + mouse (done 2026-11-18).** The dongle enumerates as a composite device
(VID 303A PID 4009): HID **boot keyboard** (interface 0), HID **boot mouse** (interface 1) and the CDC
console (interfaces 2–3, COM19 here). Verified on Windows: "HID Keyboard Device" + "HID-compliant mouse";
Scroll Lock taps toggle the host state and the host's lock-LED reports come back to the dongle (shown on the
LCD); mouse moves the cursor. Reports switch to the exact 3-byte boot format when a BIOS selects boot
protocol. **Works in this PC's BIOS** (see Stage 2). Code: `firmware/main/usb_hid.c` (`hid_kbd_send()`,
`hid_mouse_send()`, `hid_kbd_leds()`) — the BLE side will call these.

**Stage 0 — remote-flashable base (done 2026-11-18).**

Remote-flashable base. **You never need to press the button for flashing** (verified):

| Path | How | Verified |
|---|---|---|
| Normal reflash | `python tools/flash.py` → 1200-baud touch on the app's CDC port → custom bootloader enters ROM download mode → esptool flashes → watchdog reset → app | yes, repeatedly |
| Broken build | app crashes/hangs 3 boots in a row without confirming health → bootloader drops into ROM download mode by itself | yes (crash-test build) |
| On site | tap the button 3×, then hold it 1.5 s on the "Flash mode?" screen | not tested |
| Last resort | hold the button while plugging in | yes |

Hardware: ESP32-S3 (QFN56) rev v0.2, 16 MB flash, 8 MB PSRAM.
Board is a **"Pocket-Dongle-S3-0.96"** (looks like / sold as T-Dongle-S3, but wired differently).
Confirmed by the vendor schematic (`vendor/extracted/ESP32-S3-0.96LCD (1).pdf`, rev 4/24/2025), the vendor
TFT_eSPI `User_Setup.h`, and the shipped firmware:
- LCD ST7735S 80x160 IPS: SCLK 10, MOSI 11, CS 12, DC 13, RST 14; BGR, inversion on, window offset x+1/y+26.
  **Backlight is hard-wired on** (LEDK → 10 Ω → GND) — no GPIO. (The vendor firmware sets GPIO21 high, but it isn't connected to the LCD.)
- microSD (TF1, 10k pull-ups): SPI mode CLK 17, MOSI/CMD 18, MISO/D0 16, CS/D3 47; D1 = 15, D2 = 48.
- The button (K1, the only one; unlabeled on the case) = GPIO0, the BOOT strap pin. **No RGB LED.** Flash W25Q128 (16 MB); ESP32-S3 with 8 MB embedded PSRAM (currently not enabled correctly — set octal mode if we ever need it).
- Solder pads: GPIO1–9, 40, 41, 42, 43 (U0TXD), 44 (U0RXD), 45, plus 5V / 3V3 / GND.

LCD verified working. Orientation: `rotate 0|180` on the console (saved in NVS, applied at the next redraw);
the default when nothing is saved is `LCD_ROTATE_180` in `board.h` (currently 180).

`vendor/` holds the vendor package `Dongle-S3-0.96.7z` (Google Drive link from the seller) and its extracted
contents: schematic, ESP32-S3 datasheet (CN), Arduino demos (TFT_eSPI/LVGL/BLE-mouse), the ESP-IDF
"usb_msc_wireless_disk" source behind the shipped firmware, prebuilt demo binaries, and a USB driver zip.
Reference only; nothing from it is built into this project.

## Everyday commands (PowerShell, from this folder)

```
powershell -ExecutionPolicy Bypass -File tools\idf.ps1 build      # build (any idf.py command works)
python tools\flash.py                                              # flash, no buttons
python tools\flash.py monitor                                      # app console (status line every 2 s)
python tools\flash.py dl | reset                                   # enter / leave ROM download mode
python tools\flash.py restore                                      # write backup/factory_full_16MB.bin back (make your own first:
                                                                   #   esptool read_flash 0 0x1000000 ...; not in git)
```

HID parser unit tests on the PC (Git Bash; the specs file works around a space in the profile path, see Gotchas):
```
gcc -dumpspecs | sed 's/default-manifest.o%s//' > /tmp/specs
gcc -specs=/tmp/specs -Wall -Wextra -I firmware/main tools/test_hid_parse.c firmware/main/hid_parse.c -o /tmp/t.exe && /tmp/t.exe
```

`python` = any Python 3 with esptool (5.x) and pyserial; Pillow as well for `tools\lcdshot.py` and `tools\gen_gfx.py`.
Ports: app = COM19 (VID 303A PID 4009; was COM18/PID 4001 in stage 0), ROM download = COM17 (PID 1001).

## Layout

- `firmware/bootloader_components/rescue_hook/` — custom 2nd-stage bootloader hook (the rescue logic)
- `firmware/components/rescue/` — app API: `rescue_init()`, `rescue_mark_healthy()`, `rescue_reboot_to_download()`
- `firmware/components/board/` — LCD (ST7735 via esp_lcd), APA102 LED, pin map
- `firmware/main/main.c` — app: console, 1200-baud trigger task, button (tap = pair), LCD status
- `firmware/main/usb_hid.c` — USB composite (boot keyboard + boot mouse + CDC)
- `firmware/main/bt_hid.c` — BLE HID host: scan / pair / bond / reconnect, reports → USB, LEDs back
- `firmware/main/hid_parse.c` — report-map parser/translator (unit test: `tools/test_hid_parse.c`)
- `firmware/main/ui.c` — screens; `firmware/components/board/gfx_data.c` — generated anti-aliased glyphs
  (`tools/gen_gfx.py`), blending in `components/board/lcd.c`
- `tools/lcdshot.py` — screenshot of the LCD over the console
- `tools/idf.ps1` — runs ESP-IDF 5.5.5 (from PlatformIO) with the right toolchain/env
- `tools/flash.py` — button-free flashing
- `backup/factory_full_16MB.bin` — full original flash (verified against on-chip MD5)

## Rules for the next stages (don't break the escape hatch)

1. Keep calling `rescue_init(…)` early in `app_main` and keep the `rescue_task` + 1200-baud trigger
   whenever TinyUSB is up (when adding HID, keep a CDC interface in the composite device).
2. Never print/log in the reboot-to-download path (CDC console may be closed; `esp_rom_printf`
   can touch the USB PHY TinyUSB owns).
3. Keep long-running loops subscribed to the task WDT, so hangs become reboots the bootloader counts.
4. Test the safety net after big changes:
   `tools\idf.ps1 -B build_crashtest -DBTBRIDGE_CRASH_TEST=1 build` then
   `python tools\flash.py flash build_crashtest` (run both from the repo root; `-B` is relative to the
   current folder) — board must show up as the ROM download port (PID 1001) by itself; then `python tools\flash.py` restores the normal build.
   Needed after changes to the bootloader, rescue code, USB init or early startup — not for every change.
   Last run: 2026-12-06 (1.2.0, rollback bootloader, on the T-Dongle) — passed. Also tested then: a crashing
   image sent with `flash.py ota build_crashtest` is undone by the bootloader (rollback), no flash mode needed.

## Gotchas found while setting this up

- **A space in the Windows user-profile path (e.g. `C:\Users\<First Last>`) breaks tools.** Workarounds in place:
  - toolchain via junction `C:\Users\Public\xtensa-esp-elf-14.2.0` (PlatformIO's gcc wrapper fails);
  - ESP-IDF via junction `C:\Users\Public\esp-idf-5.5.5` (the bt component's linker-fragment path is split at
    the space → `ninja: 'C:/Users/<First>', needed by sections.ld`). Changing IDF_PATH needs a fresh build dir;
  - host MinGW gcc can't link (`default-manifest.o` path) → specs file without it (see unit tests).
- `sdkconfig` is committed; new options in `sdkconfig.defaults` only apply after deleting `firmware/sdkconfig`.
- On this board an RTS reset over USB-Serial-JTAG always re-enters download mode → leave it with
  esptool `--after watchdog-reset`.
- The LilyGO pin map does not apply to this board (see Hardware); the esp_lcd ST7789 driver was replaced by a native ST7735 init.
- Reads larger than ~4 KB over USB-Serial-JTAG sometimes fail on specific data; writes are fine.
- The bootloader must force a ~0.5 s USB disconnect before entering ROM download mode, or Windows
  never notices the device changed and COM17 never appears.

## Next steps

1. Three devices at once.
   If something misbehaves: `btlog 1` + the printed report map.
2. **Important hardware limit:** the ESP32-S3 has **Bluetooth LE only**, no Bluetooth Classic.
   It can only bridge **BLE** keyboards/mice (HOGP). Many keyboards are Classic-only (BR/EDR);
   for those you'd need an ESP32 (original) for BT + an S2/S3 for USB, or a different chip.
3. More BIOSes as they come along (`usblog` / the LCD's BOOT marker show which protocol they use).

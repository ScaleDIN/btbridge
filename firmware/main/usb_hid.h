// USB side of the bridge: composite device = boot keyboard + boot mouse + CDC console.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef void (*usb_baud_cb_t)(uint32_t baud);

// Installs TinyUSB with our descriptors, CDC console, and calls on_baud for every line-coding change.
void usb_init(usb_baud_cb_t on_baud);

bool usb_mounted(void);
// Console input from the CDC port: up to max bytes, waiting up to wait_ms for the first. Returns the count.
size_t usb_console_read(void *buf, size_t max, uint32_t wait_ms);
bool usb_suspended(void);

// Keyboard: standard 8-byte boot report (modifier bits + up to 6 HID usage codes).
bool hid_kbd_send(uint8_t modifiers, const uint8_t keys[6]);
// Press and release one key (for tests / console).
void hid_kbd_tap(uint8_t usage, uint8_t modifiers);
// Host-driven lock LEDs: bit0 Num, bit1 Caps, bit2 Scroll.
uint8_t hid_kbd_leds(void);

// Mouse: relative move. Sends only the 3-byte boot format when the host selected boot protocol.
bool hid_mouse_send(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan);

// USB event log for BIOS tests (mount, suspend/resume, SET_PROTOCOL, reports sent in boot protocol).
void usb_log_poll(void);    // call periodically (detects mount/unmount)
void usb_log_print(void);   // console "usblog"

// Media key: Consumer-page usage (e.g. 0xE9 Volume Up, 0xCD Play/Pause), 0 = released.
// System control: 1 Power Down, 2 Sleep, 3 Wake Up, 0 = released. Both go out on the mouse interface
// (report IDs 2/3) and are dropped while the host uses boot protocol (BIOS).
bool hid_consumer_send(uint16_t usage);
bool hid_system_send(uint8_t code);

// Latency measurement: reports sent until the next hid_lat_tag(0, 0) belong to a BLE report that
// arrived at t0 (Bluedroid notify) and was handled at t1 (both esp_timer_get_time()).
void hid_lat_tag(int64_t t0, int64_t t1);

// true = host switched the interface to BOOT protocol (typical for BIOS/UEFI setup).
bool hid_kbd_is_boot(void);
bool hid_mouse_is_boot(void);

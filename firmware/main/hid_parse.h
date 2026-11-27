// Minimal HID report-descriptor parser + translator to boot keyboard / boot mouse reports.
// Pure C, no ESP-IDF dependencies (unit-tested on the PC: tools/test_hid_parse.c).
//
// BLE keyboards/mice talk "report protocol": their reports follow their own report map, which may
// use report IDs, 16-bit mouse deltas, NKRO key bitmaps, etc. We parse the map once on connect,
// then decode every input report into a boot-format keyboard state or mouse delta.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define HIDP_MAX_FIELDS   64
#define HIDP_MAX_USAGES   16
#define HIDP_MAX_REPORTS  16

enum { HIDP_INPUT = 0, HIDP_OUTPUT = 1 };

typedef struct {
    uint8_t  report_id;            // 0 = descriptor uses no report IDs
    uint8_t  type;                 // HIDP_INPUT / HIDP_OUTPUT
    uint8_t  flags;                // main item flags: bit0 constant, bit1 variable, bit2 relative
    uint8_t  size;                 // bits per element (1..32)
    uint16_t count;                // number of elements
    uint8_t  n_usages;             // explicit usages (full 32-bit page<<16|id); 0 = use min/max
    uint16_t bit_off;              // offset inside the report payload (report-ID byte not included)
    int32_t  logical_min, logical_max;
    uint32_t usage_min, usage_max; // full 32-bit usages
    uint32_t usages[HIDP_MAX_USAGES];
} hidp_field_t;

typedef struct {
    uint8_t  id;
    uint16_t in_bits, out_bits;
} hidp_report_t;

typedef struct {
    hidp_field_t  fields[HIDP_MAX_FIELDS];
    hidp_report_t reports[HIDP_MAX_REPORTS];
    uint8_t n_fields, n_reports;
    bool    truncated;             // ran out of slots (decoding still works for what we have)
} hidp_map_t;

typedef struct {
    uint8_t mods;                  // boot modifier byte (E0..E7 -> bits 0..7)
    uint8_t keys[6];               // boot key array; all 0x01 = rollover
} hidp_kbd_t;

typedef struct {
    uint8_t buttons;               // bit0 left, bit1 right, bit2 middle, ...
    int32_t x, y, wheel, pan;
} hidp_mouse_t;

typedef struct {
    uint16_t consumer;             // pressed media key (Consumer page usage, e.g. 0xE9 Volume Up), 0 = none
    uint8_t  system;               // 1 Power Down, 2 Sleep, 3 Wake Up (Generic Desktop 0x81..0x83), 0 = none
} hidp_extra_t;

#define HIDP_GOT_KBD       1
#define HIDP_GOT_MOUSE     2
#define HIDP_GOT_CONSUMER  4
#define HIDP_GOT_SYSTEM    8

// Parse a report descriptor. Returns false if it is malformed (partial results are kept).
bool hidp_parse(const uint8_t *desc, size_t len, hidp_map_t *m);

// Decode one input report (payload without the report-ID byte, as BLE delivers it).
// Fills *kbd and/or *mouse and returns HIDP_GOT_* flags for what this report contained.
int hidp_decode(const hidp_map_t *m, uint8_t report_id, const uint8_t *data, size_t len,
                hidp_kbd_t *kbd, hidp_mouse_t *mouse);
// Same, plus media keys and system control (HIDP_GOT_CONSUMER / HIDP_GOT_SYSTEM; *extra filled when set).
int hidp_decode_ex(const hidp_map_t *m, uint8_t report_id, const uint8_t *data, size_t len,
                   hidp_kbd_t *kbd, hidp_mouse_t *mouse, hidp_extra_t *extra);

// Lock LEDs (bit0 Num, bit1 Caps, bit2 Scroll, bit3 Compose, bit4 Kana) -> keyboard output report.
// Returns the payload length written to out (0 = the device has no LED output report).
size_t hidp_build_leds(const hidp_map_t *m, uint8_t leds, uint8_t *report_id, uint8_t *out, size_t out_max);

// true when the map has a keyboard (page 0x07) / pointer (X/Y relative) input.
bool hidp_has_keyboard(const hidp_map_t *m);
bool hidp_has_mouse(const hidp_map_t *m);

// Bluetooth LE side of the bridge: HID-over-GATT host (Bluedroid + esp_hidh).
// BLE keyboards/mice are paired once (passkey shown on the LCD), bonded in NVS, reconnected
// automatically, and their input reports are forwarded to the USB boot keyboard/mouse.
// ESP32-S3 = Bluetooth LE only: Classic-only (BR/EDR) keyboards cannot be bridged.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define BT_MAX_DEVS 3

typedef enum {
    BT_OFF = 0,        // stack not running (init failed)
    BT_IDLE,           // waiting; scanning in the background for bonded devices
    BT_PAIRING,        // looking for a new device in pairing mode
    BT_CONNECTING,     // connecting / discovering services / pairing
} bt_state_t;

typedef struct {
    bt_state_t state;
    bool     scanning;
    bool     passkey_valid;        // type this on the BLE keyboard, then Enter
    uint32_t passkey;
    int      passkey_secs_left;    // Bluetooth's fixed 30 s to type it (SMP timeout)
    int      pair_secs_left;
    int      n_bonds;
    int      n_conn;
    struct { char name[20]; bool kbd, mouse; int battery; } dev[BT_MAX_DEVS];
    char     msg[28];              // last notable event ("paired", "connect failed", ...)

    // For the screen: every bonded device, connected ones first. Names/types of devices that are not
    // connected come from NVS (saved when they last connected).
    int n_list;
    struct {
        char name[20];
        uint8_t bda[6];
        bool kbd, mouse, connected;
        bool active;               // sent input in the last ~150 ms
        int  battery;              // -1 = unknown
    } list[8];

    bool     pairing_connect;      // state == BT_CONNECTING as part of pairing mode
    char     forgot_name[20];      // pairing made room by forgetting this device ("" = none)
    char     connecting_name[20];

    uint32_t result_seq;           // increments when a pairing attempt ends
    bool     result_ok;
    char     result_name[20];      // device name (ok) ...
    char     result_msg[28];       // ... or the reason in plain words (failed)

    uint32_t lowbat_seq;           // increments when a device drops below 15 %
    char     lowbat_name[20];
    int      lowbat_level;
} bt_status_t;

// Starts NVS, the BT controller, Bluedroid and the HID host. Non-fatal: on error the bridge keeps
// working as a USB-only device and bt_get_status() reports BT_OFF.
esp_err_t bt_init(void);

void bt_get_status(bt_status_t *st);

// Pairing mode for `seconds`: connects to the strongest BLE HID device that is advertising
// (or only to `addr` when given, "aa:bb:cc:dd:ee:ff").
void bt_pair(const char *addr, int seconds);
void bt_pair_cancel(void);
void bt_pair_code(const char *addr, int seconds);   // same, but keyboards get a code (console) even without a screen
// Console helpers.
void bt_scan_list(int seconds);       // print every BLE advertiser seen (HID ones marked)
int  bt_unpair(const char *addr);     // NULL/"all" = forget every bond; returns bonds removed
bool bt_forget(const uint8_t bda[6]); // forget one bonded device (button menu); true if it was bonded
void bt_print_status(void);
void bt_set_report_log(bool on);      // print raw input reports
void bt_print_latency(void);          // BLE->USB latency stats + startup timeline (lat.c)
// Diagnostics (console "bgscan", "connupd").
void bt_set_bgscan(bool on);
// Console "uitest": trigger the result / low-battery screens.
void bt_ui_test_result(bool ok, const char *text);
void bt_ui_test_lowbat(const char *name, int level);
void bt_ui_test_passkey(void);          // show the code screen with 123456 for 30 s
void bt_conn_update(const char *addr, int min_int, int max_int, int latency, int timeout);   // 1.25 ms / 10 ms units

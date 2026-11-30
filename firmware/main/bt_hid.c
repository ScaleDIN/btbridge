#include "bt_hid.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_hidh.h"
#include "esp_hidh_gattc.h"
#include "hid_parse.h"
#include "usb_hid.h"
#include "lat.h"

static const char *TAG = "bt";

#define BDA_FMT "%02x:%02x:%02x:%02x:%02x:%02x"
#define BDA_ARG(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5]
#define MAX_BONDS 8
#define MAX_MAPS  2
#define SCAN_SECS 30                 // scans are restarted, so duplicate filtering never hides a device for long

// ---- connected devices ---------------------------------------------------------------------
typedef struct {
    esp_hidh_dev_t *dev;
    uint8_t     bda[6];
    char        name[20];
    hidp_map_t *map[MAX_MAPS];
    uint8_t     n_maps;
    bool        kbd, mouse;
    int         battery;
    hidp_kbd_t  keys;               // last keyboard state from this device
    uint8_t     buttons;            // last mouse buttons from this device
    uint16_t    consumer;           // media key held on this device (0 = none)
    uint8_t     system;             // power/sleep/wake held on this device (0 = none)
    int64_t     last_input_us;      // for the activity dot on the screen
    bool        lowbat_warned;      // low-battery banner already shown for this dip
} slot_t;

static slot_t s_slot[BT_MAX_DEVS];
static SemaphoreHandle_t s_lock;    // guards s_slot and the status fields below
#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

// ---- state -----------------------------------------------------------------------------------
typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    int8_t  rssi;
    uint8_t evt_type;
    bool    hid, discoverable;
    uint16_t appearance;
    char    name[20];
} adv_t;

static esp_ble_io_cap_t default_iocap(void)
{
#if CONFIG_BTBRIDGE_HEADLESS
    return ESP_IO_CAP_NONE;                        // no screen to show a code: Just Works for everyone
#else
    return ESP_IO_CAP_OUT;                         // the LCD shows the code
#endif
}

static void set_iocap(esp_ble_io_cap_t c) { esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &c, 1); }

enum { MSG_ADV, MSG_PAIR, MSG_PAIR_CANCEL, MSG_LIST, MSG_BONDS_CHANGED, MSG_CLOSED };
typedef struct { uint8_t type; int arg; adv_t adv; } msg_t;

static QueueHandle_t s_q;
static EventGroupHandle_t s_ev;
#define EV_SCAN_STOPPED BIT0
#define EV_SCAN_PARAMS  BIT1

static volatile bt_state_t s_state = BT_OFF;
static volatile bool s_scanning, s_log_reports;
static volatile bool s_bgscan_off;   // diagnostics: no background (reconnect) scanning
static volatile bool s_passkey_valid;
static volatile uint32_t s_passkey;
static volatile int64_t s_passkey_at_us;   // when the code was shown: the keyboard has 30 s (SMP timeout)
static volatile bool s_passkey_test;        // uitest passkey
#define PASSKEY_SECS 30
static char s_msg[28];

static uint8_t s_bonds[MAX_BONDS][6];
static volatile int s_n_bonds;

static int64_t s_pair_until_us, s_list_until_us;
static bool s_pair_target_set;
// "pair code": this pairing attempt announces a display, so keyboards that insist on a code get one (printed
// on the console; the browser console shows it big). Only changes anything in the headless build, which
// otherwise says "no input, no output" (Just Works).
static bool s_code_mode;
static uint8_t s_pair_target[6];

static void set_msg(const char *m) { LOCK(); snprintf(s_msg, sizeof s_msg, "%s", m); UNLOCK(); }
static int64_t now_us(void) { return esp_timer_get_time(); }

// ---- startup timeline (time since power-on; esp_timer starts at ~0 at boot) ----------------------
// Answers "is the keyboard usable before the BIOS wants it?". Only the first occurrence of each
// step after boot is kept; "bt" and "lat" print it.
static struct {
    int64_t usb, bt_ready, seen, link, secured, open, first_input;
} s_tl;

static void mark(int64_t *t) { if (!*t) *t = now_us(); }

static void print_timeline(void)
{
    const int64_t *v[] = { &s_tl.usb, &s_tl.bt_ready, &s_tl.seen, &s_tl.link, &s_tl.secured, &s_tl.open, &s_tl.first_input };
    static const char *n[] = { "USB enumerated", "BT stack ready", "bonded dev seen", "BLE link up",
                               "encrypted", "HID ready", "first input" };
    printf("startup timeline (ms since power-on):");
    for (int i = 0; i < 7; i++) {
        if (*v[i]) printf("  %s %lld", n[i], (long long)(*v[i] / 1000));
        else printf("  %s -", n[i]);
    }
    printf("\n");
}

// ---- connection parameters per peer (interval = how often the device may send) -------------------
static struct { uint8_t bda[6]; uint16_t interval, latency, timeout; bool used; } s_cp[4];

static void conn_params_set(const uint8_t *bda, uint16_t interval, uint16_t latency, uint16_t timeout)
{
    int k = -1;
    for (int i = 0; i < 4; i++) if (s_cp[i].used && !memcmp(s_cp[i].bda, bda, 6)) k = i;
    for (int i = 0; i < 4 && k < 0; i++) if (!s_cp[i].used) k = i;
    if (k < 0) k = 0;
    memcpy(s_cp[k].bda, bda, 6);
    s_cp[k].used = true;
    s_cp[k].interval = interval;
    s_cp[k].latency = latency;
    s_cp[k].timeout = timeout;
    printf("BT conn params " BDA_FMT ": interval %u.%02u ms, peripheral latency %u, timeout %u ms\n", BDA_ARG(bda),
           interval * 125 / 100, (interval * 125) % 100, latency, timeout * 10);
}

static const char *conn_params_str(const uint8_t *bda, char *buf, size_t n)
{
    buf[0] = 0;
    for (int i = 0; i < 4; i++)
        if (s_cp[i].used && !memcmp(s_cp[i].bda, bda, 6))
            snprintf(buf, n, ", interval %u.%02u ms, latency %u", s_cp[i].interval * 125 / 100,
                     (s_cp[i].interval * 125) % 100, s_cp[i].latency);
    return buf;
}

static bool parse_bda(const char *s, uint8_t out[6])
{
    unsigned v[6];
    if (!s || sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)v[i];
    return true;
}

static bool is_bonded(const uint8_t bda[6])
{
    for (int i = 0; i < s_n_bonds && i < MAX_BONDS; i++)
        if (!memcmp(s_bonds[i], bda, 6)) return true;
    return false;
}

// ---- names of bonded devices (NVS "btnames", key = address as 12 hex digits) ---------------------
// Bluedroid only keeps addresses for bonds; the screen wants "K380 - asleep" for devices that are
// not connected, so the name and type are saved whenever a device connects.
typedef struct { uint8_t kind; char name[20]; uint32_t last_used; } bond_info_t;   // kind: bit0 kbd, bit1 mouse
// last_used: value of a counter that increases on every connection ("btnames"/"seq") -> least recently used
static bond_info_t s_bond_info[MAX_BONDS];

static void bda_key(const uint8_t bda[6], char key[13])
{
    snprintf(key, 13, "%02x%02x%02x%02x%02x%02x", BDA_ARG(bda));
}

static bool bond_info_load(const uint8_t bda[6], bond_info_t *out)
{
    nvs_handle_t h;
    char key[13];
    size_t len = sizeof *out;
    bda_key(bda, key);
    if (nvs_open("btnames", NVS_READONLY, &h) != ESP_OK) return false;
    memset(out, 0, sizeof *out);
    bool ok = nvs_get_blob(h, key, out, &len) == ESP_OK && (len == sizeof *out || len == 21);   // 21: before last_used
    nvs_close(h);
    if (ok) out->name[sizeof out->name - 1] = 0;
    return ok;
}

static uint32_t bond_info_save(const uint8_t bda[6], const char *name, bool kbd, bool mouse)
{
    // one small write per connection: the name/type and a fresh "last used" stamp
    bond_info_t n = { .kind = (uint8_t)((kbd ? 1 : 0) | (mouse ? 2 : 0)) };
    snprintf(n.name, sizeof n.name, "%s", name);
    nvs_handle_t h;
    char key[13];
    bda_key(bda, key);
    if (nvs_open("btnames", NVS_READWRITE, &h) != ESP_OK) return 0;
    uint32_t seq = 0;
    nvs_get_u32(h, "seq", &seq);
    n.last_used = ++seq;
    nvs_set_u32(h, "seq", seq);
    nvs_set_blob(h, key, &n, sizeof n);
    nvs_commit(h);
    nvs_close(h);
    return seq;
}

static void bond_info_erase(const uint8_t bda[6])
{
    nvs_handle_t h;
    char key[13];
    bda_key(bda, key);
    if (nvs_open("btnames", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

static void refresh_bonds(void)
{
    int n = esp_ble_get_bond_device_num();
    if (n <= 0) { s_n_bonds = 0; return; }
    esp_ble_bond_dev_t *list = calloc(n, sizeof *list);
    if (!list) return;
    esp_ble_get_bond_device_list(&n, list);
    int k = n < MAX_BONDS ? n : MAX_BONDS;
    for (int i = 0; i < k; i++) {
        memcpy(s_bonds[i], list[i].bd_addr, 6);
        if (!bond_info_load(s_bonds[i], &s_bond_info[i])) {
            memset(&s_bond_info[i], 0, sizeof s_bond_info[i]);
            snprintf(s_bond_info[i].name, sizeof s_bond_info[i].name, "%02X:%02X:%02X", s_bonds[i][3], s_bonds[i][4],
                     s_bonds[i][5]);   // never connected since names were added: show the end of the address
        }
    }
    s_n_bonds = k;
    free(list);
}

// ---- pairing results and low-battery events for the screen --------------------------------------
static volatile uint32_t s_result_seq, s_lowbat_seq;
static bool s_result_ok;
static char s_result_name[20], s_result_msg[28], s_lowbat_name[20], s_connecting_name[20];
static int s_lowbat_level;
static volatile bool s_connect_is_pairing;
static bool s_pair_attempted;                 // a connection was tried during this pairing window
static volatile int s_last_auth_fail = -1;   // SMP failure reason of the current pairing attempt

// ---- no new bonds outside pairing ----------------------------------------------------------------
// The reconnect rules (on_adv) also connect to devices whose address matches no bond (directed
// advertisements, private-address HID devices), in case Bluedroid hasn't resolved a bonded device's
// address yet. A device reconnecting to another computer can match too, and since every connection is
// encrypted right away, that would pair and bond it without anyone asking. So on a connection that
// isn't a pairing, a key exchange (= new pairing) marks the device refused: once the HID setup is done
// the link is closed, a bond it created is removed again, and the address is ignored until the next
// pairing starts. Never cut the link while esp_hidh_dev_open() is still reading the device: its reads
// then fail half-way, and (before the patch in components/esp_hid) that crashed the dongle in a loop.
// The list is saved (NVS "btrefused"), so after a reboot a refused device is ignored right away instead of
// being connected, paired (a bond written to flash) and refused again every time. One write per newly
// refused device; cleared when pairing starts and by "forget all".
#define MAX_REFUSED 4
typedef struct { uint8_t n, next, bda[MAX_REFUSED][6]; } refused_t;
static refused_t s_ref;
static uint8_t s_known[MAX_BONDS][6];         // bonds when the current reconnect started
static int s_n_known;
static volatile bool s_refusing;              // the current reconnect tried to pair

static void refused_save(void)
{
    nvs_handle_t h;
    if (nvs_open("btrefused", NVS_READWRITE, &h) != ESP_OK) return;
    if (s_ref.n) nvs_set_blob(h, "list", &s_ref, sizeof s_ref);
    else nvs_erase_key(h, "list");
    nvs_commit(h);
    nvs_close(h);
}

static void refused_load(void)
{
    nvs_handle_t h;
    size_t len = sizeof s_ref;
    memset(&s_ref, 0, sizeof s_ref);
    if (nvs_open("btrefused", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "list", &s_ref, &len) != ESP_OK || len != sizeof s_ref || s_ref.n > MAX_REFUSED ||
        s_ref.next >= MAX_REFUSED)
        memset(&s_ref, 0, sizeof s_ref);
    nvs_close(h);
}

static void refused_clear(void)   // pairing on purpose / forget all: refused devices may pair now
{
    if (!s_ref.n) return;              // no flash write when there is nothing to clear
    memset(&s_ref, 0, sizeof s_ref);
    refused_save();
}

static bool is_refused(const uint8_t bda[6])
{
    for (int i = 0; i < s_ref.n; i++)
        if (!memcmp(s_ref.bda[i], bda, 6)) return true;
    return false;
}

static void refuse(const uint8_t bda[6], const char *why)   // BTC task
{
    if (!s_refusing) printf("BT refused " BDA_FMT ": %s; not paired, pair it to use it\n", BDA_ARG(bda), why);
    s_refusing = true;
    if (!is_refused(bda)) {
        memcpy(s_ref.bda[s_ref.next], bda, 6);
        s_ref.next = (s_ref.next + 1) % MAX_REFUSED;
        if (s_ref.n < MAX_REFUSED) s_ref.n++;
        refused_save();
    }
    // The link stays up for now: connect_to() closes it once esp_hidh_dev_open() has returned.
}

static bool reconnecting(void) { return s_state == BT_CONNECTING && !s_connect_is_pairing; }

// After a reconnect attempt: bonds that weren't there when it started. With remove = false only counts them
// (removing a bond also drops its link, so connect_to() closes the HID device first).
static int new_bonds(bool remove)   // bt_task, after esp_hidh_dev_open() returned
{
    int n = esp_ble_get_bond_device_num(), found = 0;
    if (n <= 0) return 0;
    esp_ble_bond_dev_t *list = calloc(n, sizeof *list);
    if (!list) return 0;
    esp_ble_get_bond_device_list(&n, list);
    for (int i = 0; i < n; i++) {
        bool known = false;
        for (int j = 0; j < s_n_known; j++) known |= !memcmp(list[i].bd_addr, s_known[j], 6);
        if (known) continue;
        found++;
        if (!remove) continue;
        printf("BT removing new bond " BDA_FMT "\n", BDA_ARG(list[i].bd_addr));
        bond_info_erase(list[i].bd_addr);
        esp_ble_remove_bond_device(list[i].bd_addr);
    }
    free(list);
    return found;
}

static void set_result(bool ok, const char *name, const char *msg)
{
    LOCK();
    s_result_ok = ok;
    snprintf(s_result_name, sizeof s_result_name, "%s", name ? name : "");
    snprintf(s_result_msg, sizeof s_result_msg, "%s", msg ? msg : "");
    s_result_seq++;
    UNLOCK();
}

// Bluedroid's SMP failure reasons in plain words (esp_ble_auth_cmpl_t.fail_reason).
static const char *auth_fail_text(int r, char *buf, size_t n)
{
    switch (r) {
    case 0x01: return "Code not entered";
    case 0x03: case 0x04: return "Wrong code";
    case 0x05: case 0x06: return "Device refused";
    case 0x09: return "Too many tries";
    case 0x08: case 0x61: case 0x66: return "Timed out";
    default: snprintf(buf, n, "Error 0x%02x", r); return buf;
    }
}

// ---- USB output: merge every connected device into one boot keyboard + mouse ---------------
static hidp_kbd_t s_sent_keys;

static void push_keyboard(void)   // caller holds the lock
{
    hidp_kbd_t out = { 0 };
    int n = 0;
    bool rollover = false;
    for (int i = 0; i < BT_MAX_DEVS; i++) {
        if (!s_slot[i].dev) continue;
        out.mods |= s_slot[i].keys.mods;
        for (int j = 0; j < 6; j++) {
            uint8_t k = s_slot[i].keys.keys[j];
            if (k == 0x01) rollover = true;
            if (k < 0x04) continue;
            bool dup = false;
            for (int x = 0; x < n; x++) dup |= out.keys[x] == k;
            if (dup) continue;
            if (n < 6) out.keys[n++] = k; else rollover = true;
        }
    }
    if (rollover) memset(out.keys, 0x01, 6);
    if (!memcmp(&out, &s_sent_keys, sizeof out)) return;
    s_sent_keys = out;
    hid_kbd_send(out.mods, out.keys);
}

static int8_t take(int32_t *v)
{
    int32_t d = *v > 127 ? 127 : *v < -127 ? -127 : *v;
    *v -= d;
    return (int8_t)d;
}

// Media / system keys: one held key at a time on USB; the first device holding one wins.
static uint16_t s_sent_consumer;
static uint8_t s_sent_system;

static void push_extra(void)   // caller holds the lock
{
    uint16_t c = 0;
    uint8_t sys = 0;
    for (int i = 0; i < BT_MAX_DEVS; i++) {
        if (!s_slot[i].dev) continue;
        if (!c) c = s_slot[i].consumer;
        if (!sys) sys = s_slot[i].system;
    }
    if (c != s_sent_consumer && hid_consumer_send(c)) s_sent_consumer = c;
    if (sys != s_sent_system && hid_system_send(sys)) s_sent_system = sys;
}

static void push_mouse(const hidp_mouse_t *m)   // caller holds the lock
{
    uint8_t buttons = 0;
    for (int i = 0; i < BT_MAX_DEVS; i++) if (s_slot[i].dev) buttons |= s_slot[i].buttons;
    int32_t x = m ? m->x : 0, y = m ? m->y : 0, w = m ? m->wheel : 0, p = m ? m->pan : 0;
    int guard = 0;
    do {   // large deltas (16-bit mice) are split into several 8-bit boot reports
        int8_t dx = take(&x), dy = take(&y), dw = take(&w), dp = take(&p);
        hid_mouse_send(buttons, dx, dy, dw, dp);
    } while ((x || y || w || p) && ++guard < 64);
}

// ---- esp_hidh events (run in the esp_hidh event task) ---------------------------------------
static slot_t *slot_of(esp_hidh_dev_t *dev)
{
    for (int i = 0; i < BT_MAX_DEVS; i++) if (s_slot[i].dev == dev) return &s_slot[i];
    return NULL;
}

static void print_hex(const char *label, const uint8_t *d, size_t n)
{
    printf("%s", label);
    for (size_t i = 0; i < n; i++) printf("%s%02x", (i % 32 == 0 && i) ? "\n  " : " ", d[i]);
    printf("\n");
}

static void on_open(esp_hidh_dev_t *dev)
{
    const uint8_t *bda = esp_hidh_dev_bda_get(dev);
    const char *name = esp_hidh_dev_name_get(dev);
    if (is_refused(bda)) return;   // paired itself on a reconnect: no slot; connect_to() closes it once
                                   // esp_hidh_dev_open() returns (it still subscribes to reports after this)
    LOCK();
    slot_t *s = slot_of(NULL);
    if (!s) {
        UNLOCK();
        ESP_LOGW(TAG, "too many devices, closing " BDA_FMT, BDA_ARG(bda));
        esp_hidh_dev_close(dev);
        return;
    }
    memset(s, 0, sizeof *s);
    s->dev = dev;
    s->battery = -1;
    memcpy(s->bda, bda, 6);
    snprintf(s->name, sizeof s->name, "%s", name && *name ? name : "BLE device");

    size_t n_maps = 0;
    esp_hid_raw_report_map_t *maps = NULL;
    if (esp_hidh_dev_report_maps_get(dev, &n_maps, &maps) == ESP_OK) {
        for (size_t i = 0; i < n_maps && i < MAX_MAPS; i++) {
            hidp_map_t *m = calloc(1, sizeof *m);
            if (!m) break;
            if (!hidp_parse(maps[i].data, maps[i].len, m)) ESP_LOGW(TAG, "report map %u malformed", (unsigned)i);
            s->map[s->n_maps++] = m;
            s->kbd |= hidp_has_keyboard(m);
            s->mouse |= hidp_has_mouse(m);
        }
    }
    esp_hid_usage_t usage = esp_hidh_dev_usage_get(dev);
    if (!s->kbd && !s->mouse) {   // no usable map: fall back to what esp_hidh detected (boot formats)
        s->kbd = usage & ESP_HID_USAGE_KEYBOARD;
        s->mouse = usage & ESP_HID_USAGE_MOUSE;
    }
    snprintf(s_msg, sizeof s_msg, "connected %.16s", s->name);
    for (int i = 0; i < s_n_bonds && i < MAX_BONDS; i++)          // keep the screen's bond list current
        if (!memcmp(s_bonds[i], bda, 6)) {
            snprintf(s_bond_info[i].name, sizeof s_bond_info[i].name, "%s", s->name);
            s_bond_info[i].kind = (uint8_t)((s->kbd ? 1 : 0) | (s->mouse ? 2 : 0));
        }
    char name_copy[20];
    bool kbd = s->kbd, mouse = s->mouse;
    snprintf(name_copy, sizeof name_copy, "%s", s->name);
    UNLOCK();
    uint32_t used = bond_info_save(bda, name_copy, kbd, mouse);
    LOCK();
    for (int i = 0; i < s_n_bonds && i < MAX_BONDS; i++)
        if (!memcmp(s_bonds[i], bda, 6)) s_bond_info[i].last_used = used;
    UNLOCK();

    printf("BT connected " BDA_FMT " \"%s\" kbd=%d mouse=%d maps=%u\n", BDA_ARG(bda), s->name, s->kbd, s->mouse,
           (unsigned)n_maps);
    for (size_t i = 0; i < n_maps; i++) {
        char label[24];
        snprintf(label, sizeof label, "report map %u:\n  ", (unsigned)i);
        print_hex(label, maps[i].data, maps[i].len);
    }
    esp_hidh_dev_dump(dev, stdout);
}

static void on_input(esp_hidh_dev_t *dev, esp_hid_usage_t usage, uint8_t map_index, uint16_t report_id,
                     const uint8_t *data, uint16_t len)
{
    if (s_log_reports) {
        char label[40];
        snprintf(label, sizeof label, "in map%u id%u %s:", map_index, report_id, esp_hid_usage_str(usage));
        print_hex(label, data, len);
    }
    LOCK();
    slot_t *s = slot_of(dev);
    if (!s) { UNLOCK(); return; }
    s->last_input_us = now_us();
    hidp_kbd_t k;
    hidp_mouse_t m;
    hidp_extra_t ex;
    int got = 0;
    if (map_index < s->n_maps)
        got = hidp_decode_ex(s->map[map_index], (uint8_t)report_id, data, len, &k, &m, &ex);
    if (!got && usage == ESP_HID_USAGE_KEYBOARD && len >= 8) {          // boot keyboard layout
        k.mods = data[0];
        memcpy(k.keys, data + 2, 6);
        got = HIDP_GOT_KBD;
    } else if (!got && usage == ESP_HID_USAGE_MOUSE && len >= 3) {      // boot mouse layout
        m = (hidp_mouse_t){ .buttons = data[0], .x = (int8_t)data[1], .y = (int8_t)data[2],
                            .wheel = len >= 4 ? (int8_t)data[3] : 0 };
        got = HIDP_GOT_MOUSE;
    }
    if (got & HIDP_GOT_KBD) { s->keys = k; push_keyboard(); }
    if (got & HIDP_GOT_MOUSE) { s->buttons = m.buttons; push_mouse(&m); }
    if (got & HIDP_GOT_CONSUMER) s->consumer = ex.consumer;
    if (got & HIDP_GOT_SYSTEM) s->system = ex.system;
    if (got & (HIDP_GOT_CONSUMER | HIDP_GOT_SYSTEM)) push_extra();
    UNLOCK();
}

static void on_close(esp_hidh_dev_t *dev, int reason)
{
    LOCK();
    slot_t *s = slot_of(dev);
    if (s) {
        printf("BT disconnected \"%s\" reason 0x%x\n", s->name, reason);
        snprintf(s_msg, sizeof s_msg, "lost %.20s", s->name);
        for (int i = 0; i < s->n_maps; i++) free(s->map[i]);
        memset(s, 0, sizeof *s);           // drops its keys/buttons...
        push_keyboard();                   // ...so nothing stays stuck down on the PC
        push_mouse(NULL);
        push_extra();
    }
    UNLOCK();
    msg_t msg = { .type = MSG_CLOSED };
    xQueueSend(s_q, &msg, 0);
}

static void hidh_cb(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_hidh_event_data_t *p = event_data;
    switch ((esp_hidh_event_t)id) {
    case ESP_HIDH_OPEN_EVENT:
        if (p->open.status == ESP_OK) { mark(&s_tl.open); on_open(p->open.dev); print_timeline(); }
        else ESP_LOGW(TAG, "open failed");
        break;
    case ESP_HIDH_INPUT_EVENT: {
        int64_t t0 = lat_notify_pop(), t1 = now_us();
        if (t0) lat_add(LAT_DISPATCH, (int32_t)(t1 - t0));
        if (!s_tl.first_input) { mark(&s_tl.first_input); print_timeline(); }
        hid_lat_tag(t0, t1);
        on_input(p->input.dev, p->input.usage, p->input.map_index, p->input.report_id, p->input.data, p->input.length);
        hid_lat_tag(0, 0);
        break;
    }
    case ESP_HIDH_FEATURE_EVENT:
        lat_notify_pop();                  // keep the notify FIFO aligned
        break;
    case ESP_HIDH_BATTERY_EVENT:
        lat_notify_pop();
        LOCK();
        {
            slot_t *s = slot_of(p->battery.dev);
            if (s) {
                s->battery = p->battery.level;
                if (s->battery < 15 && !s->lowbat_warned) {      // one banner per dip below 15 %
                    s->lowbat_warned = true;
                    snprintf(s_lowbat_name, sizeof s_lowbat_name, "%s", s->name);
                    s_lowbat_level = s->battery;
                    s_lowbat_seq++;
                } else if (s->battery >= 20) {
                    s->lowbat_warned = false;
                }
            }
        }
        UNLOCK();
        break;
    case ESP_HIDH_CLOSE_EVENT:
        on_close(p->close.dev, p->close.reason);
        break;
    default:
        break;
    }
}

// ---- GAP / GATTC callbacks (Bluedroid BTC task) ----------------------------------------------
static void handle_adv(struct ble_scan_result_evt_param *r)
{
    adv_t a = { .addr_type = r->ble_addr_type, .rssi = (int8_t)r->rssi, .evt_type = r->ble_evt_type };
    memcpy(a.bda, r->bda, 6);
    uint16_t total = r->adv_data_len + r->scan_rsp_len;
    uint8_t len = 0, *d;

    if ((d = esp_ble_resolve_adv_data_by_type(r->ble_adv, total, ESP_BLE_AD_TYPE_FLAG, &len)) && len)
        a.discoverable = d[0] & 0x03;                    // limited or general discoverable
    if ((d = esp_ble_resolve_adv_data_by_type(r->ble_adv, total, ESP_BLE_AD_TYPE_APPEARANCE, &len)) && len >= 2)
        a.appearance = d[0] | d[1] << 8;
    const esp_ble_adv_data_type uuid_types[] = { ESP_BLE_AD_TYPE_16SRV_CMPL, ESP_BLE_AD_TYPE_16SRV_PART };
    for (int t = 0; t < 2; t++)
        if ((d = esp_ble_resolve_adv_data_by_type(r->ble_adv, total, uuid_types[t], &len)))
            for (int i = 0; i + 1 < len; i += 2) a.hid |= (d[i] | d[i + 1] << 8) == 0x1812;
    a.hid |= (a.appearance & 0xFFC0) == 0x03C0;          // HID appearance category
    if (!(d = esp_ble_resolve_adv_data_by_type(r->ble_adv, total, ESP_BLE_AD_TYPE_NAME_CMPL, &len)))
        d = esp_ble_resolve_adv_data_by_type(r->ble_adv, total, ESP_BLE_AD_TYPE_NAME_SHORT, &len);
    if (d) snprintf(a.name, sizeof a.name, "%.*s", len, (const char *)d);

    if (now_us() < s_list_until_us)
        printf("  " BDA_FMT " (%s) rssi %4d %s%s%s %s\n", BDA_ARG(a.bda), a.addr_type ? "random" : "public", a.rssi,
               a.hid ? "HID " : "", a.discoverable ? "pairable " : "",
               a.evt_type == ESP_BLE_EVT_CONN_DIR_ADV ? "directed " : "", a.name);

    // Only forward what the connect logic could act on (phones, beacons etc. are dropped here).
    bool connectable = a.evt_type == ESP_BLE_EVT_CONN_ADV || a.evt_type == ESP_BLE_EVT_CONN_DIR_ADV;
    bool target = s_pair_target_set && !memcmp(a.bda, s_pair_target, 6);
    if (connectable && (a.hid || target || is_bonded(a.bda) || a.evt_type == ESP_BLE_EVT_CONN_DIR_ADV)) {
        msg_t m = { .type = MSG_ADV, .adv = a };
        xQueueSend(s_q, &m, 0);
    }
}

static void gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *p)
{
    switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
        xEventGroupSetBits(s_ev, EV_SCAN_PARAMS);
        break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
        s_scanning = p->scan_start_cmpl.status == ESP_BT_STATUS_SUCCESS;
        if (!s_scanning) xEventGroupSetBits(s_ev, EV_SCAN_STOPPED);
        break;
    case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
        s_scanning = false;
        xEventGroupSetBits(s_ev, EV_SCAN_STOPPED);
        break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT:
        if (p->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) handle_adv(&p->scan_rst);
        else if (p->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
            s_scanning = false;
            xEventGroupSetBits(s_ev, EV_SCAN_STOPPED);
        }
        break;
    case ESP_GAP_BLE_KEY_EVT:                  // keys exchanged = a new pairing (bonded devices reuse theirs)
        if (reconnecting()) refuse(p->ble_security.ble_key.bd_addr, "it started pairing on a reconnect");
        break;
    case ESP_GAP_BLE_SEC_REQ_EVT:              // peer asks for encryption/pairing
        esp_ble_gap_security_rsp(p->ble_security.ble_req.bd_addr, true);
        break;
    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:        // we display, the user types it on the keyboard
        s_passkey = p->ble_security.key_notif.passkey;
        s_passkey_at_us = now_us();
        s_passkey_test = false;
        s_passkey_valid = true;
        printf("BT PASSKEY %06lu  -> type it on the keyboard, then Enter\n", (unsigned long)s_passkey);
        set_msg("type passkey + Enter");
        break;
    case ESP_GAP_BLE_NC_REQ_EVT:               // numeric comparison (not expected with display-only)
        esp_ble_confirm_reply(p->ble_security.ble_req.bd_addr, true);
        break;
    case ESP_GAP_BLE_PASSKEY_REQ_EVT:          // we have no keypad
        esp_ble_passkey_reply(p->ble_security.ble_req.bd_addr, false, 0);
        break;
    case ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT: {
        struct ble_update_conn_params_evt_param *u = &p->update_conn_params;
        if (u->status == ESP_BT_STATUS_SUCCESS) conn_params_set(u->bda, u->conn_int, u->latency, u->timeout);
        else   // e.g. the peripheral asked for parameters and the controller refused them
            printf("BT conn params update FAILED " BDA_FMT ": status 0x%x, requested interval %u-%u (x1.25 ms), "
                   "latency %u, timeout %u (x10 ms); current %u\n", BDA_ARG(u->bda), u->status, u->min_int,
                   u->max_int, u->latency, u->timeout, u->conn_int);
        break;
    }
    case ESP_GAP_BLE_AUTH_CMPL_EVT: {
        if (p->ble_security.auth_cmpl.success) mark(&s_tl.secured);
        esp_ble_auth_cmpl_t *a = &p->ble_security.auth_cmpl;
        s_passkey_valid = false;
        if (a->success) {
            printf("BT secured " BDA_FMT " (auth mode 0x%x)\n", BDA_ARG(a->bd_addr), a->auth_mode);
            set_msg("paired / encrypted");
        } else {
            printf("BT pairing FAILED " BDA_FMT " reason 0x%x\n", BDA_ARG(a->bd_addr), a->fail_reason);
            if (s_connect_is_pairing) s_last_auth_fail = a->fail_reason;   // shown when the attempt ends
            char m[28];
            snprintf(m, sizeof m, "pair failed 0x%x", a->fail_reason);
            set_msg(m);
        }
        if (reconnecting() && s_refusing) set_msg("refused unpaired device");   // bonds: connect_to()
        msg_t m = { .type = MSG_BONDS_CHANGED };
        xQueueSend(s_q, &m, 0);
        break;
    }
    default:
        break;
    }
}

static void gattc_cb(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param)
{
    // Encrypt right away: bonded devices reuse their keys, new ones start pairing. HID devices refuse to
    // send input reports over an unencrypted link.
    if (event == ESP_GATTC_NOTIFY_EVT) lat_notify_push(now_us());
    if (event == ESP_GATTC_CONNECT_EVT) {
        mark(&s_tl.link);
        esp_ble_set_encryption(param->connect.remote_bda, ESP_BLE_SEC_ENCRYPT);
        esp_gatt_conn_params_t *c = &param->connect.conn_params;
        conn_params_set(param->connect.remote_bda, c->interval, c->latency, c->timeout);
    }
    esp_hidh_gattc_event_handler(event, gattc_if, param);
}

// ---- connection manager task ------------------------------------------------------------------
// Scan duty: 60 % (30 of 50 ms) when nothing is connected, pairing or listing, so devices are found fast;
// 10 % (30 of 300 ms) as a background reconnect scan while devices are connected.
static esp_ble_scan_params_t s_scan_params = {
    .scan_type          = BLE_SCAN_TYPE_ACTIVE,          // scan responses carry the names
    .own_addr_type      = BLE_ADDR_TYPE_PUBLIC,
    .scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
    .scan_interval      = 0x50,                          // 50 ms
    .scan_window        = 0x30,                          // 30 ms
    .scan_duplicate     = BLE_SCAN_DUPLICATE_ENABLE,
};
static bool s_scan_low, s_scan_params_set;

static void set_scan_duty(bool low)
{
    s_scan_params.scan_interval = low ? 0x1E0 : 0x50;   // 300 ms : 50 ms   (units 0.625 ms)
    s_scan_params.scan_window   = 0x30;                 // 30 ms
    xEventGroupClearBits(s_ev, EV_SCAN_PARAMS);
    if (esp_ble_gap_set_scan_params(&s_scan_params) == ESP_OK)
        xEventGroupWaitBits(s_ev, EV_SCAN_PARAMS, pdTRUE, pdFALSE, pdMS_TO_TICKS(500));
    s_scan_low = low;
    s_scan_params_set = true;
}

static void stop_scan(void)
{
    if (!s_scanning) return;
    xEventGroupClearBits(s_ev, EV_SCAN_STOPPED);
    if (esp_ble_gap_stop_scanning() == ESP_OK)
        xEventGroupWaitBits(s_ev, EV_SCAN_STOPPED, pdTRUE, pdFALSE, pdMS_TO_TICKS(1000));
    s_scanning = false;
}

static int n_connected(void)
{
    int n = 0;
    LOCK();
    for (int i = 0; i < BT_MAX_DEVS; i++) n += s_slot[i].dev != NULL;
    UNLOCK();
    return n;
}

static bool is_connected(const uint8_t bda[6])
{
    bool r = false;
    LOCK();
    for (int i = 0; i < BT_MAX_DEVS; i++) r |= s_slot[i].dev && !memcmp(s_slot[i].bda, bda, 6);
    UNLOCK();
    return r;
}

static uint8_t s_fail_bda[6];
static int64_t s_fail_until_us;

static void connect_to(const adv_t *a)
{
    bool pairing = s_state == BT_PAIRING;
    stop_scan();
    LOCK();
    snprintf(s_connecting_name, sizeof s_connecting_name, "%s", a->name[0] ? a->name : "device");
    UNLOCK();
    if (!pairing) {                                      // what counts as "already bonded" for this reconnect
        refresh_bonds();
        s_n_known = s_n_bonds;
        memcpy(s_known, s_bonds, sizeof s_known);
    }
    s_refusing = false;
    s_connect_is_pairing = pairing;
    s_last_auth_fail = -1;
    if (pairing) s_pair_attempted = true;
    s_state = BT_CONNECTING;
    printf("BT connecting " BDA_FMT " \"%s\"%s\n", BDA_ARG(a->bda), a->name, pairing ? " (pairing)" : "");
    char m[28];
    snprintf(m, sizeof m, "connecting %.17s", a->name[0] ? a->name : "...");
    set_msg(m);

    // Connect at the fastest interval (7.5-15 ms) right away. Bluedroid's default initial interval is
    // much slower, and service discovery + report-map reads are dozens of round trips: measured 2.4 s
    // before this. The device can still renegotiate afterwards (HID devices usually ask for 7.5 ms).
    esp_ble_gap_set_prefer_conn_params((uint8_t *)a->bda, 6, 9, 0, 300);   // units 1.25 ms / 10 ms

    esp_hidh_dev_t *dev = esp_hidh_dev_open((uint8_t *)a->bda, ESP_HID_TRANSPORT_BLE, a->addr_type);   // blocks
    s_passkey_valid = false;
    if (!pairing && new_bonds(false)) refuse(a->bda, "it bonded on a reconnect");   // backstop for the key event
    if (s_refusing && dev) {                             // setup is over, so closing is safe now
        printf("BT closing refused " BDA_FMT "\n", BDA_ARG(a->bda));
        esp_hidh_dev_close(dev);                         // on_close() frees its slot if on_open() gave it one
        dev = NULL;                                      // report it as refused below
    }
    if (!pairing && new_bonds(true))                     // undo the bond it made (after the close above)
        vTaskDelay(pdMS_TO_TICKS(200));                  // removal is async: let refresh_bonds() below see it
    if (!dev) {
        printf("BT connect failed " BDA_FMT "\n", BDA_ARG(a->bda));
        set_msg(s_refusing ? "refused unpaired device" : "connect failed");
        memcpy(s_fail_bda, a->bda, 6);
        s_fail_until_us = now_us() + 5000000;           // don't hammer a device that refuses
        if (pairing) {
            char buf[16];
            set_result(false, s_connecting_name,
                       s_last_auth_fail >= 0 ? auth_fail_text(s_last_auth_fail, buf, sizeof buf) : "Couldn't connect");
        }
        s_state = pairing && now_us() < s_pair_until_us ? BT_PAIRING : BT_IDLE;
    } else {
        if (pairing) {
            const char *n = esp_hidh_dev_name_get(dev);
            char buf[16];
            if (s_last_auth_fail >= 0) set_result(false, s_connecting_name, auth_fail_text(s_last_auth_fail, buf, sizeof buf));
            else set_result(true, n && *n ? n : s_connecting_name, NULL);
        }
        s_state = BT_IDLE;                               // pairing done
        s_pair_target_set = false;
    }
    s_connect_is_pairing = false;
    refresh_bonds();
}

// Bluedroid keeps at most CONFIG_BT_SMP_MAX_BONDS (= MAX_BONDS) bonds and, when one more is added, deletes
// whatever sits last in its own list - usually the device that was just paired, which then works until
// it disconnects and is forgotten. So when pairing starts with every slot taken, forget the device that
// was used least recently (and is not connected) ourselves.
static char s_forgot_name[20];

static void make_room_for_pairing(void)
{
    s_forgot_name[0] = 0;
    refresh_bonds();
    if (s_n_bonds < MAX_BONDS) return;
    int victim = -1;
    for (int b = 0; b < s_n_bonds && b < MAX_BONDS; b++) {
        if (is_connected(s_bonds[b])) continue;
        if (victim < 0 || s_bond_info[b].last_used < s_bond_info[victim].last_used) victim = b;
    }
    if (victim < 0) return;   // everything connected (cannot happen with 3 links and 8 bonds)
    uint8_t bda[6];
    memcpy(bda, s_bonds[victim], 6);
    LOCK();
    snprintf(s_forgot_name, sizeof s_forgot_name, "%s", s_bond_info[victim].name);
    UNLOCK();
    printf("BT all %d slots used: forgetting least recently used \"%s\" " BDA_FMT " to make room\n", MAX_BONDS,
           s_forgot_name, BDA_ARG(bda));
    bond_info_erase(bda);
    esp_ble_remove_bond_device(bda);
    vTaskDelay(pdMS_TO_TICKS(100));
    refresh_bonds();
}

// Pairing: wait a moment after the first candidate and take the strongest signal.
static adv_t s_best;
static bool s_best_valid;
static int64_t s_best_deadline_us;

static void on_adv(const adv_t *a)
{
    if (s_state == BT_CONNECTING || is_connected(a->bda) || n_connected() >= BT_MAX_DEVS) return;
    if (!memcmp(a->bda, s_fail_bda, 6) && now_us() < s_fail_until_us) return;

    if (s_state == BT_PAIRING) {
        if (s_pair_target_set) {
            if (!memcmp(a->bda, s_pair_target, 6)) connect_to(a);
        } else if (a->hid) {
            if (!s_best_valid || a->rssi > s_best.rssi) {
                if (!s_best_valid) s_best_deadline_us = now_us() + 1500000;
                s_best = *a;
                s_best_valid = true;
            }
        }
        return;
    }
    // Reconnect: bonded address (RPAs are resolved by Bluedroid), a directed advertisement to us,
    // or a non-discoverable HID device using a private address while we have bonds.
    if (is_refused(a->bda)) return;                    // tried to pair on a reconnect (until the next pairing)
    bool rpa = a->addr_type == BLE_ADDR_TYPE_RANDOM && (a->bda[0] & 0xC0) == 0x40;
    if (is_bonded(a->bda) || (s_n_bonds && a->evt_type == ESP_BLE_EVT_CONN_DIR_ADV) ||
        (s_n_bonds && rpa && a->hid && !a->discoverable)) {
        mark(&s_tl.seen);
        connect_to(a);
    }
}

static void bt_task(void *arg)
{
    refused_load();
    refresh_bonds();
    s_state = BT_IDLE;
    mark(&s_tl.bt_ready);
    printf("BT ready, %d bonded device(s)\n", s_n_bonds);
    uint8_t sent_leds = 0xFF;
    int last_conn = -1;

    while (1) {
        msg_t m;
        if (xQueueReceive(s_q, &m, pdMS_TO_TICKS(50))) {
            switch (m.type) {
            case MSG_ADV: on_adv(&m.adv); break;
            case MSG_PAIR:
                s_best_valid = false;
                s_pair_attempted = false;
                refused_clear();                         // pairing on purpose: refused devices may pair now
                make_room_for_pairing();
                s_pair_until_us = now_us() + (int64_t)(m.arg < 0 ? -m.arg : m.arg) * 1000000;
                if (s_state != BT_CONNECTING) s_state = BT_PAIRING;
                s_code_mode = m.arg < 0;                 // negative = "pair code"
                set_iocap(s_code_mode ? ESP_IO_CAP_OUT : default_iocap());
                stop_scan();                             // restart so the duplicate filter forgets old results
                break;
            case MSG_PAIR_CANCEL:
                if (s_state == BT_PAIRING) printf("BT pairing cancelled\n");   // the browser console watches for this
                s_pair_until_us = 0;
                s_pair_target_set = false;
                if (s_state == BT_PAIRING) s_state = BT_IDLE;
                break;
            case MSG_LIST: stop_scan(); break;
            case MSG_BONDS_CHANGED: refresh_bonds(); break;
            case MSG_CLOSED: sent_leds = 0xFF; break;
            }
        }
        int64_t now = now_us();
        if (s_code_mode && s_state != BT_PAIRING && s_state != BT_CONNECTING) {   // that attempt is over
            s_code_mode = false;
            set_iocap(default_iocap());
        }
        if (!s_tl.usb && usb_mounted()) mark(&s_tl.usb);
        if (s_state == BT_PAIRING && s_best_valid && now >= s_best_deadline_us) {
            adv_t best = s_best;
            s_best_valid = false;
            connect_to(&best);
        }
        if (s_state == BT_PAIRING && now >= s_pair_until_us) {
            s_state = BT_IDLE;
            s_pair_target_set = false;
            set_msg("pairing timed out");
            printf("BT pairing timed out\n");
            if (!s_pair_attempted) set_result(false, NULL, "No device found");
        }

        // Host lock LEDs -> every keyboard that has an LED output report (also right after it connects).
        int conn = n_connected();
        if (conn != last_conn) { last_conn = conn; sent_leds = 0xFF; }
        uint8_t leds = hid_kbd_leds();
        if (leds != sent_leds && conn) {
            sent_leds = leds;
            for (int i = 0; i < BT_MAX_DEVS; i++) {
                uint8_t buf[8], rid = 0;
                size_t n = 0, map_index = 0;
                esp_hidh_dev_t *dev = NULL;
                LOCK();
                if (s_slot[i].dev) {
                    for (map_index = 0; map_index < s_slot[i].n_maps && !n; map_index++)
                        n = hidp_build_leds(s_slot[i].map[map_index], leds, &rid, buf, sizeof buf);
                    dev = s_slot[i].dev;
                }
                UNLOCK();
                if (dev && n) esp_hidh_dev_output_set(dev, map_index - 1, rid, buf, n);
            }
        }

        bool want = s_state == BT_PAIRING || now < s_list_until_us ||
                    (!s_bgscan_off && s_n_bonds > conn && conn < BT_MAX_DEVS);
        if (s_state == BT_CONNECTING) want = false;
        // Only a reconnect scan while something is connected -> low duty, so the radio stays free for the
        // connected devices (60 % scanning caused half-second stalls on a Logitech M650).
        bool low = conn > 0 && s_state == BT_IDLE && now >= s_list_until_us;
        if (want && s_scanning && low != s_scan_low) stop_scan();   // restart with the other duty cycle
        if (want && !s_scanning) {
            if (low != s_scan_low || !s_scan_params_set) set_scan_duty(low);
            xEventGroupClearBits(s_ev, EV_SCAN_STOPPED);
            if (esp_ble_gap_start_scanning(SCAN_SECS) == ESP_OK) s_scanning = true;
        } else if (!want && s_scanning) {
            stop_scan();
        }
    }
}

// ---- public API ---------------------------------------------------------------------------------
esp_err_t bt_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_q = xQueueCreate(16, sizeof(msg_t));
    s_ev = xEventGroupCreate();
    if (!s_lock || !s_q || !s_ev) return ESP_ERR_NO_MEM;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err) { ESP_LOGE(TAG, "nvs: %s", esp_err_to_name(err)); return err; }

    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#define TRY(x) do { if ((err = (x)) != ESP_OK) { ESP_LOGE(TAG, "%s: %s", #x, esp_err_to_name(err)); return err; } } while (0)
    TRY(esp_bt_controller_init(&cfg));
    TRY(esp_bt_controller_enable(ESP_BT_MODE_BLE));
    TRY(esp_bluedroid_init());
    TRY(esp_bluedroid_enable());
    TRY(esp_ble_gap_register_callback(gap_cb));
    TRY(esp_ble_gattc_register_callback(gattc_cb));

    // Security: we can only *display* (LCD), so keyboards get passkey entry (type the code shown),
    // devices without input (mice) fall back to Just Works. Bond so reconnects are automatic.
    esp_ble_auth_req_t auth = ESP_LE_AUTH_REQ_SC_MITM_BOND;
    esp_ble_io_cap_t iocap = default_iocap();
    uint8_t key_size = 16, keys = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, 1);
    esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, 1);
    esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size, 1);
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &keys, 1);
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &keys, 1);
    TRY(esp_ble_gap_set_scan_params(&s_scan_params));

    esp_hidh_config_t hcfg = { .callback = hidh_cb, .event_stack_size = 6144, .callback_arg = NULL };
    TRY(esp_hidh_init(&hcfg));
#undef TRY
    if (xTaskCreate(bt_task, "bt", 6144, NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void bt_get_status(bt_status_t *st)
{
    memset(st, 0, sizeof *st);
    st->state = s_state;
    st->scanning = s_scanning;
    st->passkey_valid = s_passkey_valid;
    st->passkey = s_passkey;
    if (st->passkey_valid) {
        int64_t left_us = s_passkey_at_us + (int64_t)PASSKEY_SECS * 1000000 - now_us();
        st->passkey_secs_left = left_us > 0 ? (int)(left_us / 1000000) + 1 : 0;
        if (s_passkey_test && left_us <= 0) s_passkey_valid = st->passkey_valid = false;
    }
    st->n_bonds = s_n_bonds;
    int64_t left = s_pair_until_us - now_us();
    st->pair_secs_left = s_state == BT_PAIRING && left > 0 ? (int)(left / 1000000) + 1 : 0;
    if (!s_lock) return;
    LOCK();
    for (int i = 0; i < BT_MAX_DEVS; i++) {
        if (!s_slot[i].dev) continue;
        int k = st->n_conn++;
        snprintf(st->dev[k].name, sizeof st->dev[k].name, "%s", s_slot[i].name);
        st->dev[k].kbd = s_slot[i].kbd;
        st->dev[k].mouse = s_slot[i].mouse;
        st->dev[k].battery = s_slot[i].battery;
    }
    snprintf(st->msg, sizeof st->msg, "%s", s_msg);

    // screen list: connected devices first, then bonded ones that are not connected
    int64_t now = now_us();
    const int max = sizeof st->list / sizeof st->list[0];
    for (int i = 0; i < BT_MAX_DEVS && st->n_list < max; i++) {
        if (!s_slot[i].dev) continue;
        typeof(st->list[0]) *d = &st->list[st->n_list++];
        snprintf(d->name, sizeof d->name, "%s", s_slot[i].name);
        memcpy(d->bda, s_slot[i].bda, 6);
        d->kbd = s_slot[i].kbd;
        d->mouse = s_slot[i].mouse;
        d->connected = true;
        d->active = s_slot[i].last_input_us && now - s_slot[i].last_input_us < 150000;
        d->battery = s_slot[i].battery;
    }
    for (int b = 0; b < s_n_bonds && b < MAX_BONDS && st->n_list < max; b++) {
        bool conn = false;
        for (int i = 0; i < BT_MAX_DEVS; i++) conn |= s_slot[i].dev && !memcmp(s_slot[i].bda, s_bonds[b], 6);
        if (conn) continue;
        typeof(st->list[0]) *d = &st->list[st->n_list++];
        snprintf(d->name, sizeof d->name, "%s", s_bond_info[b].name);
        memcpy(d->bda, s_bonds[b], 6);
        d->kbd = s_bond_info[b].kind & 1;
        d->mouse = s_bond_info[b].kind & 2;
        d->battery = -1;
    }
    st->pairing_connect = s_state == BT_CONNECTING && s_connect_is_pairing;
    snprintf(st->forgot_name, sizeof st->forgot_name, "%s", s_forgot_name);
    snprintf(st->connecting_name, sizeof st->connecting_name, "%s", s_connecting_name);
    st->result_seq = s_result_seq;
    st->result_ok = s_result_ok;
    snprintf(st->result_name, sizeof st->result_name, "%s", s_result_name);
    snprintf(st->result_msg, sizeof st->result_msg, "%s", s_result_msg);
    st->lowbat_seq = s_lowbat_seq;
    snprintf(st->lowbat_name, sizeof st->lowbat_name, "%s", s_lowbat_name);
    st->lowbat_level = s_lowbat_level;
    UNLOCK();
}

void bt_pair_code(const char *addr, int seconds)
{
    bt_pair(addr, -seconds);
}

void bt_pair(const char *addr, int seconds)       // seconds < 0: with a code (bt_pair_code)
{
    bool code = seconds < 0;
    if (code) seconds = -seconds;
    if (s_state == BT_OFF) { printf("BT is off\n"); return; }
    s_pair_target_set = parse_bda(addr, s_pair_target);
    if (addr && *addr && !s_pair_target_set) { printf("bad address, use aa:bb:cc:dd:ee:ff\n"); return; }
    msg_t m = { .type = MSG_PAIR, .arg = code ? -seconds : seconds };
    xQueueSend(s_q, &m, 0);
    printf("BT pairing for %d s%s: put the keyboard/mouse in pairing mode%s\n", seconds,
           code ? " with a code" : "", s_pair_target_set ? " (only the given address)" : "");
    set_msg("pairing mode");
}

void bt_pair_cancel(void)
{
    if (s_state == BT_OFF) return;
    msg_t m = { .type = MSG_PAIR_CANCEL };
    xQueueSend(s_q, &m, 0);
}

void bt_scan_list(int seconds)
{
    if (s_state == BT_OFF) { printf("BT is off\n"); return; }
    printf("BT listing advertisers for %d s:\n", seconds);
    s_list_until_us = now_us() + (int64_t)seconds * 1000000;
    msg_t m = { .type = MSG_LIST };
    xQueueSend(s_q, &m, 0);
}

int bt_unpair(const char *addr)
{
    if (s_state == BT_OFF) { printf("BT is off\n"); return 0; }
    uint8_t bda[6];
    bool all = !addr || !*addr || !strcmp(addr, "all");
    if (!all && !parse_bda(addr, bda)) { printf("bad address, use aa:bb:cc:dd:ee:ff or all\n"); return 0; }
    int removed = 0;
    for (int i = s_n_bonds - 1; i >= 0; i--) {
        if (!all && memcmp(s_bonds[i], bda, 6)) continue;
        bond_info_erase(s_bonds[i]);
        if (esp_ble_remove_bond_device(s_bonds[i]) == ESP_OK) removed++;   // also disconnects it
    }
    if (all) refused_clear();                  // "forget all" leaves nothing behind (e.g. before passing it on)
    vTaskDelay(pdMS_TO_TICKS(200));
    msg_t m = { .type = MSG_BONDS_CHANGED };
    xQueueSend(s_q, &m, 0);
    printf("BT removed %d bond(s)\n", removed);
    return removed;
}

void bt_print_status(void)
{
    static const char *names[] = { "off", "idle", "pairing", "connecting" };
    bt_status_t st;
    bt_get_status(&st);
    printf("BT %s%s, %d connected, %d bonded, last: %s\n", names[st.state], st.scanning ? (s_scan_low ? " (scanning 10%)" : " (scanning 60%)") : "",
           st.n_conn, st.n_bonds, st.msg);
    LOCK();
    for (int i = 0; i < BT_MAX_DEVS; i++) {
        slot_t *s = &s_slot[i];
        if (!s->dev) continue;
        char cp[48];
        printf("  connected: \"%s\"%s%s battery %d%%%s\n", s->name, s->kbd ? " keyboard" : "",
               s->mouse ? " mouse" : "", s->battery, conn_params_str(s->bda, cp, sizeof cp));
    }
    UNLOCK();
    for (int i = 0; i < st.n_list; i++)       // names from NVS, so "unpair <addr>" can pick the right one
        printf("  bonded: " BDA_FMT " \"%s\"%s%s%s\n", BDA_ARG(st.list[i].bda), st.list[i].name,
               st.list[i].kbd ? " keyboard" : "", st.list[i].mouse ? " mouse" : "",
               st.list[i].connected ? " (connected)" : "");
    for (int i = 0; i < s_ref.n; i++)
        printf("  refused: " BDA_FMT " (paired itself on a reconnect; ignored until the next pairing)\n",
               BDA_ARG(s_ref.bda[i]));
    print_timeline();
}

void bt_set_report_log(bool on) { s_log_reports = on; }

void bt_set_bgscan(bool on)
{
    s_bgscan_off = !on;
    printf("background reconnect scanning %s\n", on ? "on" : "OFF");
}

// Diagnostics: ask the controller for specific connection parameters on one link.
// Result arrives as ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT ("BT conn params ..." or "... FAILED").
void bt_conn_update(const char *addr, int min_int, int max_int, int latency, int timeout)
{
    esp_ble_conn_update_params_t p = { .min_int = min_int, .max_int = max_int, .latency = latency, .timeout = timeout };
    if (!parse_bda(addr, p.bda)) { printf("bad address\n"); return; }
    esp_err_t err = esp_ble_gap_update_conn_params(&p);
    printf("conn update " BDA_FMT " %d-%d lat %d to %d: %s\n", BDA_ARG(p.bda), min_int, max_int, latency, timeout,
           esp_err_to_name(err));
}

void bt_print_latency(void)
{
    lat_print();
    print_timeline();
}

// Console "uitest": show the pairing-result / low-battery screens without the real event.
void bt_ui_test_result(bool ok, const char *text)
{
    set_result(ok, ok ? text : NULL, ok ? NULL : text);
}

void bt_ui_test_passkey(void)
{
    s_passkey = 123456;
    s_passkey_at_us = now_us();
    s_passkey_test = true;
    s_passkey_valid = true;
}

void bt_ui_test_lowbat(const char *name, int level)
{
    LOCK();
    snprintf(s_lowbat_name, sizeof s_lowbat_name, "%s", name);
    s_lowbat_level = level;
    s_lowbat_seq++;
    UNLOCK();
}

bool bt_forget(const uint8_t bda[6])
{
    if (s_state == BT_OFF) return false;
    bool bonded = is_bonded(bda);
    bond_info_erase(bda);
    esp_err_t err = esp_ble_remove_bond_device((uint8_t *)bda);   // also disconnects it
    printf("BT forgot " BDA_FMT " (%s)\n", BDA_ARG(bda), esp_err_to_name(err));
    vTaskDelay(pdMS_TO_TICKS(200));
    msg_t m = { .type = MSG_BONDS_CHANGED };
    xQueueSend(s_q, &m, 0);
    return bonded && err == ESP_OK;
}

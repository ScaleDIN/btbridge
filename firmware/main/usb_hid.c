#include "usb_hid.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"
#include "tusb_console.h"
#include "esp_timer.h"
#include "lat.h"

// ---- Interfaces & endpoints ------------------------------------------------------------
// Keyboard first: some BIOS USB stacks only look at the first boot interface(s).
enum { ITF_KBD = 0, ITF_MOUSE, ITF_CDC_CTRL, ITF_CDC_DATA, ITF_TOTAL };
#define EP_KBD_IN     0x81
#define EP_MOUSE_IN   0x82
#define EP_CDC_NOTIF  0x83
#define EP_CDC_OUT    0x04
#define EP_CDC_IN     0x84

enum { STR_LANG = 0, STR_MANUF, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_KBD, STR_MOUSE, STR_COUNT };
static const char *s_strings[STR_COUNT] = {
    [STR_LANG]    = (const char[]){ 0x09, 0x04 },   // English (US)
    [STR_MANUF]   = "BTBridge",
    [STR_PRODUCT] = "BTBridge HID",
    [STR_SERIAL]  = "000001",
    [STR_CDC]     = "BTBridge console",
    [STR_KBD]     = "BTBridge keyboard",
    [STR_MOUSE]   = "BTBridge mouse",
};

// Keyboard: boot-compatible, no report IDs (identical in boot and report protocol) — the BIOS path.
// Mouse interface: also carries media keys and system control as extra report IDs. That needs no
// extra USB endpoint (the S3 has only 5 IN endpoints and CDC + 2 HID already use 4). In boot protocol
// (BIOS) only the plain 3-byte mouse report is sent; media/system keys are skipped there.
enum { RID_MOUSE = 1, RID_CONSUMER = 2, RID_SYSTEM = 3 };
static const uint8_t s_kbd_report_desc[]   = { TUD_HID_REPORT_DESC_KEYBOARD() };
static const uint8_t s_mouse_report_desc[] = {
    TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(RID_MOUSE)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(RID_CONSUMER)),
    TUD_HID_REPORT_DESC_SYSTEM_CONTROL(HID_REPORT_ID(RID_SYSTEM)),
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + 2 * TUD_HID_DESC_LEN + TUD_CDC_DESC_LEN)
static const uint8_t s_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_HID_DESCRIPTOR(ITF_KBD, STR_KBD, HID_ITF_PROTOCOL_KEYBOARD, sizeof(s_kbd_report_desc), EP_KBD_IN, 8, 1),
    TUD_HID_DESCRIPTOR(ITF_MOUSE, STR_MOUSE, HID_ITF_PROTOCOL_MOUSE, sizeof(s_mouse_report_desc), EP_MOUSE_IN, 8, 1),
    TUD_CDC_DESCRIPTOR(ITF_CDC_CTRL, STR_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64),
};

// HID instance numbers follow the order of HID interfaces in the config descriptor.
#define HID_INST_KBD   0
#define HID_INST_MOUSE 1

static usb_baud_cb_t s_on_baud;
static volatile uint8_t s_leds;

// ---- latency tagging (see lat.h) -------------------------------------------------------------
static volatile int64_t s_tag_t0, s_tag_t1;          // set by the BLE side around one forwarded report
static volatile bool s_tag_converted;                 // "convert" sample already taken for this tag
static volatile int64_t s_fly_t0[2], s_fly_tq[2];    // report in flight per HID instance

void hid_lat_tag(int64_t t0, int64_t t1)
{
    s_tag_t0 = t0;
    s_tag_t1 = t1;
    s_tag_converted = false;
}

static void lat_queued(uint8_t inst)
{
    if (!s_tag_t0) return;
    int64_t now = esp_timer_get_time();
    if (!s_tag_converted) { lat_add(LAT_CONVERT, (int32_t)(now - s_tag_t1)); s_tag_converted = true; }
    s_fly_tq[inst] = now;                             // split reports: the last chunk's completion counts
    s_fly_t0[inst] = s_tag_t0;
}

// Host ACKed an IN report (TinyUSB task).
void tud_hid_report_complete_cb(uint8_t instance, uint8_t const *report, uint16_t len)
{
    if (instance > 1 || !s_fly_t0[instance]) return;
    int64_t now = esp_timer_get_time();
    lat_add(LAT_USB, (int32_t)(now - s_fly_tq[instance]));
    lat_add(LAT_TOTAL, (int32_t)(now - s_fly_t0[instance]));
    s_fly_t0[instance] = 0;
}

// ---- USB event log (console "usblog") ------------------------------------------------------
// Evidence for BIOS tests, kept in RAM: survives a PC warm reboot as long as USB power stays on.
// Written from the TinyUSB task and callers of hid_*_send; no printing here.
enum { EV_MOUNT, EV_UNMOUNT, EV_SUSPEND, EV_RESUME, EV_PROTOCOL, EV_FIRST_BOOT_REPORT, EV_BOOT_LEDS };
typedef struct { int64_t t; uint8_t type, a, b; } usb_ev_t;
#define USB_EV_N 32
static usb_ev_t s_ev[USB_EV_N];
static uint32_t s_ev_count;
static uint32_t s_boot_reports[2];       // reports sent while the host used boot protocol (kbd, mouse)
static bool s_boot_seen[2];
static portMUX_TYPE s_ev_mux = portMUX_INITIALIZER_UNLOCKED;

static void ev(uint8_t type, uint8_t a, uint8_t b)
{
    portENTER_CRITICAL_SAFE(&s_ev_mux);
    s_ev[s_ev_count % USB_EV_N] = (usb_ev_t){ esp_timer_get_time(), type, a, b };
    s_ev_count++;
    portEXIT_CRITICAL_SAFE(&s_ev_mux);
}

static void boot_report_sent(uint8_t inst)
{
    s_boot_reports[inst]++;
    if (!s_boot_seen[inst]) { s_boot_seen[inst] = true; ev(EV_FIRST_BOOT_REPORT, inst, 0); }
}

void tud_suspend_cb(bool remote_wakeup_en) { ev(EV_SUSPEND, remote_wakeup_en, 0); }
void tud_resume_cb(void) { ev(EV_RESUME, 0, 0); }
void tud_hid_set_protocol_cb(uint8_t instance, uint8_t protocol)
{
    ev(EV_PROTOCOL, instance, protocol);
    if (protocol == HID_PROTOCOL_BOOT && instance < 2) s_boot_seen[instance] = false;   // log the next first one
}

void usb_log_poll(void)   // called every 50 ms by the main loop: mount/unmount have no free callbacks
{
    static bool mounted;
    bool m = tud_mounted();
    if (m != mounted) { mounted = m; ev(m ? EV_MOUNT : EV_UNMOUNT, 0, 0); }
}

void usb_log_print(void)
{
    static const char *names[] = { "mounted (enumerated by host)", "unmounted / bus reset", "suspended",
                                   "resumed", "SET_PROTOCOL", "first report in BOOT protocol",
                                   "LED report in boot protocol" };
    uint32_t n = s_ev_count, first = n > USB_EV_N ? n - USB_EV_N : 0;
    printf("USB events since power-on (s), newest last%s:\n", first ? " (older ones dropped)" : "");
    for (uint32_t i = first; i < n; i++) {
        usb_ev_t e = s_ev[i % USB_EV_N];
        printf("  %8.3f  %s", e.t / 1e6, names[e.type]);
        if (e.type == EV_PROTOCOL)
            printf(" %s -> %s", e.a == HID_INST_KBD ? "keyboard" : "mouse", e.b == HID_PROTOCOL_BOOT ? "BOOT" : "report");
        else if (e.type == EV_FIRST_BOOT_REPORT) printf(" (%s)", e.a == HID_INST_KBD ? "keyboard" : "mouse");
        else if (e.type == EV_BOOT_LEDS) printf(" 0x%02x", e.a);
        else if (e.type == EV_SUSPEND) printf("%s", e.a ? " (remote wakeup allowed)" : "");
        printf("\n");
    }
    printf("reports sent in boot protocol: keyboard %lu, mouse %lu; now kbd=%s mouse=%s, mounted=%d\n",
           (unsigned long)s_boot_reports[0], (unsigned long)s_boot_reports[1], hid_kbd_is_boot() ? "BOOT" : "report",
           hid_mouse_is_boot() ? "BOOT" : "report", tud_mounted());
}

// ---- TinyUSB HID callbacks ---------------------------------------------------------------
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    return instance == HID_INST_KBD ? s_kbd_report_desc : s_mouse_report_desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    return 0;   // STALL: hosts poll the interrupt endpoint instead
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    // Lock LEDs arrive as an OUTPUT report on the keyboard (via SET_REPORT or the OUT path).
    if (instance == HID_INST_KBD && bufsize >= 1 &&
        (report_type == HID_REPORT_TYPE_OUTPUT || report_type == HID_REPORT_TYPE_INVALID)) {
        if (hid_kbd_is_boot() && buffer[0] != s_leds) ev(EV_BOOT_LEDS, buffer[0], 0);
        s_leds = buffer[0];
    }
}

// ---- Console input ----------------------------------------------------------------------
// Received bytes are taken out of TinyUSB only here, in TinyUSB's own task. Reading the CDC FIFO from another
// task (stdin did) can start the next OUT transfer into the endpoint buffer while TinyUSB is still copying the
// last packet out of it: harmless for typing, but it corrupted a streamed firmware update (1.2.0 development).
// The update's window (4 lines in flight, firmware/main/ota.c) stays far below this buffer; if it ever fills,
// the rest is dropped (the console then sees a broken line) rather than stalling USB.
#define CONSOLE_RX_BUF 16384
static StreamBufferHandle_t s_rx;

static void rx_cb(int itf, cdcacm_event_t *event)
{
    uint8_t buf[64];
    size_t n = 0;
    while (tinyusb_cdcacm_read(itf, buf, sizeof buf, &n) == ESP_OK && n) {
        if (s_rx) xStreamBufferSend(s_rx, buf, n, 0);
    }
}

size_t usb_console_read(void *buf, size_t max, uint32_t wait_ms)
{
    return s_rx ? xStreamBufferReceive(s_rx, buf, max, pdMS_TO_TICKS(wait_ms)) : 0;
}

static void line_coding_cb(int itf, cdcacm_event_t *event)
{
    if (s_on_baud) s_on_baud(event->line_coding_changed_data.p_line_coding->bit_rate);
}

// ---- API ---------------------------------------------------------------------------------
void usb_init(usb_baud_cb_t on_baud)
{
    s_on_baud = on_baud;
    s_rx = xStreamBufferCreate(CONSOLE_RX_BUF, 1);
    const tinyusb_config_t cfg = {
        .device_descriptor = NULL,                 // Kconfig default (Espressif VID, IAD class)
        .string_descriptor = s_strings,
        .string_descriptor_count = STR_COUNT,
        .external_phy = false,
        .configuration_descriptor = s_config_desc,
    };
    ESP_ERROR_CHECK(tinyusb_driver_install(&cfg));
    tinyusb_config_cdcacm_t acm = {
        .usb_dev = TINYUSB_USBDEV_0,
        .cdc_port = TINYUSB_CDC_ACM_0,
        .rx_unread_buf_sz = 64,
        .callback_rx = rx_cb,
        .callback_line_coding_changed = line_coding_cb,
    };
    ESP_ERROR_CHECK(tusb_cdc_acm_init(&acm));
    esp_tusb_init_console(TINYUSB_CDC_ACM_0);   // stdout/stderr -> CDC (input: usb_console_read)
}

bool usb_mounted(void)   { return tud_mounted(); }
bool usb_suspended(void) { return tud_suspended(); }
uint8_t hid_kbd_leds(void) { return s_leds; }
bool hid_kbd_is_boot(void)   { return tud_hid_n_get_protocol(HID_INST_KBD) == HID_PROTOCOL_BOOT; }
bool hid_mouse_is_boot(void) { return tud_hid_n_get_protocol(HID_INST_MOUSE) == HID_PROTOCOL_BOOT; }

static bool wait_ready(uint8_t inst)
{
    if (tud_suspended()) tud_remote_wakeup();
    for (int i = 0; i < 50 && !tud_hid_n_ready(inst); i++) vTaskDelay(pdMS_TO_TICKS(1));
    return tud_hid_n_ready(inst);
}

bool hid_kbd_send(uint8_t modifiers, const uint8_t keys[6])
{
    if (!tud_mounted() || !wait_ready(HID_INST_KBD)) return false;
    bool ok = tud_hid_n_keyboard_report(HID_INST_KBD, 0, modifiers, keys);
    if (ok && hid_kbd_is_boot()) boot_report_sent(HID_INST_KBD);
    if (ok) lat_queued(HID_INST_KBD);
    return ok;
}

void hid_kbd_tap(uint8_t usage, uint8_t modifiers)
{
    uint8_t keys[6] = { usage };
    hid_kbd_send(modifiers, keys);
    vTaskDelay(pdMS_TO_TICKS(30));
    hid_kbd_send(0, NULL);
}

bool hid_mouse_send(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan)
{
    if (!tud_mounted() || !wait_ready(HID_INST_MOUSE)) return false;
    bool ok;
    if (hid_mouse_is_boot()) {
        uint8_t r[3] = { buttons, (uint8_t)dx, (uint8_t)dy };   // boot mouse: exactly 3 bytes
        ok = tud_hid_n_report(HID_INST_MOUSE, 0, r, sizeof r);
        if (ok) boot_report_sent(HID_INST_MOUSE);
    } else {
        ok = tud_hid_n_mouse_report(HID_INST_MOUSE, RID_MOUSE, buttons, dx, dy, wheel, pan);
    }
    if (ok) lat_queued(HID_INST_MOUSE);
    return ok;
}

bool hid_consumer_send(uint16_t usage)
{
    if (!tud_mounted() || hid_mouse_is_boot() || !wait_ready(HID_INST_MOUSE)) return false;
    bool ok = tud_hid_n_report(HID_INST_MOUSE, RID_CONSUMER, &usage, sizeof usage);   // little-endian 16-bit
    if (ok) lat_queued(HID_INST_MOUSE);
    return ok;
}

bool hid_system_send(uint8_t code)
{
    if (!tud_mounted() || hid_mouse_is_boot() || !wait_ready(HID_INST_MOUSE)) return false;
    bool ok = tud_hid_n_report(HID_INST_MOUSE, RID_SYSTEM, &code, 1);
    if (ok) lat_queued(HID_INST_MOUSE);
    return ok;
}

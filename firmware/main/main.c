// BTBridge stage 2: BLE keyboards/mice -> USB boot keyboard + mouse (BIOS-compatible),
// on top of the remote-flashable base.
//  - USB composite: HID boot keyboard (itf 0) + HID boot mouse (itf 1) + CDC console (itf 2-3).
//  - BLE HID host (bt_hid.c): tap the button (or console "pair") to pair; bonded devices reconnect by themselves.
//  - Open the CDC port at 1200 baud  -> reboot into ROM download mode (tools/flash.py does this).
//  - Button: 3 taps, then hold 1.5 s -> same, when you are physically there. Other gestures: see
//    "Button gestures" below.
//  - Custom bootloader drops to ROM download mode after 3 crash/hang boots (see rescue_hook.c).
//  - Main loop is watched by the task WDT, so a hang becomes a reboot instead of a dead dongle.

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_idf_version.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"
#include "rescue.h"
#include "crashlog.h"
#include "board.h"
#include "usb_hid.h"
#include "bt_hid.h"
#include "lat.h"
#include "ui.h"
#include "ota.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "btbridge";
static TaskHandle_t s_rescue_task;
static volatile bool s_lcd_hold;   // console diagnostics own the screen

// ---- persistent settings (NVS namespace "btbridge") -----------------------------------------
// Everything here is best-effort: a missing/broken NVS just means defaults, never a failed boot.
#define NVS_NS       "btbridge"
#define KEY_ROTATE   "rot180"

static void settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();               // only bonds/settings live here; better than no NVS at all
        err = nvs_flash_init();
    }
    nvs_handle_t h;
    uint8_t v;
    if (err == ESP_OK && nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, KEY_ROTATE, &v) == ESP_OK) lcd_set_rotate180(v != 0);
        nvs_close(h);
    }
}

static bool settings_save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, key, v) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

// Called from the TinyUSB task: only notify, never block or print.
static void on_baud(uint32_t baud)
{
    if (baud == 1200 && s_rescue_task) xTaskNotifyGive(s_rescue_task);   // "1200 bps touch"
}

// Dedicated, high-priority and stdio-free. Triggers on the callback *or* by polling the current
// line coding, so it works even if the main loop is busy/stuck or a callback is missed.
static void rescue_task(void *arg)
{
    while (1) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20))) break;
        cdc_line_coding_t lc;
        tud_cdc_n_get_line_coding(0, &lc);
        if (tud_mounted() && lc.bit_rate == 1200) break;
    }
    // Let the host finish the open/close it is in the middle of, then detach cleanly.
    vTaskDelay(pdMS_TO_TICKS(500));
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(300));
    rescue_reboot_to_download();
}

// Line console on the CDC port (testing without Bluetooth, hardware poking):
//   key <usage-hex> [mod-hex]   tap one key (e.g. "key 47" = Scroll Lock)
//   mouse <dx> <dy> [buttons]   move / click once
//   media <usage-hex>           tap one media key (e.g. "media e9" = Volume Up, "media cd" = Play/Pause)
//   status                      one status line
//   bt                          Bluetooth state, connected + bonded devices
//   pair [aa:bb:cc:dd:ee:ff]    pairing mode for 60 s (strongest HID advertiser, or that address)
//   pair code [addr]            same, but keyboards get a code even on a board without a screen (shown here)
//   pair stop                   end pairing mode (= tapping the button while pairing)
//   unpair <addr|all>           forget bonds
//   scan [secs]                 list BLE advertisers (default 10 s)
//   btlog <0|1>                 print raw BLE input reports
//   lat [reset]                 BLE->USB latency stats + startup timeline
//   reboot                      software restart (measures reconnect time; not counted as a crash
//                               once health was confirmed, i.e. > 8 s after boot)
//   rotate [0|180]              show / set display orientation (saved, survives reboots)
//   uitest ok|fail|lowbat ...   show the pairing-result / low-battery screens (testing);
//                               uitest confirm|holdbar|flashscreen = still images of the button screens;
//                               uitest passkey = the pairing-code screen with its 30 s bar
//   diag                        everything for a bug report: version, chip, USB, Bluetooth, latency
//   crash                       the last crash since power-on: reason, task, backtrace (addr2line)
//   usblog                      USB events (mount, suspend, BIOS boot protocol) since power-on
//   bgscan <0|1>                diagnostics: background reconnect scanning off/on
//   connupd <addr> <min> <max> <lat> <to>   diagnostics: request connection parameters (1.25 ms / 10 ms units)
//   ota [begin|data|end|abort ...]   firmware update into the spare app slot (protocol: ota.c)
//   gpio <n> <0|1> | fill <r> <g> <b> | lcd
static void shot_line(const char *line) { printf("%s\n", line); }

#if CONFIG_BTBRIDGE_HEADLESS
#define BOARD_NAME "generic build, no screen"
#elif CONFIG_BTBRIDGE_TDONGLE
#define BOARD_NAME "LilyGO T-Dongle-S3 build"
#else
#define BOARD_NAME "Pocket-Dongle-S3 build"
#endif

// Console "diag": one block to paste into a bug report.
static void print_diag(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash = 0;
    esp_flash_get_physical_size(NULL, &flash);     // the chip itself, not what the image header says
    printf("=== BTBridge diagnostics ===\n");
    printf("firmware %s (%s), ESP-IDF %s\n", esp_app_get_description()->version,
           BOARD_NAME, esp_get_idf_version());
    printf("chip ESP32-S3 rev %d.%d, flash %lu MB\n", chip.revision / 100, chip.revision % 100,
           (unsigned long)(flash >> 20));
    printf("uptime %lld s, reset reason %d, unconfirmed boots %u, free heap %lu\n",
           (long long)(esp_timer_get_time() / 1000000), esp_reset_reason(), (unsigned)rescue_unconfirmed_boots(),
           (unsigned long)esp_get_free_heap_size());
    ota_print_status();
    printf("--- USB\n");
    printf("mounted=%d suspended=%d kbd=%s mouse=%s leds=0x%02x\n", usb_mounted(), usb_suspended(),
           hid_kbd_is_boot() ? "boot" : "report", hid_mouse_is_boot() ? "boot" : "report", hid_kbd_leds());
    usb_log_print();
    printf("--- Bluetooth\n");
    bt_print_status();
    printf("--- latency\n");
    bt_print_latency();
    printf("=== end ===\n");
}

// One console line, assembled across reads (a long "ota data" line arrives in many USB packets).
// Returns its length without the newline, or -1 if none is complete after waiting wait_ms.
// An over-long line comes back empty (ignored) and ends a running update (its data would be missing).
static int console_getline(char *buf, size_t size, uint32_t wait_ms)
{
    static size_t len;
    static bool overflow;
    static uint8_t in[256];
    static size_t in_n, in_pos;
    for (;;) {
        if (in_pos == in_n) {
            in_pos = 0;
            in_n = usb_console_read(in, sizeof in, wait_ms);
            if (!in_n) return -1;
        }
        int c = in[in_pos++];
        if (c == '\r' || c == '\n') {                 // "\r\n" ends a line, then an empty one
            if (overflow) ota_line_too_long();
            int n = overflow ? 0 : (int)len;
            buf[overflow ? 0 : len] = 0;
            len = 0;
            overflow = false;
            return n;
        }
        if (len + 1 < size) buf[len++] = (char)c;
        else overflow = true;
    }
}

static void console_task(void *arg)
{
    static char line[OTA_LINE_MAX];
    while (1) {
        if (console_getline(line, sizeof line, 1000) < 0) continue;
        if (line[0] == 0) continue;                    // empty line (or the second newline of a \r\n)
        if (strncmp(line, "ota", 3) == 0 && (line[3] == ' ' || line[3] == 0)) {
            ota_console(line);
            continue;
        }
        int a = 0, b = 0, c = 0;
        if (strncmp(line, "shot", 4) == 0) {            // screen contents as hex (tools: see README)
            printf("SHOT %d %d\n", LCD_W, LCD_H);
            lcd_dump(shot_line);
            printf("SHOT END\n");
            continue;
        }
        unsigned ua = 0, ub = 0;
        char arg[24] = "";
        int d = 0, e = 0;
        if (strncmp(line, "uitest", 6) == 0) {
            char t[24] = "";
            if (sscanf(line, "uitest ok %23[^\r\n]", t) == 1) bt_ui_test_result(true, t);
            else if (sscanf(line, "uitest fail %23[^\r\n]", t) == 1) bt_ui_test_result(false, t);
            else if (sscanf(line, "uitest lowbat %23s %d", t, &a) == 2) bt_ui_test_lowbat(t, a);
            else if (strncmp(line, "uitest passkey", 14) == 0) bt_ui_test_passkey();  // code screen, 30 s
            else if (strncmp(line, "uitest menu", 11) == 0) ui_forget_open();          // = holding the button
            else if (sscanf(line, "uitest tap %d", &a) == 1) ui_forget_taps(a);        // taps inside the menu
            else if (strncmp(line, "uitest confirm", 14) == 0) {                     // still images; 'lcd' resumes
                s_lcd_hold = true; ui_draw_flash_confirm(0, 1500, 5);
            } else if (strncmp(line, "uitest holdbar", 14) == 0) {
                s_lcd_hold = true; ui_draw_hold(1000, 600, 1500);
            } else if (strncmp(line, "uitest flashscreen", 18) == 0) {
                s_lcd_hold = true; ui_draw_flash_mode();
            }
            else printf("uitest ok <name> | uitest fail <reason> | uitest lowbat <name> <percent>\n");
        } else if (strncmp(line, "crash", 5) == 0) {
            crashlog_print();
        } else if (strncmp(line, "diag", 4) == 0) {   // everything useful for a bug report, in one go
            print_diag();
        } else if (strncmp(line, "usblog", 6) == 0) {
            usb_log_print();
        } else if (strncmp(line, "bgscan", 6) == 0) {
            bt_set_bgscan(sscanf(line, "bgscan %d", &a) != 1 || a);
        } else if (sscanf(line, "connupd %23s %d %d %d %d", arg, &b, &c, &d, &e) == 5) {
            bt_conn_update(arg, b, c, d, e);
        } else if (strncmp(line, "lat", 3) == 0) {
            if (strstr(line, "reset")) { lat_reset(); printf("latency stats cleared\n"); }
            else bt_print_latency();
        } else if (strncmp(line, "reboot", 6) == 0) {
            printf("rebooting\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        } else if (strncmp(line, "btlog", 5) == 0) {
            bt_set_report_log(sscanf(line, "btlog %d", &a) == 1 && a);
            printf("report log %s\n", a ? "on" : "off");
        } else if (strncmp(line, "bt", 2) == 0 && (line[2] == '\n' || line[2] == '\r' || line[2] == 0)) {
            bt_print_status();
        } else if (strncmp(line, "unpair", 6) == 0) {
            if (sscanf(line, "unpair %23s", arg) == 1) bt_unpair(arg);
            else printf("unpair <aa:bb:cc:dd:ee:ff | all>\n");
        } else if (strncmp(line, "pair", 4) == 0) {
            char addr[24] = "";
            if (strncmp(line, "pair stop", 9) == 0) {   // = tapping the button while pairing
                bt_pair_cancel();
            } else if (strncmp(line, "pair code", 9) == 0) {   // the code is printed here (BT PASSKEY ...)
                sscanf(line, "pair code %23s", addr);   // optional address (no match leaves "")
                bt_pair_code(addr, 60);
            } else {
                sscanf(line, "pair %23s", arg);
                bt_pair(arg, 60);
            }
        } else if (strncmp(line, "scan", 4) == 0) {
            if (sscanf(line, "scan %d", &a) != 1 || a <= 0) a = 10;
            bt_scan_list(a);
        } else if (sscanf(line, "key %x %x", &ua, &ub) >= 1) {
            hid_kbd_tap((uint8_t)ua, (uint8_t)ub);
            printf("key 0x%02x mod 0x%02x sent\n", ua, ub);
        } else if (sscanf(line, "media %x", &ua) == 1) {
            bool ok = hid_consumer_send((uint16_t)ua);
            vTaskDelay(pdMS_TO_TICKS(30));
            hid_consumer_send(0);
            printf("media 0x%03x %s\n", ua, ok ? "sent" : "NOT sent (boot protocol / not mounted)");
        } else if (sscanf(line, "mouse %d %d %d", &a, &b, &c) >= 2) {
            bool ok = hid_mouse_send((uint8_t)c, (int8_t)a, (int8_t)b, 0, 0);
            if (c) { vTaskDelay(pdMS_TO_TICKS(30)); hid_mouse_send(0, 0, 0, 0, 0); }
            printf("mouse %d %d btn %d %s\n", a, b, c, ok ? "sent" : "NOT sent");
        } else if (strncmp(line, "status", 6) == 0) {
            printf("BTBridge %s\n", esp_app_get_description()->version);
            printf("mounted=%d suspended=%d kbd=%s mouse=%s leds=0x%02x\n", usb_mounted(), usb_suspended(),
                   hid_kbd_is_boot() ? "boot" : "report", hid_mouse_is_boot() ? "boot" : "report", hid_kbd_leds());
            bt_print_status();
        } else if (sscanf(line, "gpio %d %d", &a, &b) == 2) {
            gpio_reset_pin(a); gpio_set_direction(a, GPIO_MODE_OUTPUT); gpio_set_level(a, b);
            printf("gpio %d = %d\n", a, b);
        } else if (sscanf(line, "fill %d %d %d", &a, &b, &c) == 3) {
            s_lcd_hold = true; lcd_fill_raw(RGB565(a, b, c)); printf("fill %d %d %d ('lcd' resumes status)\n", a, b, c);
        } else if (strncmp(line, "rotate", 6) == 0) {
            if (sscanf(line, "rotate %d", &a) == 1) {
                if (a != 0 && a != 180) {
                    printf("rotate 0 | rotate 180\n");
                } else {
                    lcd_set_rotate180(a == 180);   // main loop applies it on the next redraw
                    bool saved = settings_save_u8(KEY_ROTATE, a == 180);
                    printf("display rotation %d%s\n", a, saved ? " (saved)" : " (NOT saved: NVS error)");
                }
            } else {
                printf("display rotation %d\n", lcd_get_rotate180() ? 180 : 0);
            }
        } else if (strncmp(line, "lcd", 3) == 0) {
            s_lcd_hold = false; printf("status redraw resumed\n");
        } else {
            printf("? diag | key <hex> [mod] | mouse <dx> <dy> [btn] | media <hex> | status | bt | pair [code|stop] [addr] | unpair <addr|all> |\n"
                   "  scan [secs] | btlog <0|1> | lat [reset] | reboot | rotate [0|180] | usblog | uitest |\n"
                   "  ota | gpio <n> <v> | fill <r> <g> <b> | lcd\n");
        }
    }
}

// ---- Button gestures -----------------------------------------------------------------------
//   1 tap        pairing mode on/off   (taps are counted; the action fires 350 ms after the last one)
//   2 taps       turn the screen 180 degrees (saved, same as console "rotate")
//   3 taps       "Flash mode?" screen: HOLD 1.5 s = flash mode (ROM download); a tap or 5 s idle cancels
//   hold 1.5 s   "Forget device" menu (a bar fills while held). In the menu: tap = next entry,
//                HOLD 1.5 s = do it (forget the device, forget all, or back). See ui.c
// Generic build without a screen (CONFIG_BTBRIDGE_HEADLESS): no menu; hold 5 s = forget every device.
// A hold always means "do it" inside a menu/confirm screen; the hold that opens the menu does nothing more.
// 3 taps + hold is the on-site rescue path: keep it reachable, only make it hard to hit by accident.
#define TAP_MAX_MS        600
#define DOUBLE_GAP_MS     350
#define HOLD_MS           1500   // open the forget menu / select an entry / confirm flash mode
#define FLASH_CONFIRM_MS  5000   // the "Flash mode?" screen closes after this long without input
#define FORGET_ALL_MS     5000   // headless build: hold this long = forget all

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void flip_screen(void)
{
    bool r = !lcd_get_rotate180();
    lcd_set_rotate180(r);                      // applied by the next lcd_flush()
    settings_save_u8(KEY_ROTATE, r);
    ui_draw_flipped();
}

void app_main(void)
{
    rescue_init(8000);
    crashlog_init();     // keep what the last crash left in RTC memory (console `crash`)   // confirm health after 8 s of running without crash/hang
#ifdef BTBRIDGE_CRASH_TEST
    vTaskDelay(pdMS_TO_TICKS(300));
    abort();             // every boot crashes; bootloader must fall back to ROM download mode
#endif
    xTaskCreate(rescue_task, "rescue", 2048, NULL, configMAX_PRIORITIES - 2, &s_rescue_task);
    settings_init();     // NVS + saved settings (display orientation) before the first frame
    lcd_init();
    led_init();          // T-Dongle-S3: keep its APA102 LED dark (no-op on boards without one)
    usb_init(on_baud);
    char ver[40];
    snprintf(ver, sizeof ver, "BTBridge %s", esp_app_get_description()->version);
    lcd_text(2, 18, ver, C_GREY, 1);
    lcd_text(2, 30, "starting Bluetooth", C_GREY, 1);   // (status screen replaces this)
    lcd_flush();
    esp_err_t bt_err = bt_init();                        // non-fatal: USB keeps working without BT

    gpio_config_t btn = { .pin_bit_mask = 1ULL << PIN_BUTTON, .mode = GPIO_MODE_INPUT,
                          .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&btn);

    ESP_LOGI(TAG, "BTBridge %s up, reset reason %d, unconfirmed boots %u, bt %s",
             esp_app_get_description()->version, esp_reset_reason(), (unsigned)rescue_unconfirmed_boots(), esp_err_to_name(bt_err));

    xTaskCreate(console_task, "console", 4096, NULL, 2, NULL);
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    int held_ms = 0, tick = 0;
    bool ota_confirmed = false;
    int taps = 0;
    bool press_in_menu = false, press_in_confirm = false, hold_done = false;
    int64_t tap_deadline = 0, overlay_until = 0, confirm_until = 0;   // confirm_until != 0: "Flash mode?" open
    while (1) {
        esp_task_wdt_reset();
        usb_log_poll();
        if (!ota_confirmed && rescue_is_healthy()) {    // ran 8 s without a crash: keep this image
            ota_confirmed = true;
            ota_confirm();
        }
        int64_t now = now_ms();
        bool down = gpio_get_level(PIN_BUTTON) == 0;

        if (down) {
            if (!held_ms) {                            // a new press starts
                press_in_menu = ui_forget_active();
                press_in_confirm = confirm_until != 0;
                hold_done = false;
            }
            held_ms += 50;
            if (press_in_confirm) confirm_until = now + FLASH_CONFIRM_MS;   // holding counts as activity
            if (!hold_done && held_ms >= HOLD_MS) {
                if (press_in_confirm) {                // confirmed: flash mode
                    hold_done = true;
                    confirm_until = 0;
                    ui_draw_flash_mode();
                    s_lcd_hold = true;
                    printf("button: flash mode\n");
                    xTaskNotifyGive(s_rescue_task);
                } else if (press_in_menu) {            // do the highlighted entry
                    hold_done = true;
                    if (ui_forget_selecting()) ui_forget_select();
#if CONFIG_BTBRIDGE_HEADLESS
                } else if (held_ms >= FORGET_ALL_MS) { // no screen for the menu: a long hold forgets all
                    hold_done = true;
                    taps = 0;
                    printf("button: forget all (%d removed)\n", bt_unpair(NULL));
#else
                } else {                               // from the normal screens: open the forget menu
                    hold_done = true;
                    taps = 0;
                    overlay_until = 0;
                    ui_forget_open();
                    tick = 20;
#endif
                }
            }
        } else if (held_ms) {                          // just released
            if (hold_done) {
                taps = 0;                              // this press already did its job
            } else if (held_ms <= TAP_MAX_MS) {
                taps++;                                // counted; acted on once the taps stop
                tap_deadline = now + DOUBLE_GAP_MS;
            } else {
                taps = 0;                              // let go before the hold completed: nothing
                tick = 20;                             // (the hold bar was showing: redraw now)
            }
            held_ms = 0;
        }
        if (taps && !down && now >= tap_deadline) {
            int n = taps;
            taps = 0;
            if (confirm_until) {                       // "Flash mode?": any tap cancels
                confirm_until = 0;
            } else if (ui_forget_active()) {           // inside the forget menu: each tap = next entry
                ui_forget_taps(n);
            } else if (n == 1) {                       // pairing mode on/off
                bt_status_t st;
                bt_get_status(&st);
                if (st.state == BT_PAIRING) bt_pair_cancel(); else bt_pair(NULL, 60);
                overlay_until = 0;
            } else if (n == 2) {                       // flip the screen
                flip_screen();
                overlay_until = now + 1500;
            } else {                                   // 3 or more: ask before flash mode
                overlay_until = 0;
                confirm_until = now + FLASH_CONFIRM_MS;
            }
            tick = 20;
        }
        if (confirm_until && !down && now >= confirm_until) { confirm_until = 0; tick = 20; }   // timed out

        // a hold on the normal screens fills a bar towards the forget menu
        bool menu_hold = down && !hold_done && !press_in_menu && !press_in_confirm && held_ms > TAP_MAX_MS;
        if (menu_hold && !s_lcd_hold) ui_draw_hold(held_ms > HOLD_MS ? HOLD_MS : held_ms, TAP_MAX_MS, HOLD_MS);

        // redraw every 100 ms (activity dots, countdowns), every 50 ms while a hold fills its bar;
        // not while the hold bar, flash mode or the "flipped" message owns the screen
        bool busy = s_lcd_hold || menu_hold || now < overlay_until;
        bool forget_hold = down && press_in_menu && !hold_done && ui_forget_selecting();
        bool confirm_hold = down && press_in_confirm && !hold_done;
        if ((++tick >= 2 || forget_hold || confirm_hold) && !busy) {
            tick = 0;
            if (confirm_until) ui_draw_flash_confirm(confirm_hold ? held_ms : 0, HOLD_MS,
                                                     (int)((confirm_until - now + 999) / 1000));
            else if (ui_forget_active()) ui_forget_draw(forget_hold ? held_ms : 0, HOLD_MS);
            else ui_render();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

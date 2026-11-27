#include "ui.h"
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "board.h"
#include "gfx.h"
#include "bt_hid.h"
#include "usb_hid.h"

// ---- palette ---------------------------------------------------------------------------------
#define K_TEXT   RGB565(235, 235, 235)
#define K_GREY   RGB565(135, 135, 135)
#define K_DIM    RGB565(60, 60, 60)
#define K_TITLE  RGB565(90, 200, 255)
#define K_BLUE   RGB565(80, 160, 255)
#define K_GREEN  RGB565(100, 210, 90)
#define K_AMBER  RGB565(255, 170, 40)
#define K_RED    RGB565(240, 80, 80)
#define K_BADGE_PC    RGB565(0, 110, 80)
#define K_BADGE_BIOS  RGB565(150, 85, 0)
#define K_BADGE_GREY  RGB565(70, 70, 70)
#define K_BANNER_RED  RGB565(170, 30, 30)

// Small text uses the crisp 5x7 pixel font (easier to read at this size: 6 px per character, capitals
// at y..y+6). Titles and big numbers use anti-aliased Inter; capitals of text drawn at y sit at
// y+4..y+15 (medium) and y+7..y+27 (large digits), so those helpers take the capital top.
#define M_TOP 4
#define L_TOP 7

#define ROW_Y0  19      // top of the first device row
#define ROW_H   10
#define ROWS    5       // 19..68 -> the 5th row doubles as "+N more"; hint at 71 when <= 4 rows

typedef typeof(((bt_status_t *)0)->list[0]) dev_t_;

static int64_t ms(void) { return esp_timer_get_time() / 1000; }

static int w_s(const char *s) { return (int)strlen(s) * 6; }
static int text_s(int x, int y, const char *s, uint16_t c) { lcd_text(x, y, s, c, 1); return w_s(s); }
static void center_s(int y, const char *s, uint16_t c) { int w = w_s(s); text_s(w >= LCD_W ? 0 : (LCD_W - w) / 2, y, s, c); }

// Copy s into out, cut with ".." so it fits max_w pixels of the pixel font.
static const char *fit_s(const char *s, int max_w, char *out, size_t n)
{
    int max_ch = max_w / 6;
    snprintf(out, n, "%s", s);
    if ((int)strlen(out) > max_ch && max_ch >= 3) snprintf(out + max_ch - 2, n - (size_t)(max_ch - 2), "..");
    return out;
}
static int text_m(int x, int cap_y, const char *s, uint16_t c) { return lcd_text_aa(x, cap_y - M_TOP, s, &gfx_font_m, c); }

static void center(int cap_y, const char *s, const gfx_font_t *f, int top, uint16_t c)
{
    int w = lcd_text_aa_width(s, f);
    lcd_text_aa(w >= LCD_W ? 0 : (LCD_W - w) / 2, cap_y - top, s, f, c);
}

// Copy s into out, cut with ".." so it fits max_w pixels in font f.
static const char *fit(const char *s, const gfx_font_t *f, int max_w, char *out, size_t n)
{
    snprintf(out, n, "%s", s);
    if (lcd_text_aa_width(out, f) <= max_w) return out;
    size_t len = strlen(out);
    while (len > 1) {
        out[--len] = 0;
        char tmp[40];
        snprintf(tmp, sizeof tmp, "%s..", out);
        if (lcd_text_aa_width(tmp, f) <= max_w) { snprintf(out, n, "%s", tmp); break; }
    }
    return out;
}

static void icon10(int x, int y, int icon, uint16_t c) { lcd_icon_aa(x, y, icon, &gfx_icons_10, c); }

// ---- pieces --------------------------------------------------------------------------------
static void header(void)
{
    text_m(3, 2, "BTBridge", K_TITLE);
    if (hid_kbd_leds() & 2) text_s(84, 4, "CAPS", K_GREEN);

    const char *badge;
    uint16_t bg;
    if (!usb_mounted())                                { badge = "no USB"; bg = K_BADGE_GREY; }
    else if (usb_suspended())                          { badge = "sleep";  bg = K_BADGE_GREY; }
    else if (hid_kbd_is_boot() || hid_mouse_is_boot()) { badge = "BIOS";   bg = K_BADGE_BIOS; }
    else                                               { badge = "PC";     bg = K_BADGE_PC; }
    int w = w_s(badge) + 9;
    lcd_round_rect(LCD_W - w - 2, 1, w, 12, 4, bg);
    text_s(LCD_W - w + 3, 3, badge, K_TEXT);
}

static void battery(int y, int level)
{
    char pct[4];
    int lvl = level > 100 ? 100 : level;
    uint16_t c = lvl < 15 ? K_RED : K_GREEN;
    snprintf(pct, sizeof pct, "%d", lvl > 99 ? 99 : lvl);
    // number right-aligned in a fixed 12 px column, bar left of it with a 3 px gap; number drawn last
    int bx = LCD_W - 1 - 12 - 3 - 20;
    lcd_round_rect(bx, y, 20, 7, 2, K_DIM);
    int fw = 18 * lvl / 100;
    if (fw > 0) lcd_round_rect(bx + 1, y + 1, fw < 3 ? 3 : fw, 5, 2, c);
    text_s(LCD_W - 1 - w_s(pct), y, pct, lvl < 15 ? K_RED : K_GREY);
}

static void device_row(int y, const dev_t_ *d)
{
    int icon = d->kbd ? GFX_ICON_KEYBOARD : d->mouse ? GFX_ICON_MOUSE : GFX_ICON_BT;   // type unknown until it connects
    char name[24];
    if (!d->connected) {
        icon10(2, y - 1, icon, K_DIM);
        text_s(15, y, fit_s(d->name, LCD_W - 1 - w_s("asleep") - 4 - 15, name, sizeof name), K_GREY);
        text_s(LCD_W - 1 - w_s("asleep"), y, "asleep", K_AMBER);
        return;
    }
    icon10(2, y - 1, icon, K_BLUE);
    text_s(15, y, fit_s(d->name, 102 - 15, name, sizeof name), K_TEXT);
    if (d->active) lcd_round_rect(105, y + 1, 4, 4, 2, K_GREEN);       // flickers while it sends input
    if (d->battery >= 0) battery(y, d->battery);
}

// ---- screens -------------------------------------------------------------------------------
static void screen_passkey(bt_status_t *st)
{
    char code[8];
    center(2, "Pairing code", &gfx_font_m, M_TOP, K_TITLE);
    snprintf(code, sizeof code, "%06lu", (unsigned long)st->passkey);
    center(20, code, &gfx_font_l, L_TOP, K_AMBER);
    center_s(50, "Type it on the keyboard,", K_TEXT);
    center_s(61, "then press Enter", K_TEXT);
    // Bluetooth allows 30 s for this (fixed by the spec): show what's left so a slow typist knows.
    int secs = st->passkey_secs_left > 30 ? 30 : st->passkey_secs_left;
    lcd_round_rect(3, 73, 154, 5, 2, K_DIM);
    if (secs > 0) lcd_round_rect(3, 73, 154 * secs / 30 < 5 ? 5 : 154 * secs / 30, 5, 2, secs <= 10 ? K_AMBER : K_BLUE);
}

static void screen_pairing(bt_status_t *st)
{
    char buf[32];
    lcd_icon_aa(2, 0, GFX_ICON_BT, &gfx_icons_16, K_BLUE);
    text_m(20, 2, "Pairing", K_BLUE);
    if (st->pairing_connect) {
        text_s(3, 26, "Connecting to", K_TEXT);
        text_m(3, 40, fit(st->connecting_name, &gfx_font_m, 154, buf, sizeof buf), K_TITLE);
        text_s(3, 66, "Keep it close", K_GREY);
        return;
    }
    snprintf(buf, sizeof buf, "%d", st->pair_secs_left);
    int w = lcd_text_aa_width(buf, &gfx_font_l);
    lcd_text_aa(LCD_W - 3 - w, 1 - L_TOP, buf, &gfx_font_l, K_TEXT);
    text_s(3, 27, "Put your keyboard or", K_TEXT);
    text_s(3, 38, "mouse in pairing mode", K_TEXT);
    int secs = st->pair_secs_left > 60 ? 60 : st->pair_secs_left;
    lcd_round_rect(3, 52, 154, 6, 3, K_DIM);
    if (secs > 0) lcd_round_rect(3, 52, 154 * secs / 60 < 6 ? 6 : 154 * secs / 60, 6, 3, K_BLUE);
    if (st->forgot_name[0]) {
        char name[24], line[40];
        snprintf(line, sizeof line, "Forgot %s for room", fit_s(st->forgot_name, 60, name, sizeof name));
        text_s(3, 66, line, K_AMBER);
    } else {
        text_s(3, 66, "Tap button to cancel", K_GREY);
    }
}

static void screen_result(bt_status_t *st)
{
    char line[32];
    lcd_icon_aa(64, 0, st->result_ok ? GFX_ICON_CHECK : GFX_ICON_X, &gfx_icons_32, st->result_ok ? K_GREEN : K_RED);
    center(36, st->result_ok ? "Paired" : "Not paired", &gfx_font_m, M_TOP, st->result_ok ? K_GREEN : K_RED);
    center_s(56, fit_s(st->result_ok ? st->result_name : st->result_msg, 156, line, sizeof line), K_TEXT);
    if (!st->result_ok) center_s(69, "Tap button to try again", K_GREY);
}

static void screen_home(bt_status_t *st, bool lowbat_banner)
{
    if (lowbat_banner) {
        char name[24], line[48];
        lcd_round_rect(0, 0, LCD_W, 15, 3, K_BANNER_RED);
        lcd_icon_aa(4, 2, GFX_ICON_BATTERY, &gfx_icons_10, K_TEXT);
        snprintf(line, sizeof line, "%s battery %d%%", fit_s(st->lowbat_name, 66, name, sizeof name),
                 st->lowbat_level);
        text_s(17, 4, line, K_TEXT);
    } else {
        header();
    }

    int rows_used;
    if (st->state == BT_OFF) {
        text_s(3, ROW_Y0 + 6, "Bluetooth is off", K_RED);
        text_s(3, ROW_Y0 + 18, "(it failed to start)", K_GREY);
        rows_used = 3;
    } else if (st->n_list == 0) {
        text_s(3, ROW_Y0 + 6, "No devices paired yet", K_TEXT);
        text_s(3, ROW_Y0 + 18, "Tap button to pair one", K_TITLE);
        rows_used = 3;
    } else {
        // connected devices come first; when not everything fits, the last row sums up the rest
        int rows = st->n_list <= ROWS ? st->n_list : ROWS - 1;
        for (int i = 0; i < rows; i++) device_row(ROW_Y0 + i * ROW_H, &st->list[i]);
        if (rows < st->n_list) {
            char more[32];
            snprintf(more, sizeof more, "+ %d more paired (off)", st->n_list - rows);
            text_s(15, ROW_Y0 + rows * ROW_H, more, K_GREY);
            rows++;
        }
        rows_used = rows;
    }
    if (rows_used <= ROWS - 1) {     // "1x:pair 2x:flip hold:forget" is 162 px in 6 px cells: tighter gaps
        int x = 1;
        x += text_s(x, 71, "1x:pair", K_DIM) + 4;
        x += text_s(x, 71, "2x:flip", K_DIM) + 4;
        text_s(x, 71, "hold:forget", K_DIM);
    }
}

// ---- dispatcher ------------------------------------------------------------------------------
void ui_render(void)
{
    static bt_status_t st;           // static: keep ~0.6 KB off the main task's stack
    static bool init;
    static uint32_t seen_result, seen_lowbat;
    static int64_t result_until, lowbat_until;

    bt_get_status(&st);
    int64_t now = ms();
    if (!init) {                     // don't replay events from before the first frame
        init = true;
        seen_result = st.result_seq;
        seen_lowbat = st.lowbat_seq;
    }
    if (st.result_seq != seen_result) {
        seen_result = st.result_seq;
        result_until = now + (st.result_ok ? 2500 : 4000);
    }
    if (st.lowbat_seq != seen_lowbat) {
        seen_lowbat = st.lowbat_seq;
        lowbat_until = now + 5000;
    }

    lcd_clear(C_BLACK);
    if (st.passkey_valid)                                  screen_passkey(&st);
    else if (now < result_until)                           screen_result(&st);
    else if (st.state == BT_PAIRING || st.pairing_connect) screen_pairing(&st);
    else                                                   screen_home(&st, now < lowbat_until);
    lcd_flush();
}

// ---- Button overlays ---------------------------------------------------------------------------
void ui_draw_flipped(void)
{
    lcd_clear(C_BLACK);
    lcd_icon_aa(64, 0, GFX_ICON_ROTATE, &gfx_icons_32, K_TITLE);
    center(36, "Screen flipped", &gfx_font_m, M_TOP, K_TEXT);
    center_s(60, "Double-tap button to undo", K_GREY);
    lcd_flush();
}

static void hold_bar(int y, int held_ms, int start_ms, int total_ms, uint16_t c)
{
    int span = total_ms - start_ms, done = held_ms - start_ms;
    if (done < 0) done = 0;
    if (done > span) done = span;
    lcd_round_rect(3, y, 154, 8, 4, K_DIM);
    int fw = span > 0 ? 154 * done / span : 0;
    if (fw >= 8) lcd_round_rect(3, y, fw, 8, 4, c);
}

void ui_draw_hold(int held_ms, int start_ms, int total_ms)
{
    lcd_clear(C_BLACK);
    text_s(3, 3, "Keep holding for", K_TEXT);
    text_m(3, 18, "Forget device", K_TITLE);
    hold_bar(44, held_ms, start_ms, total_ms, K_TITLE);
    text_s(3, 66, "Let go to cancel", K_GREEN);
    lcd_flush();
}

void ui_draw_flash_confirm(int hold_ms, int hold_total_ms, int secs_left)
{
    char n[4];
    lcd_clear(C_BLACK);
    text_m(3, 2, "Flash mode?", K_AMBER);
    snprintf(n, sizeof n, "%d", secs_left < 0 ? 0 : secs_left > 9 ? 9 : secs_left);
    text_s(LCD_W - 1 - w_s(n), 3, n, K_GREY);
    text_s(3, 22, "For firmware updates", K_GREY);
    hold_bar(36, hold_ms, 0, hold_total_ms, K_AMBER);
    text_s(3, 52, hold_ms ? "keep holding..." : "Hold button to start", K_TEXT);
    text_s(3, 66, "Tap to cancel", K_GREEN);
    lcd_flush();
}

void ui_draw_flash_mode(void)
{
    lcd_clear(C_BLACK);
    center(22, "Flash mode", &gfx_font_m, M_TOP, K_AMBER);
    center_s(48, "Ready for firmware update", K_TEXT);
    center_s(62, "Unplug to cancel", K_GREY);
    lcd_flush();
}

// ---- "Forget device" menu (opened by holding the button) ------------------------------------------
// Entries: every paired device, then "Forget all", then "Back". A tap moves to the next entry;
// holding the button 1.5 s on an entry does it (the highlighted line fills while held; letting go early does nothing).
// Closes itself after 15 s without input.
static struct {
    bool open;
    int cursor;
    int64_t idle_until, msg_until;
    char msg_title[20], msg_line[28];
    bool msg_ok;
} s_fm;

static bt_status_t s_fm_st;

static int fm_items(void) { return s_fm_st.n_list + 2; }   // devices + "Forget all" + "Back"

void ui_forget_open(void)
{
    bt_get_status(&s_fm_st);
    s_fm.open = true;
    s_fm.cursor = 0;
    s_fm.idle_until = ms() + 15000;
}

bool ui_forget_active(void) { return s_fm.open || ms() < s_fm.msg_until; }
bool ui_forget_selecting(void) { return s_fm.open; }

static void fm_message(bool ok, const char *title, const char *line)
{
    s_fm.msg_ok = ok;
    snprintf(s_fm.msg_title, sizeof s_fm.msg_title, "%s", title);
    snprintf(s_fm.msg_line, sizeof s_fm.msg_line, "%s", line);
    s_fm.msg_until = ms() + 2000;
    s_fm.open = false;
}

void ui_forget_taps(int taps)
{
    if (!s_fm.open) return;
    bt_get_status(&s_fm_st);
    s_fm.idle_until = ms() + 15000;
    s_fm.cursor = (s_fm.cursor + taps) % fm_items();
}

void ui_forget_select(void)
{
    if (!s_fm.open) return;
    bt_get_status(&s_fm_st);
    int n = s_fm_st.n_list;
    if (s_fm.cursor >= fm_items()) s_fm.cursor = 0;
    char line[28];
    if (s_fm.cursor == n + 1) {                                   // Back
        s_fm.open = false;
    } else if (s_fm.cursor == n) {                                // Forget all
        int removed = bt_unpair(NULL);
        snprintf(line, sizeof line, "%d device%s", removed, removed == 1 ? "" : "s");
        fm_message(true, "All forgotten", line);
    } else {
        char name[24];
        snprintf(name, sizeof name, "%s", s_fm_st.list[s_fm.cursor].name);
        bool ok = bt_forget(s_fm_st.list[s_fm.cursor].bda);
        fm_message(ok, ok ? "Forgotten" : "Couldn't forget", fit_s(name, 156, line, sizeof line));
    }
}

void ui_forget_draw(int hold_ms, int hold_total_ms)
{
    int64_t now = ms();
    lcd_clear(C_BLACK);
    if (!s_fm.open && now < s_fm.msg_until) {                     // "Forgotten" message
        lcd_icon_aa(64, 0, s_fm.msg_ok ? GFX_ICON_CHECK : GFX_ICON_X, &gfx_icons_32, s_fm.msg_ok ? K_GREEN : K_RED);
        center(36, s_fm.msg_title, &gfx_font_m, M_TOP, s_fm.msg_ok ? K_GREEN : K_RED);
        center_s(58, s_fm.msg_line, K_TEXT);
        lcd_flush();
        return;
    }
    if (hold_ms) s_fm.idle_until = now + 15000;                   // holding counts as activity
    if (now >= s_fm.idle_until) { s_fm.open = false; lcd_flush(); return; }
    bt_get_status(&s_fm_st);
    int n = s_fm_st.n_list, items = fm_items();
    if (s_fm.cursor >= items) s_fm.cursor = 0;
    char line[32];

    text_m(3, 2, "Forget device", K_TITLE);
    // 4 visible rows (19..58), scrolled so the cursor stays visible
    int first = s_fm.cursor > 3 ? s_fm.cursor - 3 : 0;
    for (int r = 0; r < 4 && first + r < items; r++) {
        int i = first + r, y = ROW_Y0 + r * ROW_H;
        bool sel = i == s_fm.cursor;
        if (sel) {
            bool danger = i <= n;                                 // a device or "Forget all"
            lcd_round_rect(0, y - 2, LCD_W, 11, 3, RGB565(30, 70, 130));
            if (hold_ms > 0 && hold_total_ms > 0) {               // fills while the button is held
                int fw = LCD_W * (hold_ms > hold_total_ms ? hold_total_ms : hold_ms) / hold_total_ms;
                if (fw >= 6) lcd_round_rect(0, y - 2, fw, 11, 3, danger ? RGB565(170, 40, 40) : RGB565(60, 110, 60));
            }
        }
        if (i < n) {
            const dev_t_ *d = &s_fm_st.list[i];
            int icon = d->kbd ? GFX_ICON_KEYBOARD : d->mouse ? GFX_ICON_MOUSE : GFX_ICON_BT;
            icon10(2, y - 1, icon, sel ? K_TEXT : K_BLUE);
            text_s(15, y, fit_s(d->name, 140, line, sizeof line), sel ? K_TEXT : K_GREY);
        } else {
            text_s(15, y, i == n ? "Forget all" : "Back", i == n ? K_AMBER : (sel ? K_TEXT : K_GREY));
        }
    }
    text_s(2, 71, hold_ms ? "keep holding..." : "tap:next hold:select", K_DIM);
    lcd_flush();
}

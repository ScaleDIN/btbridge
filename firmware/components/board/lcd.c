// 0.96" 80x160 IPS ST7735 (T-Dongle-S3), driven with a native ST7735S init sequence over
// esp_lcd's SPI panel-IO (no esp_lcd panel driver: the ST7789 one did not light this panel).
#include <string.h>
#include <stdlib.h>
#include "board.h"
#include "gfx.h"
#include "font5x7.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

static esp_lcd_panel_io_handle_t s_io;
static uint16_t *s_fb;   // big-endian RGB565, LCD_W x LCD_H
// Screenshot support: lcd_dump() asks for a copy, the next lcd_flush() (= a finished frame) makes it.
static uint16_t *volatile s_shot;
static volatile bool s_shot_want;
static volatile bool s_rot180 = LCD_ROTATE_180;   // wanted orientation
static bool s_rot180_applied;                     // orientation the panel currently has

static void cmd(uint8_t c, const uint8_t *d, size_t n) { esp_lcd_panel_io_tx_param(s_io, c, d, n); }
#define CMD(c, ...) do { const uint8_t _d[] = { __VA_ARGS__ }; cmd(c, _d, sizeof _d); } while (0)

// MADCTL bits
#define MY  0x80
#define MX  0x40
#define MV  0x20
#define BGR 0x08

// 180 degrees = both mirrors flipped. The gaps are symmetric on this panel (162-160-1 = 1,
// 132-80-26 = 26), so LCD_GAP_X/Y stay the same in both orientations.
static void apply_orientation(void)
{
    bool r = s_rot180;
    CMD(0x36, (LCD_SWAP_XY ? MV : 0) | ((LCD_MIRROR_X ^ r) ? MX : 0) | ((LCD_MIRROR_Y ^ r) ? MY : 0) |
              (LCD_BGR ? BGR : 0));
    s_rot180_applied = r;
}

void lcd_set_rotate180(bool on) { s_rot180 = on; }   // takes effect on the next lcd_flush()
bool lcd_get_rotate180(void) { return s_rot180; }

void lcd_init(void)
{
#if CONFIG_BTBRIDGE_HEADLESS
    s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);   // no screen: frames
    lcd_clear(C_BLACK);                                  // are only kept for the console "shot"
    return;
#endif
    gpio_config_t out = { .pin_bit_mask = BIT64(PIN_LCD_RST), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&out);
#if PIN_LCD_BL >= 0
    gpio_reset_pin(PIN_LCD_BL);
    gpio_set_direction(PIN_LCD_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_LCD_BL, !LCD_BL_ON);   // off while initialising
#endif

    spi_bus_config_t bus = {
        .sclk_io_num = PIN_LCD_SCLK, .mosi_io_num = PIN_LCD_MOSI, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = LCD_W * LCD_H * 2 + 8,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = PIN_LCD_DC, .cs_gpio_num = PIN_LCD_CS, .pclk_hz = 20 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 4,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &s_io));

    // hardware reset
    gpio_set_level(PIN_LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_LCD_RST, 0); vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(150));

    cmd(0x01, NULL, 0); vTaskDelay(pdMS_TO_TICKS(150));      // SWRESET
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(255));      // SLPOUT
    CMD(0xB1, 0x01, 0x2C, 0x2D);                             // FRMCTR1
    CMD(0xB2, 0x01, 0x2C, 0x2D);                             // FRMCTR2
    CMD(0xB3, 0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D);           // FRMCTR3
    CMD(0xB4, 0x07);                                         // INVCTR
    CMD(0xC0, 0xA2, 0x02, 0x84);                             // PWCTR1
    CMD(0xC1, 0xC5);                                         // PWCTR2
    CMD(0xC2, 0x0A, 0x00);                                   // PWCTR3
    CMD(0xC3, 0x8A, 0x2A);                                   // PWCTR4
    CMD(0xC4, 0x8A, 0xEE);                                   // PWCTR5
    CMD(0xC5, 0x0E);                                         // VMCTR1
    cmd(LCD_INVERT ? 0x21 : 0x20, NULL, 0);                  // INVON / INVOFF (IPS needs ON)
    CMD(0x3A, 0x05);                                         // COLMOD 16-bit
    apply_orientation();                                     // MADCTL
    CMD(0xE0, 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D, 0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10);
    CMD(0xE1, 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D, 0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10);
    cmd(0x13, NULL, 0); vTaskDelay(pdMS_TO_TICKS(10));       // NORON
    cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(100));      // DISPON

    s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    lcd_clear(C_BLACK);
    lcd_flush();
#if PIN_LCD_BL >= 0
    gpio_set_level(PIN_LCD_BL, LCD_BL_ON);    // backlight on
#endif
}

static inline uint16_t be(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }

void lcd_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    uint16_t c = be(color);
    for (int j = y; j < y + h; j++) {
        if (j < 0 || j >= LCD_H) continue;
        for (int i = x; i < x + w; i++) {
            if (i >= 0 && i < LCD_W) s_fb[j * LCD_W + i] = c;
        }
    }
}

void lcd_clear(uint16_t color) { lcd_fill_rect(0, 0, LCD_W, LCD_H, color); }

void lcd_text(int x, int y, const char *s, uint16_t fg, int scale)
{
    for (; *s; s++, x += 6 * scale) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        const uint8_t *g = font5x7[ch - 0x20];
        for (int col = 0; col < 5; col++) {
            for (int row = 0; row < 8; row++) {
                if (g[col] & (1 << row)) lcd_fill_rect(x + col * scale, y + row * scale, scale, scale, fg);
            }
        }
    }
}

// ---- anti-aliased drawing (gfx.h) ----------------------------------------------------------
// The framebuffer holds big-endian RGB565; blend a colour into one pixel with alpha 0..15.
static inline void blend_px(int x, int y, uint16_t color, int a)
{
    if (x < 0 || y < 0 || x >= LCD_W || y >= LCD_H || a <= 0) return;
    uint16_t *p = &s_fb[y * LCD_W + x];
    if (a >= 15) { *p = be(color); return; }
    uint16_t d = be(*p);
    int dr = d >> 11, dg = (d >> 5) & 0x3F, db = d & 0x1F;
    int sr = color >> 11, sg = (color >> 5) & 0x3F, sb = color & 0x1F;
    int r = dr + (sr - dr) * a / 15, g = dg + (sg - dg) * a / 15, b = db + (sb - db) * a / 15;
    *p = be((uint16_t)((r << 11) | (g << 5) | b));
}

static void draw_glyph(int x, int y, const gfx_font_t *f, const gfx_glyph_t *g, uint16_t color)
{
    const uint8_t *bits = f->bits + g->off;
    int n = 0;
    for (int r = 0; r < g->h; r++)
        for (int c = 0; c < g->w; c++, n++) {
            uint8_t b = bits[n >> 1];
            blend_px(x + g->x + c, y + g->y + r, color, (n & 1) ? (b & 0x0F) : (b >> 4));
        }
}

int lcd_text_aa(int x, int y, const char *s, const gfx_font_t *f, uint16_t color)
{
    int x0 = x;
    for (; *s; s++) {
        int i = (unsigned char)*s - f->first;
        if (i < 0 || i >= f->count) i = '?' - f->first;
        if (i < 0 || i >= f->count) { x += f->line_h / 3; continue; }   // fonts without '?' (digits only)
        draw_glyph(x, y, f, &f->g[i], color);
        x += f->g[i].adv;
    }
    return x - x0;
}

int lcd_text_aa_width(const char *s, const gfx_font_t *f)
{
    int w = 0;
    for (; *s; s++) {
        int i = (unsigned char)*s - f->first;
        w += (i >= 0 && i < f->count) ? f->g[i].adv : f->line_h / 3;
    }
    return w;
}

void lcd_icon_aa(int x, int y, int icon, const gfx_font_t *set, uint16_t color)
{
    if (icon >= 0 && icon < set->count) draw_glyph(x, y, set, &set->g[icon], color);
}

void lcd_round_rect(int x, int y, int w, int h, int r, uint16_t color)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            // distance from the nearest corner centre, sampled 4x4 per pixel for smooth edges
            int cx = i < r ? r : i >= w - r ? w - r - 1 : i, cy = j < r ? r : j >= h - r ? h - r - 1 : j;
            if (cx == i && cy == j) { blend_px(x + i, y + j, color, 15); continue; }
            int inside = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float dx = i + (sx + 0.5f) / 4 - (cx + 0.5f), dy = j + (sy + 0.5f) / 4 - (cy + 0.5f);
                    inside += dx * dx + dy * dy <= (r - 0.5f) * (r - 0.5f) + r;
                }
            blend_px(x + i, y + j, color, inside * 15 / 16);
        }
}

// Console "shot": the last finished frame as hex lines (one row of 160 big-endian RGB565 pixels each).
// Taken in lcd_flush() so it never catches a half-drawn frame; falls back to the live buffer after 1 s.
void lcd_dump(void (*out)(const char *line))
{
    static char line[LCD_W * 4 + 8];
    static const char hex[] = "0123456789abcdef";
    uint16_t *copy = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_8BIT);
    const uint16_t *src = s_fb;
    if (copy) {
        s_shot = copy;
        s_shot_want = true;
        for (int i = 0; i < 100 && s_shot_want; i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!s_shot_want) src = copy;
        s_shot_want = false;
        s_shot = NULL;
    }
    for (int y = 0; y < LCD_H; y++) {
        char *p = line;
        for (int x = 0; x < LCD_W; x++) {
            uint16_t v = be(src[y * LCD_W + x]);
            *p++ = hex[v >> 12]; *p++ = hex[(v >> 8) & 15]; *p++ = hex[(v >> 4) & 15]; *p++ = hex[v & 15];
        }
        *p = 0;
        out(line);
    }
    free(copy);
}

// 8x8 one-colour icon: rows[0] is the top row, bit 7 the leftmost pixel.
void lcd_icon8(int x, int y, const uint8_t rows[8], uint16_t fg, int scale)
{
    for (int r = 0; r < 8; r++)
        for (int c = 0; c < 8; c++)
            if (rows[r] & (0x80 >> c)) lcd_fill_rect(x + c * scale, y + r * scale, scale, scale, fg);
}

static void window(int x0, int y0, int x1, int y1)   // inclusive, panel RAM coordinates
{
    CMD(0x2A, x0 >> 8, x0 & 0xFF, x1 >> 8, x1 & 0xFF);
    CMD(0x2B, y0 >> 8, y0 & 0xFF, y1 >> 8, y1 & 0xFF);
}

void lcd_flush(void)
{
    if (s_shot_want && s_shot) { memcpy(s_shot, s_fb, LCD_W * LCD_H * 2); s_shot_want = false; }
    if (!s_io) return;                                   // headless build: no panel
    if (s_rot180 != s_rot180_applied) apply_orientation();
    window(LCD_GAP_X, LCD_GAP_Y, LCD_GAP_X + LCD_W - 1, LCD_GAP_Y + LCD_H - 1);
    esp_lcd_panel_io_tx_color(s_io, 0x2C, s_fb, LCD_W * LCD_H * 2);   // RAMWR
}

void lcd_fill_raw(uint16_t color)   // whole controller RAM, ignores offsets (diagnostics)
{
    lcd_clear(color);
    if (!s_io) return;
    for (int band = 0; band < 3; band++) {          // 162x132 > 160x80 buffer: do it in bands
        window(0, band * 60, 161, band * 60 + 59 > 161 ? 161 : band * 60 + 59);
        esp_lcd_panel_io_tx_color(s_io, 0x2C, s_fb, 162 * 60 * 2 > LCD_W * LCD_H * 2 ? LCD_W * LCD_H * 2 : 162 * 60 * 2);
    }
}

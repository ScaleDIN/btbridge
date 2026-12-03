// "Pocket-Dongle-S3-0.96" (sold as a T-Dongle-S3 look-alike) pin map + tiny LCD helpers.
// Source of truth: vendor schematic vendor/extracted/ESP32-S3-0.96LCD (1).pdf (rev 4/24/2025),
// matching the vendor TFT_eSPI User_Setup.h and the shipped firmware (backup/).
// The genuine LilyGO T-Dongle-S3 has its own map (CONFIG_BTBRIDGE_TDONGLE, sdkconfig.tdongle): see below.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "sdkconfig.h"

#if CONFIG_BTBRIDGE_TDONGLE
// LilyGO T-Dongle-S3 (genuine), from LilyGO's pin_config.h: same 0.96" ST7735S 80x160 IPS panel,
// backlight switched by GPIO38 (on when LOW), one APA102 RGB LED, button on GPIO0.
#define PIN_LCD_SCLK  5
#define PIN_LCD_MOSI  3
#define PIN_LCD_CS    4
#define PIN_LCD_DC    2
#define PIN_LCD_RST   1
#define PIN_LCD_BL    38
#define LCD_BL_ON     0
#define PIN_LED_DATA  40
#define PIN_LED_CLK   39
#define PIN_BUTTON    0
#else
#define PIN_LCD_SCLK  10
#define PIN_LCD_MOSI  11
#define PIN_LCD_CS    12
#define PIN_LCD_DC    13
#define PIN_LCD_RST   14
#define PIN_LCD_BL    -1   // backlight is hard-wired on (LEDK -> 10R -> GND), no GPIO
#define LCD_BL_ON     1
#define PIN_LED_DATA  -1   // no RGB LED on this board (led_* are no-ops)
#define PIN_LED_CLK   -1
#define PIN_BUTTON    0    // K1, the only button (GPIO0 strap pin), active LOW
// microSD (TF1, 10k pull-ups). Vendor firmware uses SPI mode: CLK 17, MOSI(CMD) 18, MISO(D0) 16, CS(D3) 47.
// D1 = GPIO15, D2 = GPIO48 (only needed for 4-bit SDMMC).
#define PIN_SD_CLK    17
#define PIN_SD_MOSI   18
#define PIN_SD_MISO   16
#define PIN_SD_CS     47
// Solder pads (Header 1): GPIO1-9, 40, 41, 42, 43(U0TXD), 44(U0RXD), 45, plus 5V / 3V3 / GND.
#endif

#define LCD_W 160
#define LCD_H 80

// If the picture comes out mirrored/offset/wrong colours on your clone, tweak these.
#define LCD_SWAP_XY   1
#define LCD_MIRROR_X  0
#define LCD_MIRROR_Y  1
// Default orientation when nothing is saved: 1 = picture turned 180 degrees.
// Changed at runtime with the console command "rotate 0|180" (saved in NVS).
#define LCD_ROTATE_180 1
#define LCD_GAP_X     1
#define LCD_GAP_Y     26
#define LCD_INVERT    1
#define LCD_BGR       1

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_BLACK  RGB565(0, 0, 0)
#define C_WHITE  RGB565(255, 255, 255)
#define C_GREY   RGB565(120, 120, 120)
#define C_GREEN  RGB565(0, 220, 80)
#define C_RED    RGB565(255, 40, 40)
#define C_YELLOW RGB565(255, 200, 0)
#define C_CYAN   RGB565(0, 200, 255)

void lcd_init(void);
void lcd_clear(uint16_t color);
void lcd_text(int x, int y, const char *s, uint16_t fg, int scale);
void lcd_fill_rect(int x, int y, int w, int h, uint16_t color);
void lcd_flush(void);           // push framebuffer to panel
void lcd_fill_raw(uint16_t color);   // diagnostics: paint the whole controller RAM
void lcd_icon8(int x, int y, const uint8_t rows[8], uint16_t fg, int scale);   // rows[0] top, bit7 left
void lcd_dump(void (*out)(const char *line));   // console "shot": 80 lines of 160 RGB565 hex pixels
void lcd_set_rotate180(bool on);     // call before lcd_init, or any time: applied by the next lcd_flush()
bool lcd_get_rotate180(void);

void led_init(void);
void led_set(uint8_t r, uint8_t g, uint8_t b);   // brightness kept low

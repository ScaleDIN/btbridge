// Single APA102 RGB LED, bit-banged.
#include "board.h"
#include "driver/gpio.h"

static void shift(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        gpio_set_level(PIN_LED_DATA, (b >> i) & 1);
        gpio_set_level(PIN_LED_CLK, 1);
        gpio_set_level(PIN_LED_CLK, 0);
    }
}

void led_init(void)
{
    if (PIN_LED_DATA < 0) return;
    gpio_config_t c = { .pin_bit_mask = BIT64(PIN_LED_DATA & 63) | BIT64(PIN_LED_CLK & 63),
                        .mode = GPIO_MODE_OUTPUT };
    gpio_config(&c);
    gpio_set_level(PIN_LED_CLK, 0);
    led_set(0, 0, 0);
}

void led_set(uint8_t r, uint8_t g, uint8_t b)
{
    if (PIN_LED_DATA < 0) return;
    for (int i = 0; i < 4; i++) shift(0x00);        // start frame
    shift(0xE0 | 2);                                // global brightness 2/31
    shift(b); shift(g); shift(r);
    for (int i = 0; i < 4; i++) shift(0xFF);        // end frame
}

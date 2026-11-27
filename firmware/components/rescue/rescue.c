#include "rescue.h"
#include "rescue_shared.h"
#include "bootloader_common.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

static const char *TAG = "rescue";
static bool s_healthy;
static uint32_t s_boots_at_start;

static volatile rescue_state_t *state(void)
{
    return (volatile rescue_state_t *)bootloader_common_get_rtc_retain_mem()->custom;
}

static void health_cb(void *arg)
{
    rescue_mark_healthy();
}

void rescue_init(uint32_t healthy_after_ms)
{
    volatile rescue_state_t *s = state();
    s_boots_at_start = rescue_state_valid(s) ? s->boot_count : 0;
    ESP_LOGI(TAG, "unconfirmed boots: %u (bootloader rescues after %u)",
             (unsigned)s_boots_at_start, RESCUE_MAX_UNCONFIRMED_BOOTS);
    if (healthy_after_ms) {
        static esp_timer_handle_t t;
        const esp_timer_create_args_t a = { .callback = health_cb, .name = "rescue_ok" };
        ESP_ERROR_CHECK(esp_timer_create(&a, &t));
        ESP_ERROR_CHECK(esp_timer_start_once(t, (uint64_t)healthy_after_ms * 1000));
    }
}

void rescue_mark_healthy(void)
{
    volatile rescue_state_t *s = state();
    s->boot_count = 0;
    s->request = RESCUE_REQ_NONE;
    rescue_state_seal(s);
    if (!s_healthy) ESP_LOGI(TAG, "health confirmed");
    s_healthy = true;
}

bool rescue_is_healthy(void) { return s_healthy; }
uint32_t rescue_unconfirmed_boots(void) { return s_boots_at_start; }

void rescue_reboot_to_download(void)
{
    volatile rescue_state_t *s = state();
    s->request = RESCUE_REQ_DOWNLOAD;
    rescue_state_seal(s);
    // No printing of any kind here: stdio may point at a USB CDC port the host just closed, and
    // esp_rom_printf can try to use the ROM's USB console on the PHY TinyUSB now owns.
    esp_restart();
}

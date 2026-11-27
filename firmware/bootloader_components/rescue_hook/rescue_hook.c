// Custom bootloader hook: "never need to hold the button while plugging in again".
//
// The final firmware uses the S3's USB-OTG peripheral (TinyUSB HID), which takes the internal
// USB PHY away from the USB-Serial-JTAG block. Normally that means esptool can no longer reset
// the chip into download mode and you have to hold the button while plugging in. This hook fixes that:
//
//  1. If the app asked for it (RESCUE_REQ_DOWNLOAD, e.g. after a 1200-baud "touch" on its CDC
//     port), we hand the PHY back to USB-Serial-JTAG and reboot into ROM download mode.
//  2. If the app crashed / hung RESCUE_MAX_UNCONFIRMED_BOOTS times in a row without calling
//     rescue_mark_healthy(), we do the same. A broken build can therefore never brick it.
//
// Power-on and USB-JTAG resets (esptool --after hard-reset) clear the counter.

#include <stdint.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "bootloader_common.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/reset_reasons.h"
#include "esp32s3/rom/usb/chip_usb_dw_wrapper.h"
#include "hal/wdt_hal.h"
#include "rescue_shared.h"

static const char *TAG = "rescue";

// Referenced via linker so this object (and its strong hook symbols) is kept.
void bootloader_hooks_include(void) {}

// RTC_CNTL_USB_CONF_REG bits that IDF/TinyUSB may set to route the PHY to USB-OTG
#define USB_CONF_OVERRIDE_BITS (BIT(4) /*vref_override*/ | BIT(5) /*pad_pull_override*/ | \
                                BIT(11) /*pad_enable_override*/ | BIT(16) /*tx_en_override*/ | \
                                BIT(19) /*sw_usb_phy_sel*/ | BIT(20) /*sw_hw_usb_phy_sel*/)

static void __attribute__((noreturn)) enter_rom_download(void)
{
    // The bootloader armed the RTC watchdog (CONFIG_BOOTLOADER_WDT_ENABLE). It survives the
    // software reset and would kick us out of download mode ~9 s later, so disarm it.
    wdt_hal_context_t rwdt = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_write_protect_disable(&rwdt);
    wdt_hal_disable(&rwdt);
    wdt_hal_write_protect_enable(&rwdt);
    // Super watchdog: let hardware feed it (same as esptool does in download mode).
    REG_WRITE(RTC_CNTL_SWD_WPROTECT_REG, RTC_CNTL_SWD_WKEY_VALUE);
    SET_PERI_REG_MASK(RTC_CNTL_SWD_CONF_REG, RTC_CNTL_SWD_AUTO_FEED_EN);
    REG_WRITE(RTC_CNTL_SWD_WPROTECT_REG, 0);

    chip_usb_set_persist_flags(0);                     // no USB-OTG ROM persistence / DFU
    // Make the host see a real unplug: force D+ pull-up off and both lines pulled down for
    // 500 ms. Otherwise the host may never notice the app's device went away and won't
    // enumerate the ROM's USB-Serial-JTAG device.
    uint32_t conf = REG_READ(RTC_CNTL_USB_CONF_REG) & ~USB_CONF_OVERRIDE_BITS;
    conf &= ~(BIT(6) /*dp_pullup*/ | BIT(8) /*dm_pullup*/);
    conf |= BIT(5) /*pad_pull_override*/ | BIT(7) /*dp_pulldown*/ | BIT(9) /*dm_pulldown*/;
    REG_WRITE(RTC_CNTL_USB_CONF_REG, conf);
    for (int i = 0; i < 50; i++) {
        esp_rom_delay_us(10000);
    }
    CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, USB_CONF_OVERRIDE_BITS | BIT(7) | BIT(9)); // PHY -> USB-Serial-JTAG
    REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);      // ROM: ignore strapping
    esp_rom_delay_us(1000);
    esp_rom_software_reset_system();
    while (1) { }
}

void bootloader_after_init(void)
{
    volatile rescue_state_t *s = (volatile rescue_state_t *)bootloader_common_get_rtc_retain_mem()->custom;
    soc_reset_reason_t why = esp_rom_get_reset_reason(0);

    bool fresh = !rescue_state_valid(s) ||
                 why == RESET_REASON_CHIP_POWER_ON ||   // also brown-out / super-WDT
                 why == RESET_REASON_CORE_USB_JTAG ||   // esptool reset over USB-Serial-JTAG
                 why == RESET_REASON_CORE_USB_UART;
    if (fresh) {
        s->boot_count = 0;
        s->request = RESCUE_REQ_NONE;
    }

    uint32_t req = s->request;
    s->request = RESCUE_REQ_NONE;
    s->boot_count++;

    bool go = false;
    if (req == RESCUE_REQ_DOWNLOAD) {
        ESP_LOGW(TAG, "app requested ROM download mode");
        go = true;
    } else if (s->boot_count > RESCUE_MAX_UNCONFIRMED_BOOTS) {
        ESP_LOGE(TAG, "%u boots without app health confirmation -> ROM download mode",
                 (unsigned)s->boot_count);
        go = true;
    }
    if (go) {
        s->boot_count = 0;
    }
    rescue_state_seal(s);
    if (go) {
        enter_rom_download();
    }
    ESP_LOGI(TAG, "unconfirmed boot %u/%u (reset reason 0x%02x)",
             (unsigned)s->boot_count, RESCUE_MAX_UNCONFIRMED_BOOTS, (unsigned)why);
}

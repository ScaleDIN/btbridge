#pragma once
#include <stdint.h>
#include <stdbool.h>

// Call once early in app_main. Starts a timer that confirms health after `healthy_after_ms`
// (resets the bootloader's crash-loop counter). Use 0 to confirm manually instead.
void rescue_init(uint32_t healthy_after_ms);

// Confirm the app is running fine (resets the unconfirmed-boot counter).
void rescue_mark_healthy(void);
bool rescue_is_healthy(void);

// Boots seen by the bootloader since the last health confirmation (1 = this boot).
uint32_t rescue_unconfirmed_boots(void);

// Reboot into ROM download mode on USB-Serial-JTAG (esptool-ready). Does not return.
void rescue_reboot_to_download(void) __attribute__((noreturn));

// State shared between the custom 2nd-stage bootloader and the app.
// Lives in the "custom" part of IDF's rtc_retain_mem (RTC FAST memory), which survives
// every reset except power-on/brown-out.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define RESCUE_MAGIC                 0x52534355u   // "RSCU"
#define RESCUE_REQ_NONE              0u
#define RESCUE_REQ_DOWNLOAD          0x444C4F44u   // "DLOD": app asks to be rebooted into ROM download mode

// After this many consecutive boots without the app calling rescue_mark_healthy(),
// the bootloader drops into ROM download mode (USB-Serial-JTAG) so it can always be reflashed.
#define RESCUE_MAX_UNCONFIRMED_BOOTS 3

typedef struct {
    uint32_t magic;
    uint32_t boot_count;   // boots since the app last confirmed health
    uint32_t request;      // RESCUE_REQ_*
    uint32_t check;        // magic ^ boot_count ^ request ^ 0xA5A5A5A5
} rescue_state_t;

_Static_assert(sizeof(rescue_state_t) == 16, "must fit CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE");

static inline bool rescue_state_valid(const volatile rescue_state_t *s)
{
    return s->magic == RESCUE_MAGIC &&
           s->check == (s->magic ^ s->boot_count ^ s->request ^ 0xA5A5A5A5u);
}

static inline void rescue_state_seal(volatile rescue_state_t *s)
{
    s->magic = RESCUE_MAGIC;
    s->check = s->magic ^ s->boot_count ^ s->request ^ 0xA5A5A5A5u;
}

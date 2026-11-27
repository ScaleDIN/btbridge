// Screens on the 160x80 LCD: home (device list), pairing, passkey, pairing result, low battery,
// plus the button overlays. Anti-aliased Inter text and Tabler icons (components/board/gfx.h).
#pragma once
#include <stdbool.h>

// Draw the screen that fits the current state. Call every ~100 ms from the main loop (one framebuffer
// flush), except while an overlay below owns the LCD.
void ui_render(void);

// Button overlays (drawn and flushed immediately).
void ui_draw_flipped(void);
void ui_draw_hold(int held_ms, int start_ms, int total_ms);   // bar towards the forget menu
void ui_draw_flash_confirm(int hold_ms, int hold_total_ms, int secs_left);   // "Flash mode?" (3 taps)
void ui_draw_flash_mode(void);

// "Forget device" menu, opened by holding the button. While ui_forget_active(), route tap counts to
// ui_forget_taps() (tap = next entry) and draw with ui_forget_draw() instead of ui_render().
void ui_forget_open(void);
bool ui_forget_active(void);
void ui_forget_taps(int taps);
bool ui_forget_selecting(void);    // menu list shown: holding the button selects the highlighted entry
void ui_forget_select(void);       // hold completed: forget the device / forget all / back
void ui_forget_draw(int hold_ms, int hold_total_ms);   // hold_ms > 0 while the button is held

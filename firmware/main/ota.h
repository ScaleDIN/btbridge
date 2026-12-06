#pragma once
#include <stdbool.h>

#define OTA_CHUNK_MAX     1536                        // bytes per "ota data" line
#define OTA_LINE_B64_MAX  (4 * ((OTA_CHUNK_MAX + 2) / 3))
#define OTA_LINE_MAX      (OTA_LINE_B64_MAX + 32)     // the console's line buffer must hold this

void ota_console(const char *line);   // a console line starting with "ota"
void ota_print_status(void);          // the "ota: ..." line (diag)
void ota_confirm(void);               // once healthy: keep this image (cancels the bootloader's rollback)
bool ota_busy(void);
void ota_line_too_long(void);         // the console dropped an over-long line: ends a running transfer

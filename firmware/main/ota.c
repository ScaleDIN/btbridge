// Firmware update over the console, written to the spare app slot while USB HID and Bluetooth keep running.
// Only the final restart interrupts the keyboards and mice (~2 s), so the browser console can update a dongle
// that carries the user's only keyboard and mouse (flash mode silences them for the whole update).
//
// Protocol (one line each way; the browser console in docs/console.html is the client):
//   ota begin <size> <sha256 hex>   -> "OTA ready <max bytes per data line>"  | "OTA error <why>"
//   ota data <offset> <base64>      -> "OTA ok <bytes received so far>"       | "OTA error <why>"
//   ota end                         -> "OTA done <new version>, restarting"   | "OTA error <why>"
//   ota abort                       -> "OTA aborted"
//   ota                             -> the "ota: ..." line from diag
// After any error the transfer is over: further data lines get "OTA error not started".
// The new image starts once; if it doesn't confirm its health (rescue, 8 s), the bootloader goes back to the
// old one on the next start (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"
#include "ota.h"

static const char *TAG = "ota";

static esp_ota_handle_t s_h;
static const esp_partition_t *s_part;
static bool s_active;
static uint32_t s_size, s_got;
static uint8_t s_want[32];
static mbedtls_sha256_context s_sha;
static uint8_t s_buf[OTA_CHUNK_MAX + 4];

bool ota_busy(void) { return s_active; }

static void stop(void)
{
    if (s_active) {
        esp_ota_abort(s_h);
        mbedtls_sha256_free(&s_sha);
    }
    s_active = false;
}

static void fail(const char *why, esp_err_t err)
{
    stop();
    if (err != ESP_OK) printf("OTA error %s (%s)\n", why, esp_err_to_name(err));
    else printf("OTA error %s\n", why);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void begin(const char *args)
{
    stop();                                            // a new begin replaces a transfer that was left hanging
    unsigned long size = 0;
    char hex[72] = "";
    if (sscanf(args, "%lu %70s", &size, hex) != 2 || strlen(hex) != 64) {
        fail("usage: ota begin <size> <sha256 hex>", ESP_OK);
        return;
    }
    for (int i = 0; i < 32; i++) {
        int hi = hexval(hex[2 * i]), lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) { fail("bad sha256", ESP_OK); return; }
        s_want[i] = (uint8_t)(hi << 4 | lo);
    }
    s_part = esp_ota_get_next_update_partition(NULL);
    if (!s_part) {                                     // still on the one-slot layout of 1.1.x
        fail("no spare app slot: install once with the installer (flash mode)", ESP_OK);
        return;
    }
    if (size < 1024 || size > s_part->size) { fail("wrong size", ESP_OK); return; }
    // Erase as we go (one 4 KB sector at a time) instead of the whole slot up front: no multi-second stall.
    esp_err_t err = esp_ota_begin(s_part, OTA_WITH_SEQUENTIAL_WRITES, &s_h);
    if (err == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
        fail("the dongle has just been updated: try again in 10 s", ESP_OK);
        return;
    }
    if (err != ESP_OK) { fail("begin", err); return; }
    mbedtls_sha256_init(&s_sha);
    mbedtls_sha256_starts(&s_sha, 0);
    s_active = true;
    s_size = size;
    s_got = 0;
    ESP_LOGI(TAG, "receiving %lu bytes into %s", size, s_part->label);
    printf("OTA ready %d\n", OTA_CHUNK_MAX);
}

static void data(const char *args)
{
    if (!s_active) { printf("OTA error not started\n"); return; }
    char *end;
    unsigned long off = strtoul(args, &end, 10);
    if (end == args || *end != ' ') { fail("bad data line", ESP_OK); return; }
    if (off != s_got) {
        char why[64];
        snprintf(why, sizeof why, "data out of order (got %lu, expected %lu)", off, (unsigned long)s_got);
        fail(why, ESP_OK);
        return;
    }
    const char *b64 = end + 1;
    size_t len = strcspn(b64, "\r\n ");
    size_t n = 0;
    if (len == 0 || len > OTA_LINE_B64_MAX ||
        mbedtls_base64_decode(s_buf, sizeof s_buf, &n, (const unsigned char *)b64, len) != 0 || n == 0) {
        fail("bad base64", ESP_OK);
        return;
    }
    if (s_got + n > s_size) { fail("more data than announced", ESP_OK); return; }
    esp_err_t err = esp_ota_write(s_h, s_buf, n);
    if (err != ESP_OK) { fail("write", err); return; }
    mbedtls_sha256_update(&s_sha, s_buf, n);
    s_got += n;
    printf("OTA ok %lu\n", (unsigned long)s_got);
}

static void finish(void)
{
    if (!s_active) { printf("OTA error not started\n"); return; }
    if (s_got != s_size) { fail("incomplete", ESP_OK); return; }
    uint8_t sum[32];
    mbedtls_sha256_finish(&s_sha, sum);
    if (memcmp(sum, s_want, 32) != 0) { fail("sha256 mismatch", ESP_OK); return; }
    mbedtls_sha256_free(&s_sha);
    s_active = false;
    esp_err_t err = esp_ota_end(s_h);                  // also checks the image itself (headers, its own hash)
    if (err != ESP_OK) { printf("OTA error image check (%s)\n", esp_err_to_name(err)); return; }
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(s_part, &d) != ESP_OK ||
        strcmp(d.project_name, esp_app_get_description()->project_name) != 0) {
        printf("OTA error not a BTBridge image\n");
        return;
    }
    err = esp_ota_set_boot_partition(s_part);
    if (err != ESP_OK) { printf("OTA error set boot slot (%s)\n", esp_err_to_name(err)); return; }
    printf("OTA done %s, restarting\n", d.version);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(300));                    // let the line reach the host
    esp_restart();
}

void ota_line_too_long(void)
{
    if (s_active) fail("line too long (bytes lost?)", ESP_OK);
}

void ota_print_status(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) {
        printf("ota: not available (one app slot: install once with the installer)\n");
        return;
    }
    printf("ota: running %s, spare %s (%lu KB)", run ? run->label : "?", next->label,
           (unsigned long)(next->size >> 10));
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    if (bad) printf(", last update in %s was undone", bad->label);
    printf("\n");
}

void ota_console(const char *line)
{
    const char *a = line + 3;                          // after "ota"
    while (*a == ' ') a++;
    if (strncmp(a, "data ", 5) == 0) data(a + 5);
    else if (strncmp(a, "begin ", 6) == 0) begin(a + 6);
    else if (strncmp(a, "end", 3) == 0) finish();
    else if (strncmp(a, "abort", 5) == 0) { stop(); printf("OTA aborted\n"); }
    else ota_print_status();
}

void ota_confirm(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "update confirmed (%s)", run->label);
    }
}

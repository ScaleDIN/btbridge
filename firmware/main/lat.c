#include "lat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"

#define N_SAMPLES 1024
#define N_FIFO    32

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int32_t s_samples[LAT_COUNT][N_SAMPLES];
static uint32_t s_count[LAT_COUNT];              // total ever added (ring index = count % N)

static int64_t s_fifo[N_FIFO];
static uint32_t s_head, s_tail;

void lat_add(int which, int32_t us)
{
    if (which < 0 || which >= LAT_COUNT || us < 0) return;
    portENTER_CRITICAL(&s_mux);
    s_samples[which][s_count[which] % N_SAMPLES] = us;
    s_count[which]++;
    portEXIT_CRITICAL(&s_mux);
}

void lat_reset(void)
{
    portENTER_CRITICAL(&s_mux);
    memset(s_count, 0, sizeof s_count);
    s_head = s_tail = 0;
    portEXIT_CRITICAL(&s_mux);
}

void lat_notify_push(int64_t t)
{
    portENTER_CRITICAL(&s_mux);
    s_fifo[s_head % N_FIFO] = t;
    s_head++;
    if (s_head - s_tail > N_FIFO) s_tail = s_head - N_FIFO;   // overflow: drop oldest
    portEXIT_CRITICAL(&s_mux);
}

int64_t lat_notify_pop(void)
{
    int64_t t = 0;
    portENTER_CRITICAL(&s_mux);
    if (s_tail != s_head) t = s_fifo[s_tail++ % N_FIFO];
    portEXIT_CRITICAL(&s_mux);
    // A notification with no matching event would shift the pairing; anything this old is not ours.
    if (t && esp_timer_get_time() - t > 100000) t = 0;
    return t;
}

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return x < y ? -1 : x > y;
}

void lat_print(void)
{
    static const char *names[LAT_COUNT] = {
        "BT stack -> handler", "convert -> USB queue", "USB queue -> host", "total (notify->host)",
    };
    static int32_t tmp[N_SAMPLES];
    printf("latency in us over the last up-to-%d reports (lat reset to clear):\n", N_SAMPLES);
    printf("  %-22s %6s %7s %7s %7s %7s %7s\n", "stage", "n", "min", "median", "p95", "p99", "max");
    for (int w = 0; w < LAT_COUNT; w++) {
        portENTER_CRITICAL(&s_mux);
        uint32_t n = s_count[w] < N_SAMPLES ? s_count[w] : N_SAMPLES;
        memcpy(tmp, s_samples[w], n * sizeof tmp[0]);
        portEXIT_CRITICAL(&s_mux);
        if (!n) { printf("  %-22s %6u   (no samples)\n", names[w], 0u); continue; }
        qsort(tmp, n, sizeof tmp[0], cmp_i32);
        printf("  %-22s %6u %7ld %7ld %7ld %7ld %7ld\n", names[w], (unsigned)n, (long)tmp[0], (long)tmp[n / 2],
               (long)tmp[(n * 95) / 100], (long)tmp[(n * 99) / 100], (long)tmp[n - 1]);
    }
}

// Last-crash record. The panic output goes to UART0, which isn't wired to anything on the dongle, so a
// crash used to leave no trace. esp_panic_handler is wrapped (-Wl,--wrap, see CMakeLists.txt): before the
// normal handler runs, the reason, task and backtrace are copied to RTC memory, which survives the
// panic reset. The next boot keeps them for the console (`crash`, `diag`). Decode the addresses with
//   xtensa-esp32s3-elf-addr2line -pfiaC -e firmware/build/btbridge.elf <addresses>
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_debug_helpers.h"
#include "esp_cpu_utils.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xtensa_context.h"
#include "crashlog.h"

#define CRASH_MAGIC 0xC4A5B00Bu
#define CRASH_DEPTH 24

typedef struct {
    uint32_t magic;
    uint32_t count;              // crashes recorded since the last power-on
    int core;
    char reason[48];
    char task[16];
    uint32_t addr;
    int depth;
    uint32_t pc[CRASH_DEPTH];
} crash_t;

static RTC_NOINIT_ATTR crash_t s_rtc;   // written in the panic handler
static crash_t s_last;                  // what the previous boot left, copied at startup
static bool s_have;

static void IRAM_ATTR copy_str(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (src && esp_ptr_byte_accessible(src))
        for (; i + 1 < n && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

extern void __real_esp_panic_handler(panic_info_t *info);

void __wrap_esp_panic_handler(panic_info_t *info)
{
    uint32_t count = s_rtc.magic == CRASH_MAGIC ? s_rtc.count : 0;
    s_rtc.magic = 0;                                     // half-written record = no record
    s_rtc.count = count + 1;
    s_rtc.core = info->core;
    copy_str(s_rtc.reason, sizeof s_rtc.reason, info->reason);
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    copy_str(s_rtc.task, sizeof s_rtc.task, t ? pcTaskGetName(t) : "?");
    s_rtc.addr = (uint32_t)info->addr;
    s_rtc.depth = 0;
    const XtExcFrame *f = info->frame;
    if (f) {
        esp_backtrace_frame_t fr = { .pc = f->pc, .sp = f->a1, .next_pc = f->a0, .exc_frame = (void *)f };
        s_rtc.pc[s_rtc.depth++] = esp_cpu_process_stack_pc(fr.pc);
        while (s_rtc.depth < CRASH_DEPTH && fr.next_pc && esp_backtrace_get_next_frame(&fr))
            s_rtc.pc[s_rtc.depth++] = esp_cpu_process_stack_pc(fr.pc);
    }
    s_rtc.magic = CRASH_MAGIC;
    __real_esp_panic_handler(info);
}

void crashlog_init(void)
{
    if (s_rtc.magic != CRASH_MAGIC) return;
    s_last = s_rtc;
    s_have = true;
    s_rtc.magic = CRASH_MAGIC;   // keep the count; the next crash overwrites the rest
}

void crashlog_print(void)
{
    if (!s_have) { printf("no crash recorded since power-on\n"); return; }
    printf("last crash (%lu since power-on): %s, task \"%s\", core %d, addr 0x%08lx\nbacktrace:",
           (unsigned long)s_last.count, s_last.reason, s_last.task, s_last.core, (unsigned long)s_last.addr);
    for (int i = 0; i < s_last.depth && i < CRASH_DEPTH; i++) printf(" 0x%08lx", (unsigned long)s_last.pc[i]);
    printf("\n");
}

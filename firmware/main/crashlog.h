#pragma once
// Keeps the last crash (reason, task, backtrace) across the panic reset; see crashlog.c.
void crashlog_init(void);    // early in app_main
void crashlog_print(void);   // console `crash`, part of `diag`

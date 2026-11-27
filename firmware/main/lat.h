// Latency instrumentation for the BLE -> USB path (console: "lat", "lat reset").
//
//   t0  BLE notification delivered by Bluedroid (GATTC NOTIFY, BTC task)
//   t1  our input handler runs (esp_hidh event task)
//   t2  report queued on the USB endpoint
//   t3  host collected it (TinyUSB report-complete = IN transfer ACKed)
//
// dispatch = t1-t0, convert = t2-t1, usb = t3-t2, total = t3-t0. Radio time before t0
// (connection interval) is not visible here; see the per-device connection interval in "bt".
#pragma once
#include <stdint.h>

enum { LAT_DISPATCH, LAT_CONVERT, LAT_USB, LAT_TOTAL, LAT_COUNT };

void lat_add(int which, int32_t us);
void lat_print(void);
void lat_reset(void);

// FIFO of notification timestamps (one per GATTC notify, consumed by the matching esp_hidh event).
void    lat_notify_push(int64_t t);
int64_t lat_notify_pop(void);          // 0 = none / stale

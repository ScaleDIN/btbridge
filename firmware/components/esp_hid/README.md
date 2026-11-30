# esp_hid (patched copy of ESP-IDF 5.5.5 `components/esp_hid`)

A project component with the same name replaces IDF's own. Only change: `read_char()` / `read_descr()` in
`src/ble_hidh.c` clear the caller's output pointer first. Without that, a read that fails because the link
dropped during service discovery leaves the previous buffer (the device name, still in use) in `rdata`, and
the PnP-ID branch frees it: heap corruption, crash. A device that drops out while connecting could
crash-loop the dongle. When moving to a newer IDF, check whether upstream fixed it and delete this folder.

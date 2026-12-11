#pragma once

// =============================================================================
//  radio.h — one radio at a time: WiFi (web UI) or BLE (HID keyboard)
//
//  BLE and WiFi share both the radio and the heap on the ESP32. Running only one
//  of them keeps the heap comfortable and removes coexistence as a failure mode,
//  so the choice is stored in NVS and applied at boot: switching reboots the
//  device instead of tearing a radio down and building the other one up live,
//  which is where NimBLE/esp_wifi deinit tends to leave fragments behind.
//
//  The cost is a ~3 second restart, after which the vault is locked again and
//  needs the PIN (or master password).
// =============================================================================

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RADIO_WIFI = 0,      // station/AP + web management UI
    RADIO_BLE  = 1,      // BLE HID keyboard, no networking at all
} radio_mode_t;

// Call once at boot, before any radio is started
void         radio_load(void);

// Free NVS namespaces this firmware does not own when the partition gets tight
void         radio_nvs_housekeeping(void);

radio_mode_t radio_mode(void);
const char*  radio_mode_name(void);
bool         radio_is_wifi(void);

// Store the mode and restart so it takes effect with a clean heap.
// Returns false (without restarting) when the value could not be written.
bool radio_switch_to(radio_mode_t mode);

#ifdef __cplusplus
}
#endif

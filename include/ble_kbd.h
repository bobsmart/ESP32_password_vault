#pragma once

// =============================================================================
//  ble_kbd.h — the CYD as a Bluetooth LE HID keyboard
//
//  Lets the panel type a stored credential into another machine (a phone, a
//  laptop, a TV login screen) without retyping it: username, TAB, password.
//
//  HID over GATT (service 0x1812) built on NimBLE, because the Arduino BLE stack
//  needs far more RAM than is available next to WiFi, LVGL and the vault table.
//  Pairing is "Just Works" with bonding and LE Secure Connections: some hosts
//  (notably older Windows builds) will show a pairing prompt with no code.
//
//  Typing runs on its own task so the LVGL task never waits for the radio.
// =============================================================================

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Start advertising as a keyboard. Name is truncated to 20 characters.
void ble_kbd_begin(const char* name);

bool ble_kbd_is_connected(void);

// Queue "username TAB password". Returns false when no host is connected or the
// queue is busy; copying happens here, so the caller's buffers can go away.
bool ble_kbd_type_credentials(const char* user, const char* pass);

// Queue one field on its own (no TAB between): used by the per-field arrows
bool ble_kbd_type_text(const char* text);

// Queue a single key tap (see hid_map.h for codes)
bool ble_kbd_tap(uint8_t keycode, uint8_t modifier);

#ifdef __cplusplus
}
#endif

#pragma once

// =============================================================================
//  hid_map.h — ASCII to USB HID keyboard usage codes (US layout)
//
//  Pure C so the mapping can be checked on the host: a wrong code here types a
//  wrong character on the paired machine, which is hard to notice on the panel.
// =============================================================================

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HID_MOD_NONE   0x00
#define HID_MOD_LCTRL  0x01
#define HID_MOD_LSHIFT 0x02
#define HID_MOD_LALT   0x04

#define HID_KEY_TAB     0x2B
#define HID_KEY_ENTER   0x28
#define HID_KEY_ESC     0x29
#define HID_KEY_BACKSP  0x2A

// Maps a printable ASCII character (0x20..0x7E) to its key code and modifier.
// Returns false for anything that has no key on a US keyboard.
bool hid_map_ascii(char c, uint8_t* keycode, uint8_t* modifier);

#ifdef __cplusplus
}
#endif

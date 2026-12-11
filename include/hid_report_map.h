#pragma once

// =============================================================================
//  hid_report_map.h — HID report descriptor for a boot-style keyboard
//
//  Byte 0 : modifier bitmap (left/right ctrl, shift, alt, gui)
//  Byte 1 : reserved
//  Bytes 2..7 : up to six simultaneous key codes
//  Total: 64 bits, i.e. exactly the 8-byte input report ble_kbd.cpp sends.
//
//  Kept in a plain header so test/host/hid_report_map_test.cpp can parse it and
//  prove the descriptor and the report length agree.
// =============================================================================

#include <stdint.h>

static const uint8_t kHidReportMap[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x06,        // Usage (Keyboard)
    0xA1, 0x01,        // Collection (Application)
    0x05, 0x07,        //   Usage Page (Key Codes)
    0x19, 0xE0,        //   Usage Minimum (224)
    0x29, 0xE7,        //   Usage Maximum (231)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Variable, Absolute)   modifiers
    0x95, 0x01,        //   Report Count (1)
    0x75, 0x08,        //   Report Size (8)
    0x81, 0x01,        //   Input (Constant)                   reserved
    0x95, 0x06,        //   Report Count (6)
    0x75, 0x08,        //   Report Size (8)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x65,        //   Logical Maximum (101)
    0x05, 0x07,        //   Usage Page (Key Codes)
    0x19, 0x00,        //   Usage Minimum (0)
    0x29, 0x65,        //   Usage Maximum (101)
    0x81, 0x00,        //   Input (Data, Array)                six keys
    0xC0               // End Collection
};

#define HID_REPORT_MAP_LEN ((uint16_t)sizeof(kHidReportMap))
#define HID_INPUT_REPORT_BYTES 8

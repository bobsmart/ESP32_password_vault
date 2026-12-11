// Host test: parse the HID report descriptor and prove it matches the 8-byte
// input report that ble_kbd.cpp sends. A mismatch here is the classic reason a
// host silently ignores a BLE keyboard.
//   g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
//       test/host/hid_report_map_test.cpp -o /tmp/rm && /tmp/rm

#include <cstdio>
#include <cstring>

#include "hid_report_map.h"

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void) {
    uint32_t reportBits = 0;         // total bits of the input report
    int      inputItems = 0;
    int      collections = 0;
    uint32_t usagePage = 0;
    bool     sawKeyboardUsage = false;
    bool     sawGenericDesktop = false;

    uint32_t reportSize = 0, reportCount = 0;

    printf("--- walking %u descriptor bytes\n", (unsigned)HID_REPORT_MAP_LEN);

    for (uint16_t i = 0; i < HID_REPORT_MAP_LEN; ) {
        uint8_t prefix = kHidReportMap[i];
        if (prefix == 0xFE) { printf("  FAIL long items are not expected\n"); g_fail++; break; }

        uint8_t sizeCode = prefix & 0x03;
        uint8_t nbytes   = (sizeCode == 3) ? 4 : sizeCode;   // 0,1,2,3 -> 0,1,2,4
        uint8_t type     = (prefix >> 2) & 0x03;             // 0 main, 1 global, 2 local
        uint8_t tag      = (prefix >> 4) & 0x0F;

        uint32_t value = 0;
        for (uint8_t b = 0; b < nbytes; b++) {
            value |= (uint32_t)kHidReportMap[i + 1 + b] << (8 * b);
        }

        if (i + 1 + nbytes > HID_REPORT_MAP_LEN) {
            printf("  FAIL item at %u runs past the end\n", i);
            g_fail++;
            break;
        }

        if (type == 1) {                                  // global
            if (tag == 0x0) {                             // Usage Page
                usagePage = value;
                if (value == 0x01) sawGenericDesktop = true;   // Generic Desktop
            }
            if (tag == 0x7) reportSize = value;           // Report Size  (0x75)
            if (tag == 0x9) reportCount = value;          // Report Count (0x95)
        } else if (type == 2) {                           // local
            if (tag == 0x0 && value == 0x06) sawKeyboardUsage = true;   // Usage (Keyboard)
        } else if (type == 0) {                           // main
            if (tag == 0xA) collections++;                // Collection
            if (tag == 0xC) collections--;                // End Collection
            if (tag == 0x8) {                             // Input
                inputItems++;
                reportBits += reportSize * reportCount;
            }
        }

        i += (uint16_t)(1 + nbytes);
    }

    printf("--- structure\n");
    CHECK(sawGenericDesktop);
    CHECK(sawKeyboardUsage);
    CHECK(collections == 0);                 // every collection is closed
    CHECK(inputItems == 3);                  // modifiers, reserved byte, six keys

    printf("--- report size (%u bits) matches the %d-byte report\n",
           (unsigned)reportBits, HID_INPUT_REPORT_BYTES);
    CHECK(reportBits == HID_INPUT_REPORT_BYTES * 8);

    printf("\n%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

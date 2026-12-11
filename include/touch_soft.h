#pragma once

// =============================================================================
//  touch_soft.h — XPT2046 read over bit-banged SPI
//
//  Why: on the CYD the display is on HSPI (GPIO 13/12/14) and the touch
//  controller on VSPI (GPIO 25/32/39) — and the microSD card is ALSO on VSPI
//  (GPIO 18/19/23). One SPI peripheral cannot hold two pin sets at once, so the
//  moment the SD card is mounted on VSPI the touch controller stops responding.
//  The documented workaround is to drive the touch panel with software SPI,
//  which leaves VSPI entirely to the card.
//
//  Touch traffic is tiny (two 12-bit reads per poll), so bit-banging is fine.
// =============================================================================

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void touch_soft_begin(void);

// Reads the panel. Returns true when a press is present, with screen coordinates
// already mapped to the 320x240 landscape canvas.
bool touch_soft_read(uint16_t* x, uint16_t* y);

#ifdef __cplusplus
}
#endif

#include "hid_map.h"

// HID usage IDs for a US keyboard:
//   a..z = 0x04..0x1D   1..9 = 0x1E..0x26   0 = 0x27
//   punctuation follows the physical key row, shifted variants set LSHIFT.
bool hid_map_ascii(char c, uint8_t* keycode, uint8_t* modifier) {
    if (!keycode || !modifier) return false;

    *modifier = HID_MOD_NONE;

    if (c >= 'a' && c <= 'z') { *keycode = (uint8_t)(0x04 + (c - 'a')); return true; }
    if (c >= 'A' && c <= 'Z') { *keycode = (uint8_t)(0x04 + (c - 'A')); *modifier = HID_MOD_LSHIFT; return true; }
    if (c >= '1' && c <= '9') { *keycode = (uint8_t)(0x1E + (c - '1')); return true; }

    switch (c) {
        case '0':  *keycode = 0x27; return true;
        case ' ':  *keycode = 0x2C; return true;
        case '\t': *keycode = HID_KEY_TAB; return true;
        case '\n':
        case '\r': *keycode = HID_KEY_ENTER; return true;

        case '-':  *keycode = 0x2D; return true;
        case '_':  *keycode = 0x2D; *modifier = HID_MOD_LSHIFT; return true;
        case '=':  *keycode = 0x2E; return true;
        case '+':  *keycode = 0x2E; *modifier = HID_MOD_LSHIFT; return true;
        case '[':  *keycode = 0x2F; return true;
        case '{':  *keycode = 0x2F; *modifier = HID_MOD_LSHIFT; return true;
        case ']':  *keycode = 0x30; return true;
        case '}':  *keycode = 0x30; *modifier = HID_MOD_LSHIFT; return true;
        case '\\': *keycode = 0x31; return true;
        case '|':  *keycode = 0x31; *modifier = HID_MOD_LSHIFT; return true;
        case ';':  *keycode = 0x33; return true;
        case ':':  *keycode = 0x33; *modifier = HID_MOD_LSHIFT; return true;
        case '\'': *keycode = 0x34; return true;
        case '"':  *keycode = 0x34; *modifier = HID_MOD_LSHIFT; return true;
        case '`':  *keycode = 0x35; return true;
        case '~':  *keycode = 0x35; *modifier = HID_MOD_LSHIFT; return true;
        case ',':  *keycode = 0x36; return true;
        case '<':  *keycode = 0x36; *modifier = HID_MOD_LSHIFT; return true;
        case '.':  *keycode = 0x37; return true;
        case '>':  *keycode = 0x37; *modifier = HID_MOD_LSHIFT; return true;
        case '/':  *keycode = 0x38; return true;
        case '?':  *keycode = 0x38; *modifier = HID_MOD_LSHIFT; return true;

        // shifted number row
        case '!':  *keycode = 0x1E; *modifier = HID_MOD_LSHIFT; return true;
        case '@':  *keycode = 0x1F; *modifier = HID_MOD_LSHIFT; return true;
        case '#':  *keycode = 0x20; *modifier = HID_MOD_LSHIFT; return true;
        case '$':  *keycode = 0x21; *modifier = HID_MOD_LSHIFT; return true;
        case '%':  *keycode = 0x22; *modifier = HID_MOD_LSHIFT; return true;
        case '^':  *keycode = 0x23; *modifier = HID_MOD_LSHIFT; return true;
        case '&':  *keycode = 0x24; *modifier = HID_MOD_LSHIFT; return true;
        case '*':  *keycode = 0x25; *modifier = HID_MOD_LSHIFT; return true;
        case '(':  *keycode = 0x26; *modifier = HID_MOD_LSHIFT; return true;
        case ')':  *keycode = 0x27; *modifier = HID_MOD_LSHIFT; return true;

        default: return false;
    }
}

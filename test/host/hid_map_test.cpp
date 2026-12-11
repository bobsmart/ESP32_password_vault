// Host test for the ASCII -> HID usage mapping.
//   g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
//       test/host/hid_map_test.cpp src/hid_map.cpp -o /tmp/hm && /tmp/hm
//
// The expected layout is written out independently from the USB HID tables, so a
// wrong entry in hid_map.cpp cannot hide by agreeing with itself.

#include <cstdio>
#include <cstring>

#include "hid_map.h"

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

// keycode -> { unshifted, shifted } for a US keyboard
struct KeyDef { uint8_t code; char plain; char shifted; };

static const KeyDef kLayout[] = {
    {0x04,'a','A'},{0x05,'b','B'},{0x06,'c','C'},{0x07,'d','D'},{0x08,'e','E'},
    {0x09,'f','F'},{0x0A,'g','G'},{0x0B,'h','H'},{0x0C,'i','I'},{0x0D,'j','J'},
    {0x0E,'k','K'},{0x0F,'l','L'},{0x10,'m','M'},{0x11,'n','N'},{0x12,'o','O'},
    {0x13,'p','P'},{0x14,'q','Q'},{0x15,'r','R'},{0x16,'s','S'},{0x17,'t','T'},
    {0x18,'u','U'},{0x19,'v','V'},{0x1A,'w','W'},{0x1B,'x','X'},{0x1C,'y','Y'},
    {0x1D,'z','Z'},
    {0x1E,'1','!'},{0x1F,'2','@'},{0x20,'3','#'},{0x21,'4','$'},{0x22,'5','%'},
    {0x23,'6','^'},{0x24,'7','&'},{0x25,'8','*'},{0x26,'9','('},{0x27,'0',')'},
    {0x2C,' ',0},
    {0x2D,'-','_'},{0x2E,'=','+'},{0x2F,'[','{'},{0x30,']','}'},{0x31,'\\','|'},
    {0x33,';',':'},{0x34,'\'','"'},{0x35,'`','~'},
    {0x36,',','<'},{0x37,'.','>'},{0x38,'/','?'},
};

static char lookup(uint8_t code, uint8_t mod) {
    for (size_t i = 0; i < sizeof(kLayout) / sizeof(kLayout[0]); i++) {
        if (kLayout[i].code != code) continue;
        if (mod & HID_MOD_LSHIFT) return kLayout[i].shifted;
        return kLayout[i].plain;
    }
    return 0;
}

int main(void) {
    printf("--- every printable ASCII character maps to the right key\n");
    for (int c = 0x20; c <= 0x7E; c++) {
        uint8_t key = 0, mod = 0;
        bool ok = hid_map_ascii((char)c, &key, &mod);
        if (!ok) {
            g_checks++;
            g_fail++;
            printf("  FAIL no mapping for 0x%02X '%c'\n", c, c);
            continue;
        }
        char back = lookup(key, mod);
        g_checks++;
        if (back != (char)c) {
            g_fail++;
            printf("  FAIL '%c' (0x%02X) -> key 0x%02X mod 0x%02X -> '%c'\n",
                   c, c, key, mod, back ? back : '?');
        }
    }

    printf("--- modifier is only ever shift or none\n");
    for (int c = 0x20; c <= 0x7E; c++) {
        uint8_t key = 0, mod = 0;
        if (!hid_map_ascii((char)c, &key, &mod)) continue;
        CHECK(mod == HID_MOD_NONE || mod == HID_MOD_LSHIFT);
    }

    printf("--- control characters used by the typing sequence\n");
    {
        uint8_t key = 0, mod = 0;
        CHECK(hid_map_ascii('\t', &key, &mod) && key == HID_KEY_TAB && mod == HID_MOD_NONE);
        CHECK(hid_map_ascii('\n', &key, &mod) && key == HID_KEY_ENTER);
        CHECK(hid_map_ascii('\r', &key, &mod) && key == HID_KEY_ENTER);
    }

    printf("--- unmappable input is rejected\n");
    {
        uint8_t key = 0, mod = 0;
        CHECK(!hid_map_ascii((char)0x7F, &key, &mod));   // DEL
        CHECK(!hid_map_ascii((char)0x01, &key, &mod));   // SOH
        CHECK(!hid_map_ascii((char)0xE9, &key, &mod));   // é (non-ASCII byte)
        CHECK(!hid_map_ascii('a', NULL, &mod));
        CHECK(!hid_map_ascii('a', &key, NULL));
    }

    printf("--- sample passwords\n");
    {
        const char* samples[] = { "P4ssw0rd!#2024", "hunter2", "a-b_c=d:e", "~`[]{}\\|;'\",.<>/?" };
        for (size_t s = 0; s < sizeof(samples) / sizeof(samples[0]); s++) {
            bool all = true;
            for (const char* p = samples[s]; *p; p++) {
                uint8_t key = 0, mod = 0;
                if (!hid_map_ascii(*p, &key, &mod)) { all = false; break; }
                if (lookup(key, mod) != *p) { all = false; break; }
            }
            CHECK(all);
        }
    }

    printf("\n%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

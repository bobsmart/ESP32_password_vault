// Host test for the password generator and the rotation history in the note field.
//   g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
//       test/host/vault_gen_test.cpp src/vault_port.cpp -o /tmp/vg && /tmp/vg

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>

#include "vault_port.h"

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_STR(a, b) do { \
    g_checks++; \
    if (strcmp((a), (b)) != 0) { \
        g_fail++; \
        printf("  FAIL %s:%d\n    got      \"%s\"\n    expected \"%s\"\n", __FILE__, __LINE__, (a), (b)); \
    } \
} while (0)

// deterministic generators for the tests
static uint32_t s_seed = 12345;
static uint32_t rng_lcg(void) { s_seed = s_seed * 1664525u + 1013904223u; return s_seed; }

static uint32_t rng_zero(void) { return 0; }              // always picks index 0
static uint32_t rng_max(void)  { static int flip = 0; return (flip++ & 1) ? 0xFFFFFFFFu : 0x7FFFFFFFu; }

static bool has_class(const char* s, const char* set) {
    for (; *s; s++) if (strchr(set, *s)) return true;
    return false;
}

static const char* LOWER = "abcdefghijklmnopqrstuvwxyz";
static const char* UPPER = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char* DIGIT = "0123456789";
static const char* SPEC  = "!@#$%^&*()-_=+[]{}:;,.?/<>~";

int main(void) {
    char pw[VP_PASS_MAX + 8];

    printf("--- generator: length and character classes\n");
    {
        const struct { unsigned classes; const char* name; } cases[] = {
            { VP_CLASS_LOWER, "lower" },
            { VP_CLASS_UPPER, "upper" },
            { VP_CLASS_DIGIT, "digits" },
            { VP_CLASS_SPECIAL, "special" },
            { VP_CLASS_ALL, "all" },
        };

        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            for (int len = VP_PASS_MIN; len <= VP_PASS_MAX; len += 7) {
                int n = vport_generate_password(pw, sizeof(pw), len, cases[i].classes, rng_lcg);
                if (n != len) { g_checks++; g_fail++; printf("  FAIL %s len %d -> %d\n", cases[i].name, len, n); continue; }
                CHECK((int)strlen(pw) == len);

                bool only_selected = true;
                for (const char* c = pw; *c; c++) {
                    bool ok = false;
                    if ((cases[i].classes & VP_CLASS_LOWER)   && strchr(LOWER, *c)) ok = true;
                    if ((cases[i].classes & VP_CLASS_UPPER)   && strchr(UPPER, *c)) ok = true;
                    if ((cases[i].classes & VP_CLASS_DIGIT)   && strchr(DIGIT, *c)) ok = true;
                    if ((cases[i].classes & VP_CLASS_SPECIAL) && strchr(SPEC,  *c)) ok = true;
                    if (!ok) only_selected = false;
                }
                CHECK(only_selected);
            }
        }
    }

    printf("--- generator: every selected class appears at least once\n");
    {
        for (int round = 0; round < 500; round++) {
            int n = vport_generate_password(pw, sizeof(pw), 12, VP_CLASS_ALL, rng_lcg);
            CHECK(n == 12);
            CHECK(has_class(pw, LOWER));
            CHECK(has_class(pw, UPPER));
            CHECK(has_class(pw, DIGIT));
            CHECK(has_class(pw, SPEC));
        }
    }

    printf("--- generator: extreme rng values still respect the classes\n");
    {
        vport_generate_password(pw, sizeof(pw), 8, VP_CLASS_DIGIT, rng_zero);
        CHECK(strlen(pw) == 8);
        for (const char* c = pw; *c; c++) CHECK(strchr(DIGIT, *c) != NULL);

        vport_generate_password(pw, sizeof(pw), 16, VP_CLASS_ALL, rng_max);
        CHECK(strlen(pw) == 16);
        CHECK(has_class(pw, LOWER) && has_class(pw, UPPER) && has_class(pw, DIGIT) && has_class(pw, SPEC));
    }

    printf("--- generator: distribution is not stuck (sanity, not a statistics test)\n");
    {
        int seen_lower = 0, seen_digit = 0, seen_spec = 0;
        for (int i = 0; i < 200; i++) {
            vport_generate_password(pw, sizeof(pw), 20, VP_CLASS_ALL, rng_lcg);
            if (strchr(pw, 'q')) seen_lower++;
            if (strchr(pw, '7')) seen_digit++;
            if (strchr(pw, '#')) seen_spec++;
        }
        CHECK(seen_lower > 0);
        CHECK(seen_digit > 0);
        CHECK(seen_spec > 0);
    }

    printf("--- generator: rejects bad arguments\n");
    {
        CHECK(vport_generate_password(pw, sizeof(pw), VP_PASS_MIN - 1, VP_CLASS_ALL, rng_lcg) == -1);
        CHECK(vport_generate_password(pw, sizeof(pw), VP_PASS_MAX + 1, VP_CLASS_ALL, rng_lcg) == -1);
        CHECK(vport_generate_password(pw, sizeof(pw), 16, 0, rng_lcg) == -1);
        CHECK(vport_generate_password(pw, sizeof(pw), 16, VP_CLASS_ALL, NULL) == -1);
        CHECK(vport_generate_password(NULL, 32, 16, VP_CLASS_ALL, rng_lcg) == -1);
        char tiny[10];
        CHECK(vport_generate_password(tiny, sizeof(tiny), 16, VP_CLASS_ALL, rng_lcg) == -1);
        CHECK(vport_generate_password(tiny, sizeof(tiny), 9, VP_CLASS_ALL, rng_lcg) == 9);
    }

    printf("--- history: first rotation on an empty note\n");
    {
        char note[VAULT_NOTE_LEN] = "";
        vport_append_password_history(note, sizeof(note), "abc123", 2);
        CHECK_STR(note, "prev: abc123");
    }

    printf("--- history: keeps the user's own text\n");
    {
        char note[VAULT_NOTE_LEN] = "work, main";
        vport_append_password_history(note, sizeof(note), "abc123", 2);
        CHECK_STR(note, "work, main | prev: abc123");
    }

    printf("--- history: two rotations, then the oldest falls off\n");
    {
        char note[VAULT_NOTE_LEN] = "note";
        vport_append_password_history(note, sizeof(note), "pass1", 2);
        CHECK_STR(note, "note | prev: pass1");

        vport_append_password_history(note, sizeof(note), "pass2", 2);
        CHECK_STR(note, "note | prev: pass1 | prev: pass2");

        vport_append_password_history(note, sizeof(note), "pass3", 2);
        CHECK_STR(note, "note | prev: pass2 | prev: pass3");
        CHECK(strstr(note, "pass1") == NULL);
    }

    printf("--- history: a long user note is trimmed, the history still gets in\n");
    {
        char note[VAULT_NOTE_LEN];
        memset(note, 'A', sizeof(note) - 1);
        note[sizeof(note) - 1] = '\0';

        vport_append_password_history(note, sizeof(note), "abc123", 2);
        CHECK(strlen(note) < sizeof(note));
        CHECK(strstr(note, "prev: abc123") != NULL);
        CHECK(note[0] == 'A');                       // as much user text as fits is kept

        // rotating again still fits and keeps the newest
        vport_append_password_history(note, sizeof(note), "def456", 2);
        CHECK(strlen(note) < sizeof(note));
        CHECK(strstr(note, "prev: def456") != NULL);
        CHECK(note[0] == 'A');
    }

    printf("--- history: a password too long for the field is refused, not truncated\n");
    {
        char note[VAULT_NOTE_LEN] = "small";
        char old[VAULT_PASS_LEN];
        memset(old, 'x', sizeof(old) - 1);
        old[sizeof(old) - 1] = '\0';                  // 95 chars + "prev: " > 96

        vport_append_password_history(note, sizeof(note), old, 2);
        CHECK_STR(note, "small");                     // unchanged: a partial password
                                                      // would be worse than none
        CHECK(strstr(note, "prev:") == NULL);
    }

    printf("--- history: a 64 character password (generator maximum) does fit\n");
    {
        char note[VAULT_NOTE_LEN] = "";
        char old[65];
        memset(old, 'z', sizeof(old) - 1);
        old[sizeof(old) - 1] = '\0';

        vport_append_password_history(note, sizeof(note), old, 2);
        CHECK(strlen(note) == strlen("prev: ") + 64);
        CHECK(strstr(note, "prev: zzzz") != NULL);
    }

    printf("--- history: ignores empty or absent input\n");
    {
        char note[VAULT_NOTE_LEN] = "unchanged";
        vport_append_password_history(note, sizeof(note), "", 2);
        CHECK_STR(note, "unchanged");
        vport_append_password_history(note, sizeof(note), NULL, 2);
        CHECK_STR(note, "unchanged");
        vport_append_password_history(NULL, 0, "x", 2);   // must not crash
        CHECK(true);
    }

    printf("--- history: separator handling is stable across repeats\n");
    {
        char note[VAULT_NOTE_LEN] = "";
        vport_append_password_history(note, sizeof(note), "a1", 4);
        vport_append_password_history(note, sizeof(note), "a2", 4);
        vport_append_password_history(note, sizeof(note), "a3", 4);
        CHECK_STR(note, "prev: a1 | prev: a2 | prev: a3");
        CHECK(strstr(note, "|  |") == NULL);          // no doubled separators
    }

    printf("\n%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

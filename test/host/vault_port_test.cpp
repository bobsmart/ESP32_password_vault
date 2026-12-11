// Host test for the CSV / JSON import-export parsers.
//   g++ -std=gnu++17 -fsanitize=address,undefined -Iinclude \
//       test/host/vault_port_test.cpp src/vault_port.cpp -o /tmp/vp && /tmp/vp

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

#include "vault_port.h"

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_STR(a, b) do { \
    g_checks++; \
    if (strcmp((a), (b)) != 0) { \
        g_fail++; \
        printf("  FAIL %s:%d  \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); \
    } \
} while (0)

// Mirrors lv_txt.c::_lv_txt_is_cmd() so the test can prove that the markup we
// generate is understood by LVGL's parser: command characters disappear, text
// between "#RRGGBB " and the closing "#" is coloured, and "##" yields one '#'.
static void render_recolor(const char* txt, std::string* visible, std::string* colour) {
    int state = 0;          // 0 wait, 1 parameter, 2 in command
    bool coloured = false;

    for (const char* c = txt; *c; c++) {
        bool is_cmd = false;

        if (*c == '#') {
            if (state == 0)      { state = 1; is_cmd = true; }
            else if (state == 1) { state = 0; is_cmd = false; }      // escaped '#'
            else if (state == 2) { state = 0; is_cmd = true; coloured = false; }
        }
        if (state == 1) {
            if (*c == ' ') { state = 2; coloured = true; }
            is_cmd = true;
        }

        if (is_cmd) continue;
        visible->push_back(*c);
        colour->push_back(coloured ? 'b' : 'd');
    }
}

static vault_entry_t g_e[16];

static void group(const char* name) { printf("--- %s\n", name); }

int main(void) {
    // ------------------------------------------------------------------ CSV
    group("csv: header, quoting, CRLF, blank lines, extra column");
    {
        const char* csv =
            "name,username,password,note,extra\r\n"
            "GitHub,octocat,hunter2,\"work, main\",x\r\n"
            "\r\n"
            "\"Bank, Inc\",me,\"pa\"\"ss\",\n"
            "Plain,,,    \r\n";
        int n = vport_parse_csv(csv, g_e, 16);
        CHECK(n == 3);
        CHECK_STR(g_e[0].name, "GitHub");
        CHECK_STR(g_e[0].user, "octocat");
        CHECK_STR(g_e[0].pass, "hunter2");
        CHECK_STR(g_e[0].note, "work, main");
        CHECK_STR(g_e[1].name, "Bank, Inc");
        CHECK_STR(g_e[1].pass, "pa\"ss");
        CHECK_STR(g_e[2].name, "Plain");
        CHECK_STR(g_e[2].pass, "");
    }

    group("csv: no header row");
    {
        const char* csv = "solo,user,pw,note\n";
        int n = vport_parse_csv(csv, g_e, 16);
        CHECK(n == 1);
        CHECK_STR(g_e[0].name, "solo");
    }

    group("csv: header only, empty input, html, json");
    {
        CHECK(vport_parse_csv("name,username,password,note\n", g_e, 16) == 0);
        CHECK(vport_parse_csv("", g_e, 16) == 0);
        CHECK(vport_parse_csv("   \n\n", g_e, 16) == 0);
        CHECK(vport_parse_csv("<!DOCTYPE html><html>", g_e, 16) == -1);
        CHECK(vport_parse_csv("[{\"name\":\"x\"}]", g_e, 16) == -1);
    }

    group("csv: capacity limit and field clamping");
    {
        char big[VAULT_PASS_LEN * 3];
        memset(big, 'A', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\0';

        char line[512];
        snprintf(line, sizeof(line), "%s,u,p,n\n", big);
        int n = vport_parse_csv(line, g_e, 16);
        CHECK(n == 1);
        CHECK(strlen(g_e[0].name) == VAULT_NAME_LEN - 1);   // clamped, not overflowed

        const char* many =
            "a,u,p,n\nb,u,p,n\nc,u,p,n\n";
        CHECK(vport_parse_csv(many, g_e, 2) == 2);
    }

    // ----------------------------------------------------------------- JSON
    group("json: aliases, escapes and unknown keys");
    {
        const char* js =
            "[{\"title\":\"GitHub\",\"username\":\"octo\",\"password\":\"p\\\"w\","
             "\"notes\":\"line1\\nline2\",\"extra\":{\"deep\":[1,2,\"x\"]}},"
             "{\"name\":\"Bank\",\"login\":\"me\",\"pass\":\"s3cret\",\"comment\":\"\"}]";
        int n = vport_parse_json(js, g_e, 16);
        CHECK(n == 2);
        CHECK_STR(g_e[0].name, "GitHub");
        CHECK_STR(g_e[0].user, "octo");
        CHECK_STR(g_e[0].pass, "p\"w");
        CHECK_STR(g_e[0].note, "line1\nline2");
        CHECK_STR(g_e[1].name, "Bank");
        CHECK_STR(g_e[1].user, "me");
        CHECK_STR(g_e[1].pass, "s3cret");
    }

    group("json: single object, unicode escape, bad input");
    {
        const char* one = "{\"name\":\"caf\\u00e9\",\"user\":\"u\",\"pass\":\"p\"}";
        CHECK(vport_parse_json(one, g_e, 16) == 1);
        CHECK(strstr(g_e[0].name, "caf") != NULL);

        CHECK(vport_parse_json("not json at all", g_e, 16) == -1);
        CHECK(vport_parse_json("[]", g_e, 16) == 0);
        CHECK(vport_looks_like_json("  [ {\"a\":1} ]"));
        CHECK(!vport_looks_like_json("name,user\n"));
    }

    // ---------------------------------------------------------- round trips
    group("csv: format then parse");
    {
        vault_entry_t in[2];
        memset(in, 0, sizeof(in));
        snprintf(in[0].name, sizeof(in[0].name), "Quote,\"Inc\"");
        snprintf(in[0].user, sizeof(in[0].user), "user");
        snprintf(in[0].pass, sizeof(in[0].pass), "p,w\"x");
        snprintf(in[0].note, sizeof(in[0].note), "multi\nline");
        snprintf(in[1].name, sizeof(in[1].name), "second");

        char buf[1024];
        int len = vport_format_csv(in, 2, buf, sizeof(buf));
        CHECK(len > 0);
        CHECK((size_t)len == strlen(buf));

        int n = vport_parse_csv(buf, g_e, 16);
        CHECK(n == 2);
        CHECK_STR(g_e[0].name, "Quote,\"Inc\"");
        CHECK_STR(g_e[0].pass, "p,w\"x");
        CHECK_STR(g_e[0].note, "multi\nline");
        CHECK_STR(g_e[1].name, "second");
    }

    group("json: format then parse");
    {
        vault_entry_t in[2];
        memset(in, 0, sizeof(in));
        snprintf(in[0].name, sizeof(in[0].name), "Quote\"Name");
        snprintf(in[0].user, sizeof(in[0].user), "u\\ser");
        snprintf(in[0].pass, sizeof(in[0].pass), "tab\there");
        snprintf(in[0].note, sizeof(in[0].note), "nl\nhere");
        snprintf(in[1].name, sizeof(in[1].name), "two");

        char buf[1024];
        int len = vport_format_json(in, 2, buf, sizeof(buf));
        CHECK(len > 0);
        CHECK((size_t)len == strlen(buf));
        CHECK(buf[0] == '[');
        CHECK(buf[len - 2] == ']');

        int n = vport_parse_json(buf, g_e, 16);
        CHECK(n == 2);
        CHECK_STR(g_e[0].name, "Quote\"Name");
        CHECK_STR(g_e[0].user, "u\\ser");
        CHECK_STR(g_e[0].pass, "tab\there");
        CHECK_STR(g_e[0].note, "nl\nhere");
        CHECK_STR(g_e[1].name, "two");
        CHECK_STR(g_e[1].pass, "");
    }

    group("row writers: no header, no separator");
    {
        vault_entry_t e;
        memset(&e, 0, sizeof(e));
        snprintf(e.name, sizeof(e.name), "N,a");
        snprintf(e.user, sizeof(e.user), "u");
        snprintf(e.pass, sizeof(e.pass), "p");
        snprintf(e.note, sizeof(e.note), "n");

        char row[256];
        int len = vport_format_csv_row(&e, row, sizeof(row));
        CHECK(len == (int)strlen(row));
        CHECK_STR(row, "\"N,a\",u,p,n");          // header would start with "name,"

        len = vport_format_json_row(&e, row, sizeof(row));
        CHECK(len == (int)strlen(row));
        CHECK(row[0] == ' ' && row[1] == ' ' && row[2] == '{');
        CHECK(row[len - 1] == '}');
        CHECK(strstr(row, "\"name\":\"N,a\"") != NULL);
    }

    group("password recolour: digits wrapped, '#' escaped");
    {
        char o[512];
        int len = vport_recolor_digits("abc123def", "3BA9FF", o, sizeof(o));
        CHECK(len == (int)strlen(o));
        CHECK_STR(o, "abc#3BA9FF 123#def");

        CHECK(vport_recolor_digits("123456", "3BA9FF", o, sizeof(o)) > 0);
        CHECK_STR(o, "#3BA9FF 123456#");

        CHECK(vport_recolor_digits("no digits", "3BA9FF", o, sizeof(o)) > 0);
        CHECK_STR(o, "no digits");

        // two runs separated by a letter
        CHECK(vport_recolor_digits("a1b2", "3BA9FF", o, sizeof(o)) > 0);
        CHECK_STR(o, "a#3BA9FF 1#b#3BA9FF 2#");

        // literal '#' must be doubled, never mistaken for a colour command
        CHECK(vport_recolor_digits("p#ss7", "3BA9FF", o, sizeof(o)) > 0);
        CHECK_STR(o, "p##ss#3BA9FF 7#");

        CHECK(vport_recolor_digits("", "3BA9FF", o, sizeof(o)) == 0);
        CHECK_STR(o, "");
        CHECK(vport_recolor_digits(NULL, "3BA9FF", o, sizeof(o)) == 0);

        // a full-width password still fits in the panel-sized buffer main.cpp uses
        char pw[VAULT_PASS_LEN];
        memset(pw, '9', sizeof(pw) - 1);
        pw[sizeof(pw) - 1] = '\0';
        char big[VAULT_PASS_LEN * 12];
        CHECK(vport_recolor_digits(pw, "3BA9FF", big, sizeof(big)) > 0);

        char tight[16];
        CHECK(vport_recolor_digits("aaaaaa1111", "3BA9FF", tight, sizeof(tight)) == -1);
    }

    group("password recolour: renders back to the same text");
    {
        char o[512];
        const char* samples[] = {
            "abc123def", "123456", "no digits", "a1b2", "p#ss7",
            "P4ssw0rd!#2024", "1a2b3c4d5e6f", "####", "a#1#b", "x9"
        };

        for (size_t k = 0; k < sizeof(samples) / sizeof(samples[0]); k++) {
            int len = vport_recolor_digits(samples[k], "3BA9FF", o, sizeof(o));
            CHECK(len > 0);

            std::string vis, col;
            render_recolor(o, &vis, &col);

            CHECK(vis == samples[k]);                       // nothing lost or added
            CHECK(vis.size() == col.size());

            for (size_t i = 0; i < vis.size(); i++) {       // digits are the only blue text
                bool digit = vis[i] >= '0' && vis[i] <= '9';
                CHECK(col[i] == (digit ? 'b' : 'd'));
            }
        }
    }

    group("search matcher: case-insensitive substring");
    {
        CHECK(vport_contains_ci("GitHub", "git"));
        CHECK(vport_contains_ci("GitHub", "HUB"));
        CHECK(vport_contains_ci("GitHub", "tHu"));
        CHECK(vport_contains_ci("GitHub", "GitHub"));
        CHECK(!vport_contains_ci("GitHub", "xyz"));
        CHECK(vport_contains_ci("GitHub", ""));          // empty filter shows everything
        CHECK(vport_contains_ci("GitHub", nullptr));
        CHECK(!vport_contains_ci(nullptr, "git"));
        CHECK(vport_contains_ci(nullptr, ""));

        // partial-match traps: a naive matcher restarts the needle mid-haystack
        CHECK(vport_contains_ci("aaab", "aab"));
        CHECK(vport_contains_ci("abababc", "ababc"));
        CHECK(!vport_contains_ci("ab", "abc"));

        // an empty haystack only matches an empty needle
        CHECK(!vport_contains_ci("", "a"));
        CHECK(vport_contains_ci("", ""));

        // real entry fields, as searched on the device
        CHECK(vport_contains_ci("work, main", "WORK"));
        CHECK(vport_contains_ci("octocat@example.com", "example"));
        CHECK(vport_contains_ci("P4ssw0rd!#2024", "2024"));

        // digits and punctuation are matched literally
        CHECK(!vport_contains_ci("P4ssw0rd", "p4ssw0rd!#"));
        CHECK(vport_contains_ci("a-b_c=d", "-b_"));
    }

    group("writers: buffer too small");
    {
        char tiny[40];
        vault_entry_t in[1];
        memset(in, 0, sizeof(in));
        snprintf(in[0].name, sizeof(in[0].name), "x");
        CHECK(vport_format_csv(in, 1, tiny, sizeof(tiny)) == -1);
        CHECK(vport_format_json(in, 1, tiny, sizeof(tiny)) == -1);
    }

    printf("\n%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

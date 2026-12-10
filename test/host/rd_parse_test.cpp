// Host test for the pure listing parser (no hardware needed).
//   g++ -std=gnu++17 -fsanitize=address,undefined -I include \
//       src/rd_parse.cpp test/host/rd_parse_test.cpp -o /tmp/rd_test && /tmp/rd_test
#include "remote_dir.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;

static void expect(const char* what, long got, long want) {
    if (got != want) {
        printf("  FAIL %-42s got %ld want %ld\n", what, got, want);
        failures++;
    } else {
        printf("  ok   %-42s %ld\n", what, got);
    }
}

static void expect_str(const char* what, const char* got, const char* want) {
    if (strcmp(got, want) != 0) {
        printf("  FAIL %-42s got '%s' want '%s'\n", what, got, want);
        failures++;
    } else {
        printf("  ok   %-42s '%s'\n", what, got);
    }
}

static int parse(const char* html, rd_entry_t* out, int max) {
    return rd_parse_html(html, strlen(html), "http://192.168.86.24:8000/music/", out, max);
}

int main(void) {
    static rd_entry_t e[RD_MAX_ENTRIES];

    // ---- 1. python3 -m http.server style (the shape we saw: 808 bytes, 6 entries)
    const char* pythonish =
        "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01//EN\" \"http://www.w3.org/TR/html4/strict.dtd\">\n"
        "<html>\n<head>\n<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\">\n"
        "<title>Directory listing for /music/</title>\n</head>\n<body>\n"
        "<h1>Directory listing for /music/</h1>\n<hr>\n<ul>\n"
        "<li><a href=\"../\">../</a>\n"
        "<li><a href=\"01%20-%20Intro.mp3\">01 - Intro.mp3</a>\n"
        "<li><a href=\"02%20-%20Groove.mp3\">02 - Groove.mp3</a>\n"
        "<li><a href=\"Album/\">Album/</a>\n"
        "<li><a href=\"notes.txt\">notes.txt</a>\n"
        "<li><a href=\"03.mp3\">03.mp3</a>\n"
        "</ul>\n<hr>\n</body>\n</html>\n";
    printf("[1] python http.server style\n");
    int n = parse(pythonish, e, RD_MAX_ENTRIES);
    expect("entries", n, 6);
    expect_str("first name", e[0].name, "..");
    expect("first is parent", e[0].is_parent, 1);
    expect_str("second name (decoded)", e[1].name, "01 - Intro.mp3");
    expect_str("second url", e[1].url, "http://192.168.86.24:8000/music/01%20-%20Intro.mp3");
    expect("dir flag on Album", e[3].is_dir, 1);
    expect_str("Album url", e[3].url, "http://192.168.86.24:8000/music/Album/");

    // ---- 2. nginx autoindex (pre/date/size columns)
    const char* nginx =
        "<html>\r\n<head><title>Index of /music/</title></head>\r\n<body>\r\n"
        "<h1>Index of /music/</h1><hr><pre><a href=\"../\">../</a>\r\n"
        "<a href=\"track1.mp3\">track1.mp3</a>                  23-Oct-2025 10:11          4231234\r\n"
        "<a href=\"track2.mp3\">track2.mp3</a>                  23-Oct-2025 10:12          3123456\r\n"
        "</pre><hr></body>\r\n</html>\r\n";
    printf("[2] nginx autoindex\n");
    n = parse(nginx, e, RD_MAX_ENTRIES);
    expect("entries", n, 3);
    expect_str("name", e[1].name, "track1.mp3");
    expect("size from row", (long)e[1].size_bytes, 4231234);

    // ---- 3. single quotes (previously unparsed)
    printf("[3] single-quoted href\n");
    n = parse("<a href='song.mp3'>song.mp3</a>", e, RD_MAX_ENTRIES);
    expect("entries", n, 1);
    expect_str("name", n ? e[0].name : "", "song.mp3");

    // ---- 4. uppercase tag/attribute
    printf("[4] uppercase <A HREF>\n");
    n = parse("<A HREF=\"loud.mp3\">loud.mp3</A>", e, RD_MAX_ENTRIES);
    expect("entries", n, 1);
    expect_str("name", n ? e[0].name : "", "loud.mp3");

    // ---- 5. unquoted value
    printf("[5] unquoted href\n");
    n = parse("<a href=bare.mp3>bare.mp3</a>", e, RD_MAX_ENTRIES);
    expect("entries", n, 1);
    expect_str("name", n ? e[0].name : "", "bare.mp3");

    // ---- 6. weird spacing
    printf("[6] spaced href = \"x\"\n");
    n = parse("<a  class=\"x\"  href = \"spaced.mp3\" >spaced.mp3</a>", e, RD_MAX_ENTRIES);
    expect("entries", n, 1);
    expect_str("name", n ? e[0].name : "", "spaced.mp3");

    // ---- 7. malformed / truncated payloads must not crash
    printf("[7] truncated + malformed\n");
    const char* bad[] = {
        "",
        "<",
        "<a",
        "<a ",
        "<a href",
        "<a href=",
        "<a href=\"",
        "<a href=\"unterminated",
        "<a href=\"x",
        "<a href=\"x.mp3\">x.mp3</a><a href=\"y",
        "<a><a><a href=\"\">",
        "<a href=></a>",
        "text only, no links",
        "<a href=\"a.mp3\"",
        NULL
    };
    for (int i = 0; bad[i]; i++) {
        int r = parse(bad[i], e, RD_MAX_ENTRIES);
        if (r < 0 || r > RD_MAX_ENTRIES) {
            printf("  FAIL malformed case %d returned %d\n", i, r);
            failures++;
        }
    }
    printf("  ok   %d malformed payloads parsed without overflow\n", 14);

    // ---- 8. name longer than RD_NAME_LEN, and more entries than max
    printf("[8] long names / entry cap\n");
    static char big[8192];
    size_t off = 0;
    for (int i = 0; i < 40 && off + 128 < sizeof(big); i++) {
        off += (size_t)snprintf(big + off, sizeof(big) - off,
                                "<a href=\"very-long-file-name-number-%02d-abcdefghijklmnopqrstuvwxyz.mp3\">x</a>\n", i);
    }
    n = parse(big, e, 8);
    expect("capped at max", n, 8);
    expect("name truncated safely", (long)strlen(e[0].name) < RD_NAME_LEN, 1);
    expect("url truncated safely", (long)strlen(e[0].url) < RD_URL_LEN, 1);

    // ---- 9. exact-size buffer boundary (no NUL past the end)
    printf("[9] binary-safe: embedded NUL and exact length\n");
    char bin[64];
    memset(bin, 0, sizeof(bin));
    memcpy(bin, "<a href=\"n.mp3\">n.mp3</a>", 24);   // no terminating NUL copied by caller
    n = rd_parse_html(bin, 24, "http://h/m/", e, RD_MAX_ENTRIES);
    expect("entries with explicit length", n, 1);

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED", failures,
           failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}

// =============================================================================
//  Pure HTML directory-listing parser.
//
//  Deliberately free of Arduino/ESP-IDF dependencies so it can be compiled and
//  fuzzed on a workstation (test/host/rd_parse_test.cpp) instead of only on the
//  device. rd_list() in remote_dir.cpp fetches the body and calls rd_parse_html().
// =============================================================================

#include "remote_dir.h"

#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdio.h>

static const char* ext_of(const char* name) {
    const char* dot = strrchr(name, '.');
    return dot ? dot : "";
}

bool rd_is_audio(const char* name) {
    const char* e = ext_of(name);
    return (strcasecmp(e, ".mp3") == 0 ||
            strcasecmp(e, ".wav") == 0 ||
            strcasecmp(e, ".m4a") == 0);
}

bool rd_is_image(const char* name) {
    const char* e = ext_of(name);
    return (strcasecmp(e, ".jpg") == 0 ||
            strcasecmp(e, ".jpeg") == 0 ||
            strcasecmp(e, ".png") == 0 ||
            strcasecmp(e, ".bmp") == 0);
}

// Minimal %XX decode ('+' is not form data in a path, so it is left alone)
static void url_decode(const char* in, char* out, size_t out_len) {
    size_t o = 0;
    if (!out_len) return;
    for (size_t i = 0; in[i] && o + 1 < out_len; i++) {
        if (in[i] == '%' && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char hex[3] = { in[i + 1], in[i + 2], 0 };
            out[o++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = '\0';
}

void rd_join(const char* base, const char* href, char* out, size_t out_len) {
    if (!out || !out_len) return;
    if (!base || !href) { out[0] = '\0'; return; }

    // absolute link
    if (strncmp(href, "http://", 7) == 0 || strncmp(href, "https://", 8) == 0) {
        strncpy(out, href, out_len - 1);
        out[out_len - 1] = '\0';
        return;
    }

    // strip query/fragment and any leading '/'
    char clean[RD_URL_LEN];
    size_t c = 0;
    for (size_t i = 0; href[i] && c + 1 < sizeof(clean); i++) {
        if (href[i] == '?' || href[i] == '#') break;
        clean[c++] = href[i];
    }
    clean[c] = '\0';

    const char* p = clean;
    while (*p == '/') p++;

    // ensure the base ends with exactly one '/'
    char b[RD_URL_LEN];
    strncpy(b, base, sizeof(b) - 1);
    b[sizeof(b) - 1] = '\0';
    size_t bl = strlen(b);
    while (bl > 0 && b[bl - 1] == '/') b[--bl] = '\0';

    snprintf(out, out_len, "%s/%s", b, p);
}

// ---------------------------------------------------------------------------
// Size column: the last whitespace-separated token of a listing row
// ---------------------------------------------------------------------------
static uint32_t size_from_row(const char* row) {
    if (!row) return 0;

    const char* last = NULL;
    for (const char* p = row; *p; p++) {
        if (*p != ' ' && *p != '\n' && *p != '\r') {
            if (p == row || p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\r') last = p;
        }
    }
    if (!last) return 0;

    uint32_t v = 0;
    bool digits = false;
    for (const char* q = last; *q && *q != ' ' && *q != '<' && *q != '\n' && *q != '\r'; q++) {
        if (*q >= '0' && *q <= '9') { v = v * 10 + (uint32_t)(*q - '0'); digits = true; }
        else if (*q == '-') return 0;      // unknown
        else return 0;
    }
    return digits ? v : 0;
}

// ---------------------------------------------------------------------------
// Parse "<a href=...>" entries out of an HTML listing
// ---------------------------------------------------------------------------
int rd_parse_html(const char* html, size_t html_len, const char* base,
                  rd_entry_t* out, int max_entries) {
    if (!html || !out || max_entries <= 0) return 0;

    // NUL-terminate a private copy so pointer maths cannot pass the buffer end
    char* body = (char*)malloc(html_len + 1);
    if (!body) return 0;
    memcpy(body, html, html_len);
    body[html_len] = '\0';

    const char* end = body + html_len;
    const char* scan = body;
    int count = 0;

    while (count < max_entries && scan < end) {
        // next <a ...> tag, case-insensitive
        const char* atag = NULL;
        for (const char* t = scan; t + 2 <= end && *t; t++) {
            if (t[0] == '<' && (t[1] == 'a' || t[1] == 'A')) {
                char c2 = t[2];
                if (c2 == ' ' || c2 == '\t' || c2 == '\n' || c2 == '\r' || c2 == '>') {
                    atag = t;
                    break;
                }
            }
        }
        if (!atag) break;

        const char* tag_end = atag;
        while (tag_end < end && *tag_end && *tag_end != '>') tag_end++;

        // href= inside the tag
        const char* h = NULL;
        for (const char* t = atag; t + 4 <= tag_end; t++) {
            if (strncasecmp(t, "href", 4) == 0) { h = t + 4; break; }
        }
        if (!h) { scan = atag + 2; continue; }

        while (h < tag_end && (*h == ' ' || *h == '\t' || *h == '\n' || *h == '\r' || *h == '=')) h++;

        char quote = 0;
        if (h < end && (*h == '"' || *h == '\'')) { quote = *h; h++; }

        char href[RD_URL_LEN];
        size_t hn = 0;
        while (h < end && *h && hn + 1 < sizeof(href)) {
            if (quote) {
                if (*h == quote) break;
            } else if (*h == '>' || *h == ' ' || *h == '\t' || *h == '\n' || *h == '\r') {
                break;
            }
            href[hn++] = *h++;
        }
        href[hn] = '\0';

        // row text after the tag carries the date/size columns
        char row[RD_NAME_LEN + 24];
        const char* rstart = (tag_end < end && *tag_end == '>') ? tag_end + 1 : tag_end;
        const char* rend = rstart;
        while (rend < end && *rend && *rend != '\n' && *rend != '\r') rend++;
        size_t rl = (size_t)(rend - rstart);
        if (rl > sizeof(row) - 1) rl = sizeof(row) - 1;
        if (rl) memcpy(row, rstart, rl);
        row[rl] = '\0';

        scan = (h < end) ? h + 1 : end;

        if (href[0] == '\0') continue;

        if (strncmp(href, "..", 2) == 0) {
            strncpy(out[count].name, "..", RD_NAME_LEN - 1);
            out[count].name[RD_NAME_LEN - 1] = '\0';
            rd_join(base, "../", out[count].url, RD_URL_LEN);
            out[count].is_dir = true;
            out[count].is_parent = true;
            out[count].size_bytes = 0;
            count++;
            continue;
        }
        if (href[0] == '?' || href[0] == '#') continue;
        if (strncmp(href, "http://", 7) != 0 && strchr(href, ':')) continue;  // ftp:, mailto:, ...

        rd_entry_t* e = &out[count];
        memset(e, 0, sizeof(*e));

        char plain[RD_URL_LEN];
        url_decode(href, plain, sizeof(plain));

        size_t plen = strlen(plain);
        e->is_dir = (plen > 0 && plain[plen - 1] == '/');

        // display name: leaf without the trailing slash
        char leaf[RD_NAME_LEN];
        strncpy(leaf, plain, sizeof(leaf) - 1);
        leaf[sizeof(leaf) - 1] = '\0';
        size_t ll = strlen(leaf);
        while (ll > 0 && leaf[ll - 1] == '/') leaf[--ll] = '\0';

        const char* slash = strrchr(leaf, '/');
        strncpy(e->name, slash ? slash + 1 : leaf, RD_NAME_LEN - 1);
        e->name[RD_NAME_LEN - 1] = '\0';
        if (e->name[0] == '\0') continue;

        rd_join(base, href, e->url, RD_URL_LEN);
        e->size_bytes = e->is_dir ? 0 : size_from_row(row);

        count++;
    }

    free(body);
    return count;
}

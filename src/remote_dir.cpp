#include "remote_dir.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <string.h>
#include <strings.h>

#define RD_MAX_BODY (48 * 1024)

// =============================================================================
// Helpers
// =============================================================================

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

// Minimal %XX decode, plus '+' -> ' ' is NOT applied (paths are not form data)
static void url_decode(const char* in, char* out, size_t out_len) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < out_len; i++) {
        if (in[i] == '%' && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char hex[3] = { in[i + 1], in[i + 2], 0 };
            out[o++] = (char)strtol(hex, nullptr, 16);
            i += 2;
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = '\0';
}

void rd_join(const char* base, const char* href, char* out, size_t out_len) {
    if (!base || !href) { if (out && out_len) out[0] = '\0'; return; }

    // absolute link
    if (strncmp(href, "http://", 7) == 0 || strncmp(href, "https://", 8) == 0) {
        strncpy(out, href, out_len - 1);
        out[out_len - 1] = '\0';
        return;
    }

    // strip query/fragment and any leading "/"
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

// =============================================================================
// Directory listing
// =============================================================================

// python's http.server emits:  <a href="name">name</a>   date   HH:MM   size
static uint32_t size_from_row(const char* row) {
    // Take the last whitespace-separated token, accept digits / '-' / '.' only
    const char* last = nullptr;
    const char* p = row;
    while (*p) {
        if (*p != ' ' && *p != '\n' && *p != '\r') {
            if (!last || p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\r') last = p;
        }
        p++;
    }
    if (!last) return 0;

    uint32_t v = 0;
    bool digits = false;
    for (const char* q = last; *q && *q != ' ' && *q != '<' && *q != '\n' && *q != '\r'; q++) {
        if (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); digits = true; }
        else if (*q == '-') return 0;   // '-' means unknown
        else return 0;
    }
    return digits ? v : 0;
}

int rd_list(const char* url, const char* user, const char* pass,
            rd_entry_t* out, int max_entries) {
    if (!url || !out || max_entries <= 0) return 0;

    HTTPClient http;
    WiFiClient client;
    http.setConnectTimeout(6000);
    http.setTimeout(8000);

    if (!http.begin(client, url)) {
        Serial.printf("[HTTP] begin failed: %s\n", url);
        return -1;
    }

    // .htpasswd / HTTP Basic auth when credentials were configured
    if (user && user[0]) {
        http.setAuthorization(user, pass ? pass : "");
    }

    int code = http.GET();
    if (code != 200) {
        Serial.printf("[HTTP] GET %s -> %d%s\n", url, code,
                      (code < 0) ? "  (no connection: wrong server IP, or server down)" : "");
        http.end();
        return (code < 0) ? -1 : -code;
    }

    String body = http.getString();
    http.end();

    if (body.length() > RD_MAX_BODY) body.remove(RD_MAX_BODY);
    Serial.printf("[HTTP] listing %s (%u bytes)\n", url, (unsigned)body.length());

    int count = 0;
    int from = 0;

    while (count < max_entries) {
        int p = body.indexOf("<a href=\"", from);
        if (p < 0) break;
        p += 9;

        int q = body.indexOf('"', p);
        if (q < 0) break;

        char href[RD_URL_LEN];
        int hlen = q - p;
        if (hlen <= 0 || (size_t)hlen >= sizeof(href)) { from = q + 1; continue; }
        body.substring(p, q).toCharArray(href, sizeof(href));

        // End of row for the size column
        int row_end = body.indexOf('\n', q);
        if (row_end < 0) row_end = body.length();
        char row[RD_NAME_LEN + 24];
        int rlen = row_end - q;
        if (rlen > (int)sizeof(row) - 1) rlen = sizeof(row) - 1;
        body.substring(q, q + rlen).toCharArray(row, sizeof(row));
        row[sizeof(row) - 1] = '\0';

        from = q + 1;

        if (href[0] == '\0') continue;
        if (strncmp(href, "..", 2) == 0) {
            strncpy(out[count].name, "..", RD_NAME_LEN);
            out[count].name[RD_NAME_LEN - 1] = '\0';
            rd_join(url, "../", out[count].url, RD_URL_LEN);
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

        // Display name: leaf without trailing slash
        char leaf[RD_NAME_LEN];
        strncpy(leaf, plain, sizeof(leaf) - 1);
        leaf[sizeof(leaf) - 1] = '\0';
        size_t ll = strlen(leaf);
        while (ll > 0 && leaf[ll - 1] == '/') leaf[--ll] = '\0';

        const char* slash = strrchr(leaf, '/');
        strncpy(e->name, slash ? slash + 1 : leaf, RD_NAME_LEN - 1);
        e->name[RD_NAME_LEN - 1] = '\0';
        if (e->name[0] == '\0') continue;

        rd_join(url, href, e->url, RD_URL_LEN);
        e->size_bytes = e->is_dir ? 0 : size_from_row(row);

        count++;
    }

    Serial.printf("[HTTP] %d entries\n", count);
    return count;
}

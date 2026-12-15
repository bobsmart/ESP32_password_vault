#include "vault_port.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>

// -----------------------------------------------------------------------------
// small helpers
// -----------------------------------------------------------------------------
static void copy_clamped(char* dst, size_t dst_size, const char* src, size_t len) {
    if (!dst || dst_size == 0) return;
    if (len > dst_size - 1) len = dst_size - 1;
    if (src) memcpy(dst, src, len);
    dst[len] = '\0';
}

static const char* skip_ws(const char* p) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static char* append(char* o, char* end, const char* s, size_t n) {
    if (o + n >= end) return NULL;
    memcpy(o, s, n);
    return o + n;
}

static char* append_s(char* o, char* end, const char* s) {
    return append(o, end, s, strlen(s));
}

// row writers below use these, which are defined further down
static char* write_csv_field(char* o, char* end, const char* s);
static char* write_json_string(char* o, char* end, const char* s);

static char* append_c(char* o, char* end, char c) {
    if (o + 1 >= end) return NULL;
    *o++ = c;
    return o;
}

// -----------------------------------------------------------------------------
// CSV reader
// -----------------------------------------------------------------------------
typedef struct {
    char* buf;
    size_t len;
    size_t size;
} field_t;

// Reads one CSV field. Returns false at end of input.
static bool csv_field(const char** pp, char* dst, size_t dst_size, bool* row_end) {
    const char* p = *pp;
    if (!*p) return false;

    size_t n = 0;
    bool quoted = false;

    if (*p == '"') {
        quoted = true;
        p++;
        while (*p) {
            if (*p == '"') {
                if (p[1] == '"') {                 // "" -> one quote
                    if (n + 1 < dst_size) dst[n++] = '"';
                    p += 2;
                    continue;
                }
                p++;                                // closing quote
                break;
            }
            if (n + 1 < dst_size) dst[n++] = *p;
            p++;
        }
        // skip anything between the closing quote and the delimiter
        while (*p && *p != ',' && *p != '\n' && *p != '\r') p++;
    } else {
        while (*p && *p != ',' && *p != '\n' && *p != '\r') {
            if (n + 1 < dst_size) dst[n++] = *p;
            p++;
        }
    }

    dst[n] = '\0';
    *row_end = false;

    if (*p == ',') {
        p++;
    } else if (*p == '\r' || *p == '\n') {
        if (*p == '\r') p++;
        if (*p == '\n') p++;
        *row_end = true;
    } else if (!*p) {
        *row_end = true;
    }

    (void)quoted;
    *pp = p;
    return true;
}

static bool ieq(const char* a, const char* b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == *b;
}

int vport_parse_csv(const char* text, vault_entry_t* out, int max) {
    if (!text || !out || max <= 0) return -1;

    const char* p = skip_ws(text);
    if (!*p) return 0;

    // A CSV that starts with '<' is HTML, not a credential list
    if (*p == '<' || *p == '{' || *p == '[') return -1;

    int rows = 0;
    bool first_row = true;

    while (*p) {
        char f[4][VAULT_PASS_LEN];
        memset(f, 0, sizeof(f));

        bool row_end = false;
        bool any = false;
        for (int i = 0; i < 4 && !row_end; i++) {
            if (!csv_field(&p, f[i], sizeof(f[i]), &row_end)) { row_end = true; break; }
            any = true;
        }
        // drain the rest of the row (extra columns)
        while (!row_end && *p) {
            char sink[8];
            if (!csv_field(&p, sink, sizeof(sink), &row_end)) break;
        }

        if (!any) break;

        bool blank = (f[0][0] == '\0' && f[1][0] == '\0' && f[2][0] == '\0' && f[3][0] == '\0');
        if (blank) continue;

        if (first_row) {
            first_row = false;
            if (ieq(f[0], "name") || ieq(f[0], "title") || ieq(f[0], "account")) continue;
        }

        if (rows >= max) break;

        copy_clamped(out[rows].name, sizeof(out[rows].name), f[0], strlen(f[0]));
        copy_clamped(out[rows].user, sizeof(out[rows].user), f[1], strlen(f[1]));
        copy_clamped(out[rows].pass, sizeof(out[rows].pass), f[2], strlen(f[2]));
        copy_clamped(out[rows].note, sizeof(out[rows].note), f[3], strlen(f[3]));
        rows++;
    }

    return rows;
}

// -----------------------------------------------------------------------------
// JSON reader (only what a credential export needs: an array of flat objects)
// -----------------------------------------------------------------------------
static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Reads a JSON string starting at the opening quote. `dst` may be NULL (skip).
static const char* json_string(const char* p, char* dst, size_t dst_size, size_t* out_len) {
    size_t n = 0;
    if (*p != '"') return NULL;
    p++;

    while (*p && *p != '"') {
        char c = 0;
        if (*p == '\\') {
            p++;
            switch (*p) {
                case '"':  c = '"';  break;
                case '\\': c = '\\'; break;
                case '/':  c = '/';  break;
                case 'b':  c = '\b'; break;
                case 'f':  c = '\f'; break;
                case 'n':  c = '\n'; break;
                case 'r':  c = '\r'; break;
                case 't':  c = '\t'; break;
                case 'u': {
                    int h1 = hexval(p[1]), h2 = hexval(p[2]);
                    int h3 = hexval(p[3]), h4 = hexval(p[4]);
                    if (h1 < 0 || h2 < 0 || h3 < 0 || h4 < 0) { p++; continue; }
                    unsigned cp = (unsigned)(h1 << 12 | h2 << 8 | h3 << 4 | h4);
                    p += 4;
                    // UTF-8 encode (BMP only; lone surrogates become '?')
                    if (cp < 0x80) {
                        c = (char)cp;
                    } else if (cp < 0x800) {
                        if (dst && n + 2 < dst_size) {
                            dst[n++] = (char)(0xC0 | (cp >> 6));
                            dst[n++] = (char)(0x80 | (cp & 0x3F));
                        }
                    } else {
                        if (cp >= 0xD800 && cp <= 0xDFFF) cp = '?';
                        if (dst && n + 3 < dst_size) {
                            dst[n++] = (char)(0xE0 | (cp >> 12));
                            dst[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                            dst[n++] = (char)(0x80 | (cp & 0x3F));
                        }
                    }
                    continue;
                }
                default:   c = *p; break;
            }
            p++;
        } else {
            c = *p++;
        }
        if (dst && n + 1 < dst_size) dst[n++] = c;
    }

    if (*p == '"') p++;
    if (dst && dst_size) dst[n] = '\0';
    if (out_len) *out_len = n;
    return p;
}

static const char* skip_value(const char* p) {
    p = skip_ws(p);
    if (*p == '"') return json_string(p, NULL, 0, NULL);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (*p) {
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') { depth--; if (depth == 0) { p++; break; } }
            else if (*p == '"') { p = json_string(p, NULL, 0, NULL); continue; }
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']') p++;
    return p;
}

static bool key_is(const char* k, const char* a, const char* b, const char* c) {
    return ieq(k, a) || (b && ieq(k, b)) || (c && ieq(k, c));
}

int vport_parse_json(const char* text, vault_entry_t* out, int max) {
    if (!text || !out || max <= 0) return -1;

    const char* p = skip_ws(text);
    if (*p != '[') {
        // tolerate a single object by wrapping behaviour: { ... }
        if (*p != '{') return -1;
    }

    int rows = 0;
    bool in_array = (*p == '[');
    if (in_array) p++;

    while (*p) {
        p = skip_ws(p);
        if (*p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p != '{') { p++; continue; }

        p++;                                    // past '{'
        vault_entry_t e;
        memset(&e, 0, sizeof(e));

        while (*p) {
            p = skip_ws(p);
            if (*p == '}') { p++; break; }
            if (*p == ',') { p++; continue; }
            if (*p != '"') { p = skip_value(p); continue; }

            char key[24];
            const char* after = json_string(p, key, sizeof(key), NULL);
            if (!after) break;
            p = skip_ws(after);
            if (*p != ':') { p = skip_value(p); continue; }
            p = skip_ws(p + 1);

            if (*p == '"') {
                if (key_is(key, "name", "title", "account")) {
                    p = json_string(p, e.name, sizeof(e.name), NULL);
                } else if (key_is(key, "username", "user", "login")
                           || key_is(key, "email", NULL, NULL)) {
                    p = json_string(p, e.user, sizeof(e.user), NULL);
                } else if (key_is(key, "password", "pass", NULL)) {
                    p = json_string(p, e.pass, sizeof(e.pass), NULL);
                } else if (key_is(key, "note", "notes", "comment")) {
                    p = json_string(p, e.note, sizeof(e.note), NULL);
                } else {
                    p = json_string(p, NULL, 0, NULL);
                }
            } else {
                p = skip_value(p);
            }
        }

        bool blank = (e.name[0] == '\0' && e.user[0] == '\0' &&
                      e.pass[0] == '\0' && e.note[0] == '\0');
        if (!blank && rows < max) {
            out[rows++] = e;
        }
        if (!in_array) break;                    // single object: one row only
    }

    return rows;
}

int vport_recolor_digits(const char* in, const char* rgb, char* out, size_t out_size) {
    if (!out || out_size < 8) return -1;
    if (!rgb || strlen(rgb) != 6) rgb = "3BA9FF";

    const char* p = in ? in : "";
    char* o = out;
    char* end = out + out_size - 1;
    bool in_run = false;

    while (*p) {
        bool digit = (*p >= '0' && *p <= '9');

        if (digit && !in_run) {                 // open a blue run
            o = append_c(o, end, '#');
            if (!o) return -1;
            o = append(o, end, rgb, 6);
            if (!o) return -1;
            o = append_c(o, end, ' ');          // LVGL needs the space after the colour
            if (!o) return -1;
            in_run = true;
        } else if (!digit && in_run) {          // close the run
            o = append_c(o, end, '#');
            if (!o) return -1;
            in_run = false;
        }

        if (*p == '#') {                        // escape LVGL's command character
            o = append(o, end, "##", 2);
        } else {
            o = append_c(o, end, *p);
        }
        if (!o) return -1;
        p++;
    }

    if (in_run) {                               // close a trailing run
        o = append_c(o, end, '#');
        if (!o) return -1;
    }

    *o = '\0';
    return (int)(o - out);
}

// -----------------------------------------------------------------------------
// Password generation
// -----------------------------------------------------------------------------
static const char kLower[]   = "abcdefghijklmnopqrstuvwxyz";
static const char kUpper[]   = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char kDigit[]   = "0123456789";
// no quote, backslash or space: keeps CSV, HTML and shell round-trips honest
static const char kSpecial[] = "!@#$%^&*()-_=+[]{}:;,.?/<>~";

// Uniform draw in [0, n) using rejection sampling; rng() % n is biased when n does
// not divide 2^32, which is exactly the mistake a generator must not make.
static unsigned pick_index(uint32_t (*rng)(void), unsigned n) {
    uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % n);
    for (;;) {
        uint32_t r = rng();
        if (r < limit) return (unsigned)(r % n);
    }
}

int vport_generate_password(char* out, size_t out_size, int length, unsigned classes,
                            uint32_t (*rng)(void)) {
    if (!out || out_size == 0 || !rng) return -1;
    if (length < VP_PASS_MIN || length > VP_PASS_MAX) return -1;
    if ((size_t)length + 1 > out_size) return -1;

    classes &= VP_CLASS_ALL;
    if (classes == 0) return -1;

    const char* sets[4];
    size_t sizes[4];
    int used = 0;
    if (classes & VP_CLASS_LOWER)   { sets[used] = kLower;   sizes[used] = sizeof(kLower) - 1;   used++; }
    if (classes & VP_CLASS_UPPER)   { sets[used] = kUpper;   sizes[used] = sizeof(kUpper) - 1;   used++; }
    if (classes & VP_CLASS_DIGIT)   { sets[used] = kDigit;   sizes[used] = sizeof(kDigit) - 1;   used++; }
    if (classes & VP_CLASS_SPECIAL) { sets[used] = kSpecial; sizes[used] = sizeof(kSpecial) - 1; used++; }

    if (length < used) return -1;      // one character per selected class at minimum

    char pool[100];
    size_t pool_len = 0;
    for (int i = 0; i < used; i++) {
        memcpy(pool + pool_len, sets[i], sizes[i]);
        pool_len += sizes[i];
    }

    // one guaranteed character per selected class ...
    for (int i = 0; i < used; i++) {
        out[i] = sets[i][pick_index(rng, (unsigned)sizes[i])];
    }
    // ... the rest from the whole pool
    for (int i = used; i < length; i++) {
        out[i] = pool[pick_index(rng, (unsigned)pool_len)];
    }
    out[length] = '\0';

    // Fisher-Yates so the guaranteed characters are not always at the front
    for (int i = length - 1; i > 0; i--) {
        unsigned j = pick_index(rng, (unsigned)(i + 1));
        char t = out[i];
        out[i] = out[j];
        out[j] = t;
    }
    return length;
}

// -----------------------------------------------------------------------------
// Password rotation history in the note field
// -----------------------------------------------------------------------------
#define HISTORY_MARK "prev: "
#define HISTORY_SEP  " | "
#define HISTORY_MAX  4

// Split "user text | prev: a | prev: b" into the user's own text and the entries,
// append the new entry, drop the oldest until it fits, and write it back.
void vport_append_password_history(char* note, size_t note_size,
                                   const char* old_pass, int max_history) {
    if (!note || note_size < 24 || !old_pass || !old_pass[0]) return;
    if (max_history < 1) max_history = 1;
    if (max_history > HISTORY_MAX) max_history = HISTORY_MAX;

    char user[VAULT_NOTE_LEN];
    char hist[HISTORY_MAX][VAULT_PASS_LEN + 16];
    int  hist_n = 0;
    user[0] = '\0';

    const char* first = strstr(note, HISTORY_MARK);
    if (first) {
        size_t ulen = (size_t)(first - note);
        while (ulen > 0 && (note[ulen - 1] == ' ' || note[ulen - 1] == '|')) ulen--;
        if (ulen >= sizeof(user)) ulen = sizeof(user) - 1;
        memcpy(user, note, ulen);
        user[ulen] = '\0';

        const char* p = first;
        while (p && *p && hist_n < HISTORY_MAX) {
            const char* next = strstr(p + strlen(HISTORY_MARK), HISTORY_MARK);
            size_t len = next ? (size_t)(next - p) : strlen(p);
            while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '|')) len--;
            if (len >= sizeof(hist[0])) len = sizeof(hist[0]) - 1;
            memcpy(hist[hist_n], p, len);
            hist[hist_n][len] = '\0';
            hist_n++;
            p = next;
        }
    } else {
        size_t ulen = strlen(note);
        if (ulen >= sizeof(user)) ulen = sizeof(user) - 1;
        memcpy(user, note, ulen);
        user[ulen] = '\0';
    }

    char entry[VAULT_PASS_LEN + 16];
    int en = snprintf(entry, sizeof(entry), HISTORY_MARK "%s", old_pass);
    if (en <= 0 || (size_t)en >= sizeof(entry)) return;

    // keep at most max_history - 1 old entries so there is room for the new one
    int start = (hist_n > max_history - 1) ? hist_n - (max_history - 1) : 0;

    for (;;) {
        char out[VAULT_NOTE_LEN * 2];
        size_t o = 0;
        bool ok = true;

        #define PUT(text) do {                                  \
            size_t l_ = strlen(text);                           \
            if (o + l_ >= sizeof(out)) { ok = false; }          \
            else { memcpy(out + o, (text), l_); o += l_; }      \
        } while (0)

        if (user[0]) PUT(user);
        for (int i = start; i < hist_n; i++) {
            if (o) PUT(HISTORY_SEP);
            PUT(hist[i]);
        }
        if (o) PUT(HISTORY_SEP);
        PUT(entry);
        #undef PUT

        if (ok && o < note_size) {
            out[o] = '\0';
            memcpy(note, out, o + 1);
            return;
        }
        if (start < hist_n) {
            start++;                            // drop the oldest password first
        } else if (strlen(user) > 12) {
            user[strlen(user) - 1] = '\0';     // then trim the user's text, one
        } else if (user[0]) {                   // character at a time, keeping a
            user[0] = '\0';                    // short stub for as long as possible
        } else {
            return;                             // the bare entry cannot fit either
        }
    }
}

bool vport_contains_ci(const char* hay, const char* needle) {
    if (!needle || !needle[0]) return true;
    if (!hay) return false;

    size_t nl = strlen(needle);
    for (const char* h = hay; *h; h++) {
        size_t i = 0;
        while (i < nl && h[i] &&
               tolower((unsigned char)h[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nl) return true;
    }
    return false;
}

bool vport_looks_like_json(const char* text) {
    if (!text) return false;
    const char* p = skip_ws(text);
    return *p == '[' || *p == '{';
}

// -----------------------------------------------------------------------------
// writers
// -----------------------------------------------------------------------------
static bool csv_needs_quotes(const char* s) {
    for (; *s; s++) {
        if (*s == ',' || *s == '"' || *s == '\n' || *s == '\r') return true;
    }
    return false;
}

static char* write_csv_field(char* o, char* end, const char* s) {
    if (!csv_needs_quotes(s)) return append(o, end, s, strlen(s));

    o = append_c(o, end, '"');
    if (!o) return NULL;
    for (; *s; s++) {
        if (*s == '"') {
            o = append_c(o, end, '"');
            if (!o) return NULL;
        }
        o = append_c(o, end, *s);
        if (!o) return NULL;
    }
    return append_c(o, end, '"');
}

int vport_format_csv_row(const vault_entry_t* e, char* out, size_t out_size) {
    if (!e || !out || out_size < 32) return -1;

    char* o = out;
    char* end = out + out_size - 1;

    o = write_csv_field(o, end, e->name);   if (!o) return -1;
    o = append_c(o, end, ',');              if (!o) return -1;
    o = write_csv_field(o, end, e->user);   if (!o) return -1;
    o = append_c(o, end, ',');              if (!o) return -1;
    o = write_csv_field(o, end, e->pass);   if (!o) return -1;
    o = append_c(o, end, ',');              if (!o) return -1;
    o = write_csv_field(o, end, e->note);   if (!o) return -1;

    *o = '\0';
    return (int)(o - out);
}

int vport_format_json_row(const vault_entry_t* e, char* out, size_t out_size) {
    if (!e || !out || out_size < 32) return -1;

    char* o = out;
    char* end = out + out_size - 1;

    o = append_s(o, end, "  {\"name\":");     if (!o) return -1;
    o = write_json_string(o, end, e->name);  if (!o) return -1;
    o = append_s(o, end, ",\"username\":");   if (!o) return -1;
    o = write_json_string(o, end, e->user);  if (!o) return -1;
    o = append_s(o, end, ",\"password\":");   if (!o) return -1;
    o = write_json_string(o, end, e->pass);  if (!o) return -1;
    o = append_s(o, end, ",\"note\":");       if (!o) return -1;
    o = write_json_string(o, end, e->note);  if (!o) return -1;
    o = append_c(o, end, '}');               if (!o) return -1;

    *o = '\0';
    return (int)(o - out);
}

int vport_format_csv(const vault_entry_t* in, int n, char* out, size_t out_size) {
    if (!out || out_size < 64) return -1;

    char* o = out;
    char* end = out + out_size - 1;

    o = append_s(o, end, "name,username,password,note\n");
    if (!o) return -1;

    for (int i = 0; i < n; i++) {
        char row[512];
        int len = vport_format_csv_row(&in[i], row, sizeof(row));
        if (len < 0) return -1;
        o = append(o, end, row, (size_t)len);
        if (!o) return -1;
        o = append_c(o, end, '\n');
        if (!o) return -1;
    }

    *o = '\0';
    return (int)(o - out);
}

static char* write_json_string(char* o, char* end, const char* s) {
    o = append_c(o, end, '"');
    if (!o) return NULL;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            o = append_c(o, end, '\\');
            if (!o) return NULL;
            o = append_c(o, end, (char)c);
            if (!o) return NULL;
        } else if (c == '\n') {
            o = append_s(o, end, "\\n");
            if (!o) return NULL;
        } else if (c == '\r') {
            o = append_s(o, end, "\\r");
            if (!o) return NULL;
        } else if (c == '\t') {
            o = append_s(o, end, "\\t");
            if (!o) return NULL;
        } else if (c < 0x20) {
            char esc[7];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            o = append(o, end, esc, 6);
            if (!o) return NULL;
        } else {
            o = append_c(o, end, (char)c);
            if (!o) return NULL;
        }
    }
    return append_c(o, end, '"');
}

int vport_format_json(const vault_entry_t* in, int n, char* out, size_t out_size) {
    if (!out || out_size < 64) return -1;

    char* o = out;
    char* end = out + out_size - 1;

    o = append_s(o, end, "[\n");
    if (!o) return -1;

    for (int i = 0; i < n; i++) {
        char row[512];
        int len = vport_format_json_row(&in[i], row, sizeof(row));
        if (len < 0) return -1;
        o = append(o, end, row, (size_t)len);
        if (!o) return -1;
        o = append_s(o, end, (i + 1 < n) ? ",\n" : "\n");
        if (!o) return -1;
    }

    o = append_s(o, end, "]\n");
    if (!o) return -1;

    *o = '\0';
    return (int)(o - out);
}

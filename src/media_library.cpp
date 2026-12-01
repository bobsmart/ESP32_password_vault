#include "media_library.h"
#include "sd_card_manager.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <FS.h>
#include <string.h>

static track_t* s_tracks = NULL;
static int s_track_count = 0;
static int s_playlist[PLAYLIST_MAX];
static int s_playlist_count = 0;

// =============================================================================
// ID3v2 tag parsing (TIT2 / TPE1 / TALB). Best effort, never fatal.
// =============================================================================

static uint32_t syncsafe32(const uint8_t* b) {
    return ((uint32_t)(b[0] & 0x7F) << 21) |
           ((uint32_t)(b[1] & 0x7F) << 14) |
           ((uint32_t)(b[2] & 0x7F) << 7)  |
           ((uint32_t)(b[3] & 0x7F));
}

static uint32_t be32(const uint8_t* b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8)  | (uint32_t)b[3];
}

// Copy a text frame body into dst, handling the encoding byte.
static void copy_text_frame(const uint8_t* body, size_t len, char* dst, size_t dst_len) {
    if (len < 2) return;
    uint8_t enc = body[0];
    const uint8_t* p = body + 1;
    size_t n = len - 1;

    size_t o = 0;
    if (enc == 0 || enc == 3) {
        // ISO-8859-1 / UTF-8: byte copy, strip control chars
        for (size_t i = 0; i < n && o < dst_len - 1; i++) {
            uint8_t c = p[i];
            if (c == 0) break;
            dst[o++] = (c < 0x20) ? ' ' : (char)c;
        }
    } else {
        // UTF-16 (BOM + wide chars): keep ASCII-ish bytes only
        size_t start = 0;
        bool be = true;
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) { be = false; start = 2; }
        else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) { be = true; start = 2; }
        for (size_t i = start; i + 1 < n && o < dst_len - 1; i += 2) {
            uint8_t hi = be ? p[i] : p[i + 1];
            uint8_t lo = be ? p[i + 1] : p[i];
            if (hi == 0 && lo == 0) break;
            if (hi == 0 && lo >= 0x20) dst[o++] = (char)lo;
            else dst[o++] = (hi < 0x20) ? ' ' : (char)hi;
        }
    }
    if (o > 0 && dst[o - 1] == ' ') o--;
    dst[o] = '\0';
}

static void parse_id3v2(File& f, track_t* t) {
    uint8_t hdr[10];
    f.seek(0);
    if (f.read(hdr, 10) != 10) return;
    if (memcmp(hdr, "ID3", 3) != 0) return;

    uint8_t ver = hdr[3];
    uint32_t tag_size = syncsafe32(&hdr[6]);
    if (tag_size == 0 || tag_size > 262144) return;

    uint32_t pos = 10;
    const uint32_t tag_end = 10 + tag_size;
    uint8_t fh[10];

    while (pos + 10 < tag_end) {
        f.seek(pos);
        if (f.read(fh, 10) != 10) break;
        if (fh[0] == 0) break; // padding

        char id[5] = {(char)fh[0], (char)fh[1], (char)fh[2], (char)fh[3], 0};
        uint32_t fsize = (ver >= 4) ? syncsafe32(&fh[4]) : be32(&fh[4]);
        if (fsize == 0 || pos + 10 + fsize > tag_end) break;

        if (strcmp(id, "TIT2") == 0 || strcmp(id, "TPE1") == 0 || strcmp(id, "TALB") == 0) {
            uint8_t buf[160];
            size_t want = (fsize < sizeof(buf)) ? fsize : sizeof(buf);
            f.seek(pos + 10);
            size_t got = f.read(buf, want);

            if (strcmp(id, "TIT2") == 0)      copy_text_frame(buf, got, t->title,  LIB_TITLE_LEN);
            else if (strcmp(id, "TPE1") == 0) copy_text_frame(buf, got, t->artist, LIB_ARTIST_LEN);
            else                              copy_text_frame(buf, got, t->album,  LIB_ALBUM_LEN);
        }

        pos += 10 + fsize;
    }
}

// =============================================================================
// Library
// =============================================================================

bool media_library_init(void) {
    if (s_tracks != NULL) return true;

    s_tracks = (track_t*)heap_caps_malloc(sizeof(track_t) * LIB_MAX_TRACKS, MALLOC_CAP_SPIRAM);
    if (!s_tracks) {
        Serial.println("[LIB] PSRAM alloc failed, using internal RAM");
        s_tracks = (track_t*)malloc(sizeof(track_t) * LIB_MAX_TRACKS);
    }
    if (!s_tracks) {
        Serial.println("[LIB] ERROR: cannot allocate track table");
        return false;
    }
    s_track_count = 0;
    s_playlist_count = 0;
    return true;
}

static void strip_ext_copy(const char* name, char* out, size_t out_len) {
    const char* dot = strrchr(name, '.');
    size_t n = dot ? (size_t)(dot - name) : strlen(name);
    if (n >= out_len) n = out_len - 1;
    memcpy(out, name, n);
    out[n] = '\0';
}

static void add_track(const char* path, const char* filename, size_t size) {
    if (s_track_count >= LIB_MAX_TRACKS) return;

    track_t* t = &s_tracks[s_track_count];
    memset(t, 0, sizeof(*t));

    strncpy(t->path, path, LIB_PATH_LEN - 1);
    t->size_bytes = (uint32_t)size;

    // Defaults from the filename
    strip_ext_copy(filename, t->title, LIB_TITLE_LEN);
    strncpy(t->artist, "Unknown Artist", LIB_ARTIST_LEN - 1);
    strncpy(t->album,  "Unknown Album",  LIB_ALBUM_LEN - 1);

    // ID3 overrides
    File f = SD_MMC.open(path);
    if (f) {
        if (sd_path_is_audio(filename) && strcasecmp(strrchr(filename, '.'), ".mp3") == 0) {
            parse_id3v2(f, t);
        }
        f.close();
    }

    s_track_count++;
}

static void walk(const char* dir, int depth) {
    if (depth > 6 || s_track_count >= LIB_MAX_TRACKS) return;

    File root = SD_MMC.open(dir);
    if (!root || !root.isDirectory()) return;

    File f = root.openNextFile();
    while (f && s_track_count < LIB_MAX_TRACKS) {
        const char* raw = f.name();
        const char* slash = strrchr(raw, '/');
        const char* leaf = slash ? slash + 1 : raw;

        if (leaf[0] != '.') {
            char child[LIB_PATH_LEN];
            if (strcmp(dir, "/") == 0) snprintf(child, sizeof(child), "/%s", leaf);
            else snprintf(child, sizeof(child), "%s/%s", dir, leaf);

            if (f.isDirectory()) {
                walk(child, depth + 1);
            } else if (sd_path_is_audio(leaf)) {
                add_track(child, leaf, f.size());
            }
        }
        f = root.openNextFile();
    }
    root.close();
}

int media_library_scan(void) {
    if (!s_tracks || !sd_card_is_mounted()) return 0;
    s_track_count = 0;

    // Music lives in /Music when present; otherwise index the whole card
    const char* root = sd_music_root();
    walk(root, 0);
    if (s_track_count == 0 && strcmp(root, "/") != 0) {
        Serial.printf("[LIB] nothing in %s - falling back to card root\n", root);
        walk("/", 0);
    }

    Serial.printf("[LIB] Indexed %d audio track(s) from %s\n", s_track_count, root);
    return s_track_count;
}

int media_library_count(void) {
    return s_track_count;
}

const track_t* media_library_track(int index) {
    if (index < 0 || index >= s_track_count) return NULL;
    return &s_tracks[index];
}

static bool group_contains(const char** names, int count, const char* v) {
    for (int i = 0; i < count; i++) {
        if (strcmp(names[i], v) == 0) return true;
    }
    return false;
}

int media_library_artists(const char** names_out, int cap) {
    int n = 0;
    for (int i = 0; i < s_track_count && n < cap; i++) {
        char* a = s_tracks[i].artist;
        if (!group_contains(names_out, n, a)) names_out[n++] = a;
    }
    return n;
}

int media_library_albums(const char** names_out, int cap) {
    int n = 0;
    for (int i = 0; i < s_track_count && n < cap; i++) {
        char* a = s_tracks[i].album;
        if (!group_contains(names_out, n, a)) names_out[n++] = a;
    }
    return n;
}

int media_library_by_artist(const char* artist, int* idx_out, int cap) {
    int n = 0;
    for (int i = 0; i < s_track_count && n < cap; i++) {
        if (strcmp(s_tracks[i].artist, artist) == 0) idx_out[n++] = i;
    }
    return n;
}

int media_library_by_album(const char* album, int* idx_out, int cap) {
    int n = 0;
    for (int i = 0; i < s_track_count && n < cap; i++) {
        if (strcmp(s_tracks[i].album, album) == 0) idx_out[n++] = i;
    }
    return n;
}

int media_library_tracks_in_folder(const char* dir, int* idx_out, int cap) {
    if (!dir) return 0;
    size_t dlen = strlen(dir);
    int n = 0;
    for (int i = 0; i < s_track_count && n < cap; i++) {
        const char* p = s_tracks[i].path;
        if (strcmp(dir, "/") == 0) {
            idx_out[n++] = i;
        } else if (strncmp(p, dir, dlen) == 0 && p[dlen] == '/') {
            idx_out[n++] = i;
        }
    }
    return n;
}

int media_library_find_by_path(const char* path) {
    for (int i = 0; i < s_track_count; i++) {
        if (strcmp(s_tracks[i].path, path) == 0) return i;
    }
    return -1;
}

// =============================================================================
// Playlist
// =============================================================================

void playlist_clear(void) {
    s_playlist_count = 0;
}

bool playlist_append(int lib_index) {
    if (lib_index < 0 || lib_index >= s_track_count) return false;
    if (s_playlist_count >= PLAYLIST_MAX) return false;
    s_playlist[s_playlist_count++] = lib_index;
    return true;
}

int playlist_append_folder(const char* dir) {
    int idx[LIB_MAX_TRACKS];
    int n = media_library_tracks_in_folder(dir, idx, LIB_MAX_TRACKS);
    int added = 0;
    for (int i = 0; i < n; i++) {
        if (playlist_append(idx[i])) added++;
    }
    return added;
}

bool playlist_remove_at(int pos) {
    if (pos < 0 || pos >= s_playlist_count) return false;
    for (int i = pos; i < s_playlist_count - 1; i++) {
        s_playlist[i] = s_playlist[i + 1];
    }
    s_playlist_count--;
    return true;
}

int playlist_count(void) {
    return s_playlist_count;
}

int playlist_at(int pos) {
    if (pos < 0 || pos >= s_playlist_count) return -1;
    return s_playlist[pos];
}

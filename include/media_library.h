#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIB_MAX_TRACKS   200
#define LIB_TITLE_LEN    56
#define LIB_ARTIST_LEN   40
#define LIB_ALBUM_LEN    40
#define LIB_PATH_LEN     112
#define LIB_MAX_GROUPS   64
#define PLAYLIST_MAX     LIB_MAX_TRACKS

typedef struct {
    char title[LIB_TITLE_LEN];    // "Unknown" when no ID3 title
    char artist[LIB_ARTIST_LEN];  // "Unknown Artist" when missing
    char album[LIB_ALBUM_LEN];    // "Unknown Album" when missing
    char path[LIB_PATH_LEN];      // mount-relative, e.g. "/Music/song.mp3"
    uint32_t size_bytes;
} track_t;

// Allocate library storage and register playlists
bool media_library_init(void);

// Recursively walk the card and index audio files (with ID3 metadata)
int media_library_scan(void);

int media_library_count(void);
const track_t* media_library_track(int index);

// Grouped browsing
int media_library_artists(const char** names_out, int cap);
int media_library_albums(const char** names_out, int cap);
int media_library_by_artist(const char* artist, int* idx_out, int cap);
int media_library_by_album(const char* album, int* idx_out, int cap);

// Collect every audio track under a folder path (recursive); fills lib indices
int media_library_tracks_in_folder(const char* dir, int* idx_out, int cap);

// ---- Current playlist (indices into the library) ----
void playlist_clear(void);
bool playlist_append(int lib_index);
int  playlist_append_folder(const char* dir);
bool playlist_remove_at(int pos);
int  playlist_count(void);
int  playlist_at(int pos);
int  media_library_find_by_path(const char* path);

#ifdef __cplusplus
}
#endif

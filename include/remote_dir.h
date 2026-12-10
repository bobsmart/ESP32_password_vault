#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_MAX_ENTRIES 64
#define RD_NAME_LEN    56
#define RD_URL_LEN    192

typedef struct {
    char     name[RD_NAME_LEN];
    char     url[RD_URL_LEN];
    uint32_t size_bytes;
    bool     is_dir;
    bool     is_parent;
} rd_entry_t;

// Fetch an HTTP directory listing (python -m http.server, nginx/Apache
// autoindex, WebDAV-ish) and parse the <a href> entries into out[].
// url must be an absolute http:// URL.
// user/pass are the .htpasswd credentials (pass "" for no auth)
// Returns the number of entries, or a NEGATIVE value on failure:
//   -1 transport error (no route / host down / DNS), -<code> for an HTTP error (e.g. -404)
int rd_list(const char* url, const char* user, const char* pass,
            rd_entry_t* out, int max_entries);

// Parse an HTML listing body (pure function, no Arduino dependencies).
// base is the directory URL the body came from; entries are written into out[].
int rd_parse_html(const char* html, size_t html_len, const char* base,
                  rd_entry_t* out, int max_entries);

// Join a base directory URL with a child href into an absolute URL
void rd_join(const char* base, const char* href, char* out, size_t out_len);

bool rd_is_audio(const char* name);
bool rd_is_image(const char* name);

#ifdef __cplusplus
}
#endif

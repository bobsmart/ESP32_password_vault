#include <Arduino.h>
#include <lvgl.h>
#include <esp_heap_caps.h>
#include <WiFi.h>
#include <string.h>
#include <strings.h>

#include "pin_config.h"
#include "LGFX_CYD.h"
#include "display_instance.h"
#include "net_config.h"
#include "remote_dir.h"
#include "http_stream.h"
#include "audio_player.h"

// =============================================================================
//  CYD network media client
//    Music   : stream MP3 from a remote HTTP directory -> internal DAC (GPIO26)
//    Images  : stream JPEG/PNG/BMP from the same server as a slideshow
//    Settings: WiFi + server URL + slide interval, kept in NVS
//
//  Server side (any static file server with directory listings), e.g.
//      python3 -m http.server 8000 --directory ~/media
// =============================================================================

static LGFX_CYD tft;

LGFX_CYD& get_display(void) {
    return tft;
}

#define SCR_W 320          // landscape (rotation 3)
#define SCR_H 240
#define TOP_H 28
#define BAR_H 46

static net_config_t s_cfg;

// screens
static lv_obj_t* s_home = nullptr;
static lv_obj_t* s_browse = nullptr;
static lv_obj_t* s_settings = nullptr;
static lv_obj_t* s_slide = nullptr;

// browse widgets
static lv_obj_t* s_list = nullptr;
static lv_obj_t* s_lbl_browse_title = nullptr;

// player widgets
static lv_obj_t* s_lbl_now = nullptr;
static lv_obj_t* s_lbl_pp_icon = nullptr;
static lv_obj_t* s_lbl_audio_state = nullptr;

// settings widgets
static lv_obj_t* s_lbl_net = nullptr;      // status line on the home screen
static volatile int s_srv_state = 0;        // 0 unknown, 1 reachable, 2 unreachable
static lv_obj_t* s_edit_modal = nullptr;

typedef enum { MODE_MUSIC = 0, MODE_IMAGES = 1 } browse_mode_t;
static browse_mode_t s_mode = MODE_MUSIC;

static char s_dir_url[NET_SERVER_LEN + 96];
static rd_entry_t*     s_entries = nullptr;   // heap: 64 entries = 16 KB of .bss otherwise
static volatile int    s_entry_count = 0;

static char s_root_url[NET_SERVER_LEN + 8];   // <server>/music/ or <server>/pics/
static char s_play_url[NET_SERVER_LEN + 96];
static char s_play_name[RD_NAME_LEN];
static bool s_playing = false;

static bool     s_slide_active = false;
static int      s_slide_idx = 0;
static uint32_t s_slide_last = 0;

// editing buffers (committed to s_cfg on Save & Connect)
static char s_edit_ssid[NET_SSID_LEN];
static char s_edit_pass[NET_PASS_LEN];
static char s_edit_srv[NET_SERVER_LEN];
static char* s_edit_target = nullptr;
static size_t s_edit_cap = 0;

// =============================================================================
// LVGL glue
// =============================================================================
static void disp_flush_cb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* px) {
    uint32_t w = (area->x2 - area->x1 + 1);
    uint32_t h = (area->y2 - area->y1 + 1);
    tft.startWrite();
    tft.setAddrWindow(area->x1, area->y1, w, h);
    tft.writePixels((uint16_t*)&px->full, w * h, true);
    tft.endWrite();
    lv_disp_flush_ready(drv);
}

static void touch_read_cb(lv_indev_drv_t* drv, lv_indev_data_t* data) {
    (void)drv;
    uint16_t x, y;
    if (tft.getTouch(&x, &y)) {
        // Axis correction happens after LovyanGFX's own rotate/affine mapping
        // (see TOUCH_MIRROR_X/Y in pin_config.h)
    #if TOUCH_MIRROR_X
        x = (uint16_t)(SCR_W - 1 - x);
    #endif
    #if TOUCH_MIRROR_Y
        y = (uint16_t)(SCR_H - 1 - y);
    #endif
        if (x >= SCR_W) x = SCR_W - 1;
        if (y >= SCR_H) y = SCR_H - 1;

        data->state = LV_INDEV_STATE_PR;
        data->point.x = x;
        data->point.y = y;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

// =============================================================================
// UI helpers
// =============================================================================
static lv_obj_t* mk_screen(void) {
    lv_obj_t* o = lv_obj_create(lv_scr_act());
    lv_obj_set_size(o, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(o, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(o, 0, LV_PART_MAIN);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

// Builds the top bar; optionally returns the title label so callers can update it
static void mk_topbar(lv_obj_t* parent, const char* title, lv_event_cb_t back_cb,
                      lv_obj_t** out_title) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_set_size(bar, SCR_W, TOP_H);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(bar, 2, LV_PART_MAIN);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    if (back_cb) {
        lv_obj_t* back = lv_btn_create(bar);
        lv_obj_set_size(back, 24, 24);
        lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_radius(back, 12, LV_PART_MAIN);
        lv_obj_set_style_bg_color(back, lv_color_hex(0x2A2A36), LV_PART_MAIN);
        lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t* bl = lv_label_create(back);
        lv_label_set_text(bl, LV_SYMBOL_LEFT);
        lv_obj_center(bl);
    }

    lv_obj_t* lbl = lv_label_create(bar);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 30, 0);

    if (out_title) *out_title = lbl;
}

static void show_screen(lv_obj_t* which) {
    lv_obj_t* all[4] = { s_home, s_browse, s_settings, s_slide };
    for (int i = 0; i < 4; i++) {
        if (!all[i]) continue;
        if (all[i] == which) lv_obj_clear_flag(all[i], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(all[i], LV_OBJ_FLAG_HIDDEN);
    }
}

// =============================================================================
// Images / slideshow
//
// A memory sink for HTTPClient::writeToStream(): it decodes chunked transfer
// encoding and fixed-length bodies alike, and stores raw bytes (c_str() would
// truncate a JPEG at the first NUL).
// =============================================================================
class MemSink : public Stream {
public:
    explicit MemSink(size_t limit) : _limit(limit) {}
    ~MemSink() { free(_buf); }

    size_t write(uint8_t b) override { return write(&b, 1); }

    size_t write(const uint8_t* data, size_t n) override {
        if (_len + n > _limit) n = _limit - _len;
        if (n == 0) return 0;
        if (_len + n > _cap) {
            size_t nc = _cap ? _cap : 32768;
            while (nc < _len + n) nc *= 2;
            if (nc > _limit) nc = _limit;
            uint8_t* nb = (uint8_t*)realloc(_buf, nc);
            if (!nb) return 0;
            _buf = nb;
            _cap = nc;
        }
        memcpy(_buf + _len, data, n);
        _len += n;
        return n;
    }

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t length() const { return _len; }

    uint8_t* release() {
        uint8_t* b = _buf;
        _buf = nullptr;
        _len = 0;
        _cap = 0;
        return b;
    }

private:
    uint8_t* _buf   = nullptr;
    size_t   _len   = 0;
    size_t   _cap   = 0;
    size_t   _limit = 0;
};

// =============================================================================

//
// Every HTTP request runs in a worker task on core 0. Doing a blocking GET
// inside loop()/lv_timer_handler() starves the idle task and trips the task
// watchdog -> panic reset (blank screen, then back to the home screen).
// =============================================================================
enum { JOB_NONE = 0, JOB_LIST = 1, JOB_IMAGE = 2 };

static volatile int    s_job_kind = JOB_NONE;
static volatile bool   s_job_busy = false;
static volatile bool   s_job_ok   = false;
static volatile bool   s_job_done = false;
static char            s_job_url[NET_SERVER_LEN + 96];
static char            s_img_url[NET_SERVER_LEN + 96];

static uint8_t*        s_img_buf = nullptr;
static volatile size_t s_img_len = 0;

static bool            s_images_autostart = false;
static volatile bool   s_slide_need_draw = false;
static volatile bool   s_slide_pending = false;

static void browse_render(void);
static void slideshow_step(int delta);
static void slideshow_show_current(void);

static bool http_download(const char* url, uint8_t** out_buf, size_t* out_len) {
    static HTTPClient http;
    static NetworkClient client;

    const size_t MAX_IMG = 200000;      // no PSRAM on the CYD

    http.setConnectTimeout(5000);
    http.setTimeout(8000);
    http.setReuse(false);

    if (!http.begin(client, url)) {
        Serial.printf("[IMG] begin failed %s\n", url);
        return false;
    }
    if (s_cfg.http_user[0]) http.setAuthorization(s_cfg.http_user, s_cfg.http_pass);

    int code = http.GET();
    if (code != HTTP_CODE_OK) {
        Serial.printf("[IMG] HTTP %d %s%s\n", code, url,
                      (code == 401) ? " (auth rejected)" : "");
        http.end();
        return false;
    }

    int len = http.getSize();           // -1 => chunked
    if (len > (int)MAX_IMG) {
        Serial.printf("[IMG] %d bytes rejected: %s\n", len, url);
        http.end();
        return false;
    }

    MemSink sink(MAX_IMG);
    int written = http.writeToStream(&sink);   // decodes chunked framing
    http.end();

    if (written <= 0 || sink.length() == 0) {
        Serial.printf("[IMG] empty response (%d / %d): %s\n", code, len, url);
        return false;
    }

    size_t got = sink.length();
    if (len < 0) Serial.printf("[IMG] chunked, %u bytes: %s\n", (unsigned)got, url);

    *out_buf = sink.release();
    *out_len = got;
    return true;
}

static void net_job_task(void* arg) {
    (void)arg;

    if (s_job_kind == JOB_LIST) {
        int n = s_entries ? rd_list(s_job_url, s_cfg.http_user, s_cfg.http_pass,
                                    s_entries, RD_MAX_ENTRIES)
                          : 0;
        s_entry_count = n;
        s_job_ok = true;                 // "0 entries" is a valid result
    }

    s_job_busy = false;
    s_job_done = true;
    vTaskDelete(nullptr);
}

static void net_start(int kind, const char* url) {
    if (s_job_busy) {
        Serial.println("[JOB] busy, request dropped");
        return;
    }

    strncpy(s_job_url, url, sizeof(s_job_url) - 1);
    s_job_url[sizeof(s_job_url) - 1] = '\0';

    s_job_kind = kind;
    s_job_ok   = false;
    s_job_done = false;
    s_job_busy = true;

    if (xTaskCreatePinnedToCore(net_job_task, "netjob", 16384, nullptr, 1, nullptr, 0) != pdPASS) {
        Serial.println("[JOB] task create failed");
        s_job_busy = false;
        s_job_done = true;
    }
}

static int slideshow_collect(int* idxs, int cap) {
    int n = 0;
    if (!s_entries) return 0;
    for (int i = 0; i < s_entry_count && n < cap; i++) {
        if (!s_entries[i].is_dir && rd_is_image(s_entries[i].name)) idxs[n++] = i;
    }
    return n;
}

// JPEG: streamed and scaled by the decoder - a 4000x3000 phone photo never has to
// fit in RAM on this board. PNG/BMP stay buffered (small files, no streaming path).
static bool draw_remote_jpeg(const char* url) {
    static HttpStream stream;

    if (!stream.begin(url, s_cfg.http_user, s_cfg.http_pass)) return false;

    uint32_t w = 0, h = 0;
    bool have_dims = jpeg_read_size(stream, &w, &h);
    stream.rewind();                 // replay the sniffed prologue

    if (!have_dims) {
        Serial.printf("[IMG] no JPEG dimensions in %s\n", url);
        stream.end();
        return false;
    }

    float sx = (float)SCR_W / (float)w;
    float sy = (float)SCR_H / (float)h;
    float scale = (sx < sy) ? sx : sy;
    if (scale > 1.0f) scale = 1.0f;   // never upscale a small photo

    Serial.printf("[IMG] %ux%u scale %.3f (%s): %s\n", (unsigned)w, (unsigned)h,
                  scale, stream.isChunked() ? "chunked" : "fixed", url);

    bool ok = tft.drawJpg(&stream, 0, 0, SCR_W, SCR_H, 0, 0, scale, scale,
                          lgfx::datum_t::middle_center);
    stream.end();
    return ok;
}

static void slideshow_draw_current(void) {
    int idxs[RD_MAX_ENTRIES];
    int n = slideshow_collect(idxs, RD_MAX_ENTRIES);
    if (n == 0) return;
    if (s_slide_idx >= n) s_slide_idx = 0;

    int ei = idxs[s_slide_idx];
    const char* url = s_entries[ei].url;
    const char* dot = strrchr(url, '.');

    bool ok = false;
    if (dot && (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0)) {
        ok = draw_remote_jpeg(url);
    } else {
        uint8_t* buf = nullptr;
        size_t   len = 0;
        if (http_download(url, &buf, &len)) {
            const char* d2 = strrchr(url, '.');
            if (d2 && strcasecmp(d2, ".png") == 0) {
                ok = tft.drawPng(buf, (uint32_t)len, 0, 0, SCR_W, SCR_H, 0, 0,
                                 lgfx::jpeg_div::jpeg_div_t::JPEG_DIV_NONE);
            }
            free(buf);
        }
    }

    Serial.printf("[SLIDE] %d/%d %s %s\n", s_slide_idx + 1, n,
                  s_entries[ei].name, ok ? "ok" : "FAILED");
    s_slide_last = millis();
}

static void slideshow_show_current(void) {
    int idxs[RD_MAX_ENTRIES];
    int n = slideshow_collect(idxs, RD_MAX_ENTRIES);
    if (n == 0) return;

    if (s_slide_idx >= n) s_slide_idx = 0;
    int ei = idxs[s_slide_idx];

    Serial.printf("[SLIDE] %d/%d %s\n", s_slide_idx + 1, n, s_entries[ei].name);

    strncpy(s_img_url, s_entries[ei].url, sizeof(s_img_url) - 1);
    s_img_url[sizeof(s_img_url) - 1] = '\0';

    s_slide_pending = false;
    s_slide_need_draw = true;      // drawn from loop(), on the display task
}

static void slideshow_step(int delta) {
    int idxs[RD_MAX_ENTRIES];
    int n = slideshow_collect(idxs, RD_MAX_ENTRIES);
    if (n == 0) return;

    int next = s_slide_idx + delta;
    while (next < 0)  next += n;
    s_slide_idx = next % n;

    if (s_job_busy) {          // a download is running: show this one when it lands
        s_slide_pending = true;
        return;
    }
    slideshow_show_current();
}

static void slideshow_exit(void) {
    s_slide_active = false;
    if (s_slide) lv_obj_add_flag(s_slide, LV_OBJ_FLAG_HIDDEN);
    show_screen(s_home);
    lv_obj_invalidate(lv_scr_act());
    Serial.println("[SLIDE] exit");
}

static uint32_t s_slide_tap_ms = 0;

// Right half = next, left half = previous, double tap = exit to the menu
static void slideshow_click_cb(lv_event_t* e) {
    (void)e;

    lv_point_t p = { SCR_W / 2, 0 };
    lv_indev_t* indev = lv_indev_get_act();
    if (indev) lv_indev_get_point(indev, &p);

    uint32_t now = millis();
    if (s_slide_tap_ms && (now - s_slide_tap_ms) < 350) {
        s_slide_tap_ms = 0;
        Serial.println("[SLIDE] double tap");
        slideshow_exit();
        return;
    }
    s_slide_tap_ms = now;

    if (p.x < SCR_W / 2) slideshow_step(-1);
    else                 slideshow_step(+1);
}

static void slideshow_start(int entry_idx) {
    if (!s_slide) return;

    int idxs[RD_MAX_ENTRIES];
    int n = slideshow_collect(idxs, RD_MAX_ENTRIES);
    if (n == 0) {
        Serial.println("[SLIDE] no images to show");
        return;
    }

    s_slide_idx = 0;
    for (int i = 0; i < n; i++) {
        if (idxs[i] == entry_idx) { s_slide_idx = i; break; }
    }

    s_slide_active = true;
    s_slide_tap_ms = 0;
    lv_obj_clear_flag(s_slide, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_slide);
    slideshow_show_current();
}

// =============================================================================
// Music
// =============================================================================
static void update_player_ui(void) {
    if (s_lbl_pp_icon) lv_label_set_text(s_lbl_pp_icon, s_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    if (s_lbl_audio_state) lv_label_set_text(s_lbl_audio_state, s_playing ? "streaming" : "stopped");
}

static void start_stream(const char* url, const char* name) {
    strncpy(s_play_url, url, sizeof(s_play_url) - 1);
    s_play_url[sizeof(s_play_url) - 1] = '\0';
    strncpy(s_play_name, name ? name : "", sizeof(s_play_name) - 1);
    s_play_name[sizeof(s_play_name) - 1] = '\0';

    if (s_lbl_now) lv_label_set_text(s_lbl_now, s_play_name);

    s_playing = ap_play_url(s_play_url);
    update_player_ui();
}

static void audio_event(int event) {
    s_playing = false;
    Serial.printf("[AP] event %d\n", event);
}

// =============================================================================
// Browsing
// =============================================================================
static void browse_show_loading(void) {
    if (!s_list) return;
    lv_obj_clean(s_list);
    if (s_lbl_browse_title) {
        lv_label_set_text(s_lbl_browse_title, s_mode == MODE_MUSIC ? "Music" : "Images");
    }
    lv_obj_t* b = lv_list_add_btn(s_list, LV_SYMBOL_DOWNLOAD, " loading...");
    lv_obj_set_style_text_color(b, lv_color_hex(0x00E5FF), LV_PART_MAIN);
}

static void back_to_home_cb(lv_event_t* e) {
    (void)e;
    ap_stop();
    s_playing = false;
    s_slide_active = false;
    if (s_slide) lv_obj_add_flag(s_slide, LV_OBJ_FLAG_HIDDEN);
    show_screen(s_home);
}

static void browse_request(const char* url) {
    strncpy(s_dir_url, url, sizeof(s_dir_url) - 1);
    s_dir_url[sizeof(s_dir_url) - 1] = '\0';

    if (!net_is_connected()) {
        // no link: render the offline screen instead of a request that returns -1
        s_entry_count = 0;
        browse_render();
        return;
    }

    browse_show_loading();
    net_start(JOB_LIST, s_dir_url);
}

static void make_mode_root(browse_mode_t mode, const char* base, char* out, size_t cap) {
    const char* sub = (mode == MODE_MUSIC) ? "music/" : "pics/";
    size_t bl = strlen(base);
    bool trailing_slash = (bl > 0 && base[bl - 1] == '/');
    snprintf(out, cap, "%s%s%s", base, trailing_slash ? "" : "/", sub);
}

static void open_browse(browse_mode_t mode) {
    s_mode = mode;
    make_mode_root(mode, s_cfg.server, s_root_url, sizeof(s_root_url));
    s_images_autostart = (mode == MODE_IMAGES);

    Serial.printf("[BROWSE] root %s\n", s_root_url);

    show_screen(s_browse);
    browse_request(s_root_url);
}

static void browse_on_loaded(void) {
    int n = s_entry_count;
    if (n > RD_MAX_ENTRIES) n = RD_MAX_ENTRIES;

    if (n < 0) {
        // transport failure (-1) or HTTP error (-404 ...): say so, do not pretend
        lv_obj_clean(s_list);
        char msg[96];
        if (n == -1) snprintf(msg, sizeof(msg), " server unreachable");
        else         snprintf(msg, sizeof(msg), " HTTP %d from server", -n);

        lv_obj_t* b = lv_list_add_btn(s_list, LV_SYMBOL_WARNING, msg);
        lv_obj_set_style_text_color(b, lv_color_hex(0xFF5555), LV_PART_MAIN);

        lv_obj_t* u = lv_list_add_btn(s_list, LV_SYMBOL_DIRECTORY, s_dir_url);
        lv_obj_set_style_text_color(u, lv_color_hex(0x888899), LV_PART_MAIN);

        lv_obj_t* h = lv_list_add_btn(s_list, LV_SYMBOL_SETTINGS, " check Settings -> Server");
        lv_obj_set_style_text_color(h, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
        s_srv_state = 2;
        return;
    }
    if (n == 0) n = 0;

    // <server>/music or <server>/pics missing? fall back to the server root once
    if (n == 0 && strcmp(s_dir_url, s_cfg.server) != 0) {
        Serial.printf("[BROWSE] '%s' empty/unavailable, falling back to %s\n",
                      s_dir_url, s_cfg.server);
        strncpy(s_root_url, s_cfg.server, sizeof(s_root_url) - 1);
        s_root_url[sizeof(s_root_url) - 1] = '\0';
        browse_request(s_cfg.server);
        return;
    }

    browse_render();

    // Images: list the folder, then start the slideshow automatically
    if (s_images_autostart && s_mode == MODE_IMAGES) {
        s_images_autostart = false;
        int idxs[RD_MAX_ENTRIES];
        if (slideshow_collect(idxs, RD_MAX_ENTRIES) > 0) {
            slideshow_start(idxs[0]);
        } else {
            Serial.println("[SLIDE] pics folder has no images");
        }
    }
}

static void browse_back_cb(lv_event_t* e) {
    (void)e;

    size_t root_len = strlen(s_root_url);
    size_t cur_len  = strlen(s_dir_url);

    if (cur_len <= root_len + 1) {
        show_screen(s_home);
        return;
    }

    char up[sizeof(s_dir_url)];
    strncpy(up, s_dir_url, sizeof(up) - 1);
    up[sizeof(up) - 1] = '\0';

    char* slash = strrchr(up, '/');
    if (slash && slash != up) *slash = '\0';

    size_t l = strlen(up);
    if (l && up[l - 1] != '/' && l + 1 < sizeof(up)) {
        up[l] = '/';
        up[l + 1] = '\0';
    }

    if (strncmp(up, s_root_url, root_len) != 0) {
        strncpy(up, s_root_url, sizeof(up) - 1);
        up[sizeof(up) - 1] = '\0';
    }

    browse_request(up);
}

static void entry_click_cb(lv_event_t* e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_entry_count) return;

    rd_entry_t* en = &s_entries[i];

    if (en->is_dir) {
        // request asynchronously: never clean the list from inside its own event
        browse_request(en->url);
        return;
    }

    if (s_mode == MODE_MUSIC) start_stream(en->url, en->name);
    else                      slideshow_start(i);
}

static void browse_render(void) {
    if (!s_list || !s_entries) return;
    lv_obj_clean(s_list);

    if (s_lbl_browse_title) {
        lv_label_set_text(s_lbl_browse_title, s_mode == MODE_MUSIC ? "Music" : "Images");
    }

    if (!net_is_connected()) {
        lv_obj_t* b = lv_list_add_btn(s_list, LV_SYMBOL_WARNING, " WiFi offline");
        lv_obj_set_style_text_color(b, lv_color_hex(0xFFAA00), LV_PART_MAIN);
        lv_obj_t* b2 = lv_list_add_btn(s_list, LV_SYMBOL_SETTINGS, " open Settings");
        lv_obj_set_style_text_color(b2, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
        return;
    }

    int shown = 0;
    for (int i = 0; i < s_entry_count; i++) {
        bool wanted;
        if (s_entries[i].is_dir) wanted = !s_entries[i].is_parent;
        else wanted = (s_mode == MODE_MUSIC) ? rd_is_audio(s_entries[i].name)
                                             : rd_is_image(s_entries[i].name);
        if (!wanted) continue;

        char line[80];
        if (s_entries[i].is_dir) {
            snprintf(line, sizeof(line), " %s/", s_entries[i].name);
        } else if (s_entries[i].size_bytes) {
            snprintf(line, sizeof(line), " %s  %luK", s_entries[i].name,
                     (unsigned long)(s_entries[i].size_bytes / 1024));
        } else {
            snprintf(line, sizeof(line), " %s", s_entries[i].name);
        }

        lv_obj_t* b = lv_list_add_btn(s_list,
                                      s_entries[i].is_dir ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_FILE,
                                      line);
        lv_obj_set_style_text_font(b, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_add_event_cb(b, entry_click_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        shown++;
    }

    if (shown == 0) {
        char none[110];
        snprintf(none, sizeof(none), s_mode == MODE_MUSIC ? " no MP3 in %s" : " no images in %s",
                 s_dir_url);
        lv_obj_t* b = lv_list_add_btn(s_list, LV_SYMBOL_FILE, none);
        lv_obj_set_style_text_color(b, lv_color_hex(0x888899), LV_PART_MAIN);
    }
}

// =============================================================================
// Settings
// =============================================================================
// ---------------------------------------------------------------------------
// Settings: a scrollable menu, so everything fits the 320x240 landscape screen
// ---------------------------------------------------------------------------
static char s_edit_hu[NET_USER_LEN];
static char s_edit_hp[NET_PASS_LEN];

static lv_obj_t* s_settings_list = nullptr;
static lv_obj_t* s_scan_modal = nullptr;

typedef enum {
    ROW_SSID = 0, ROW_PASS, ROW_SCAN, ROW_SERVER, ROW_HUSER, ROW_HPASS, ROW_SLIDE, ROW_DIAG
} settings_row_t;

static void settings_rebuild(void);
static void open_scan_modal(void);
static void apply_and_connect(void);

static void edit_close(void) {
    if (s_edit_modal) {
        lv_obj_del_async(s_edit_modal);   // never delete from inside its own event
        s_edit_modal = nullptr;
    }
    s_edit_target = nullptr;
}

static void kb_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t* kb = lv_event_get_target(e);

    if (code == LV_EVENT_READY) {
        lv_obj_t* ta = lv_keyboard_get_textarea(kb);
        if (ta && s_edit_target && s_edit_cap) {
            const char* txt = lv_textarea_get_text(ta);
            strncpy(s_edit_target, txt ? txt : "", s_edit_cap - 1);
            s_edit_target[s_edit_cap - 1] = '\0';
        }
        edit_close();
        settings_rebuild();
    } else if (code == LV_EVENT_CANCEL) {
        edit_close();
    } else if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t* ta = lv_keyboard_get_textarea(kb);
        if (ta) lv_textarea_set_cursor_pos(ta, LV_TEXTAREA_CURSOR_LAST);
    }
}

static void edit_field(const char* title, char* buf, size_t cap, bool password) {
    edit_close();

    s_edit_target = buf;
    s_edit_cap = cap;

    s_edit_modal = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_edit_modal, SCR_W, SCR_H);
    lv_obj_set_pos(s_edit_modal, 0, 0);
    lv_obj_set_style_bg_color(s_edit_modal, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_edit_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_edit_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_edit_modal, 4, LV_PART_MAIN);
    lv_obj_clear_flag(s_edit_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* lbl = lv_label_create(s_edit_modal);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 4, 2);

    lv_obj_t* ta = lv_textarea_create(s_edit_modal);
    lv_obj_set_size(ta, SCR_W - 16, 34);
    lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, 18);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, password);
    lv_textarea_set_max_length(ta, (uint16_t)(cap - 1));
    lv_textarea_set_text(ta, buf);

    lv_obj_t* kb = lv_keyboard_create(s_edit_modal);
    lv_obj_set_size(kb, SCR_W, 130);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_add_event_cb(kb, kb_event_cb, LV_EVENT_ALL, NULL);
}

// ---- WiFi scan picker -----------------------------------------------------
static void scan_close_cb(lv_event_t* e) {
    (void)e;
    // lv_obj_del() here would free the button whose event is running -> heap
    // corruption that surfaced later as a panic in an unrelated task
    if (s_scan_modal) {
        lv_obj_del_async(s_scan_modal);
        s_scan_modal = nullptr;
    }
}

static void scan_pick_cb(lv_event_t* e) {
    const char* ssid = (const char*)lv_event_get_user_data(e);
    if (ssid) {
        strncpy(s_edit_ssid, ssid, NET_SSID_LEN - 1);
        s_edit_ssid[NET_SSID_LEN - 1] = '\0';
        Serial.printf("[SET] picked SSID '%s'\n", s_edit_ssid);
    }
    scan_close_cb(e);
    settings_rebuild();

    if (!net_is_connected() && s_edit_ssid[0] && s_edit_pass[0]) {
        Serial.println("[SET] link is down after the scan, reconnecting");
        apply_and_connect();
    }
}

static void open_scan_modal(void) {
    static char f_ssids[16][NET_SSID_LEN];
    int n = net_scan(f_ssids, 16);

    scan_close_cb(NULL);

    s_scan_modal = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_scan_modal, SCR_W, SCR_H);
    lv_obj_set_pos(s_scan_modal, 0, 0);
    lv_obj_set_style_bg_color(s_scan_modal, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_scan_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_scan_modal, 4, LV_PART_MAIN);
    lv_obj_clear_flag(s_scan_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* hd = lv_label_create(s_scan_modal);
    lv_label_set_text(hd, "pick a network");
    lv_obj_set_style_text_color(hd, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(hd, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(hd, LV_ALIGN_TOP_LEFT, 4, 0);

    lv_obj_t* list = lv_list_create(s_scan_modal);
    lv_obj_set_size(list, SCR_W - 8, SCR_H - 28);
    lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);

    lv_obj_t* cancel = lv_list_add_btn(list, LV_SYMBOL_CLOSE, " cancel");
    lv_obj_add_event_cb(cancel, scan_close_cb, LV_EVENT_CLICKED, NULL);

    if (n == 0) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_WARNING, " no networks found");
        lv_obj_set_style_text_color(b, lv_color_hex(0xFFAA00), LV_PART_MAIN);
        return;
    }
    for (int i = 0; i < n; i++) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_WIFI, f_ssids[i]);
        lv_obj_set_style_text_font(b, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_add_event_cb(b, scan_pick_cb, LV_EVENT_CLICKED, (void*)f_ssids[i]);
    }
}

// ---- rows ---------------------------------------------------------------
static volatile bool s_diag_busy = false;

// Probe one URL the way the app does (same auth), print status + magic bytes
static void diag_probe_url(const char* label, const char* url) {
    static HTTPClient http;        // large objects stay off the task stack
    static NetworkClient client;
    http.setConnectTimeout(5000);
    http.setTimeout(8000);

    if (!http.begin(client, url)) {
        Serial.printf("[DIAG] %-6s %s -> cannot parse URL\n", label, url);
        return;
    }
    if (s_cfg.http_user[0]) http.setAuthorization(s_cfg.http_user, s_cfg.http_pass);

    int code = http.GET();
    int len  = http.getSize();
    uint8_t head[48];
    int got = 0;

    if (code == HTTP_CODE_OK) {
        NetworkClient* st = http.getStreamPtr();
        uint32_t t0 = millis();
        while (st && got < (int)sizeof(head) && millis() - t0 < 1500) {
            int avail = st->available();
            if (avail <= 0) {
                if (!http.connected()) break;
                delay(5);
                continue;
            }
            int want = (avail < (int)sizeof(head) - got) ? avail : (int)sizeof(head) - got;
            int n = st->read(head + got, want);
            if (n <= 0) break;
            got += n;
        }
    }
    http.end();

    Serial.printf("[DIAG] %-6s %s -> HTTP %d, %d bytes", label, url, code, len);
    if (got) {
        Serial.print(", head:");
        for (int i = 0; i < got && i < 12; i++) Serial.printf(" %02X", head[i]);
        // ASCII preview helps spot an HTML error page or a login form
        Serial.print("  \"");
        for (int i = 0; i < got && i < 12; i++) {
            char ch = (char)head[i];
            Serial.print((ch >= 32 && ch < 127) ? ch : '.');
        }
        Serial.print("\"");
    }
    Serial.println();

    if (code == 401) Serial.println("[DIAG]       401 = .htpasswd credentials rejected (HTTP user/pass)");
    if (code == 404) Serial.println("[DIAG]       404 = path wrong, or autoindex/directory listing disabled");
}

static void diag_http_paths(void) {
    Serial.println("[DIAG] ---------- HTTP checks (same calls the app makes) ----------");

    diag_probe_url("root", s_cfg.server);

    // 8-entry scratch table: never disturb the browse list
    rd_entry_t* tmp = (rd_entry_t*)calloc(8, sizeof(rd_entry_t));
    if (!tmp) {
        Serial.println("[DIAG] out of memory for the HTTP check");
        return;
    }

    char url[NET_SERVER_LEN + 96];
    const browse_mode_t modes[2] = { MODE_MUSIC, MODE_IMAGES };
    const char* names[2] = { "music", "pics" };

    for (int m = 0; m < 2; m++) {
        make_mode_root(modes[m], s_cfg.server, url, sizeof(url));
        int n = rd_list(url, s_cfg.http_user, s_cfg.http_pass, tmp, 8);

        if (n < 0) {
            Serial.printf("[DIAG] %-6s %s -> FAILED (%d)%s\n", names[m], url, n,
                          (n == -1) ? " no connection" : "");
        } else {
            Serial.printf("[DIAG] %-6s %s -> %d entries\n", names[m], url, n);
        }

        // probe the first matching file, if any
        for (int i = 0; i < n; i++) {
            bool media = (m == 0) ? rd_is_audio(tmp[i].name) : rd_is_image(tmp[i].name);
            if (tmp[i].is_dir || !media) continue;
            diag_probe_url("file", tmp[i].url);
            break;
        }
    }

    free(tmp);
    Serial.println("[DIAG] ---------------------------------------------------------");
}

static volatile bool s_diag_pending = false;

// Runs on the loop task: 16 KB of stack (see ARDUINO_LOOP_STACK_SIZE). Two earlier
// attempts used a dedicated task with 4 KB and 10 KB and the HTTPClient frames
// overflowed it (panic: InstrFetchProhibited, PC=0).
static void diag_run(void) {
    net_diag_report(s_cfg.server);
    diag_http_paths();
    Serial.printf("[DIAG] loop-task stack headroom: %u bytes\n",
                  (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
}

static volatile bool s_conn_busy = false;
static volatile bool s_conn_done = false;

static void link_after_connect(void) {
    if (!net_is_connected()) { s_srv_state = 0; return; }

    net_mdns_start("cyd");

    bool ok = net_probe_url(s_cfg.server, s_cfg.http_user, s_cfg.http_pass, 5000);
    s_srv_state = ok ? 1 : 2;

    if (!ok) {
        Serial.println("[SRV] WiFi is up but the media server did not answer.");
        Serial.printf("[SRV] stored Server = %s\n", s_cfg.server);
    }
}

static void update_link_label(void) {
    if (!s_lbl_net) return;

    const char* txt;
    lv_color_t col;

    if (!net_is_connected()) {
        txt = net_status_text();
        col = lv_color_hex(0xFFAA00);
    } else if (s_srv_state == 2) {
        txt = "WiFi ok - media server unreachable";
        col = lv_color_hex(0xFF5555);
    } else {
        txt = net_ip_string();
        col = lv_color_hex(0x8888AA);
    }

    lv_label_set_text(s_lbl_net, txt);
    lv_obj_set_style_text_color(s_lbl_net, col, LV_PART_MAIN);
}

static void connect_task(void* arg) {
    (void)arg;
    bool ok = net_connect(&s_cfg, 24000);
    Serial.printf("[SET] connect %s (%s)\n", ok ? "OK" : "FAILED", net_status_text());
    if (ok) link_after_connect();
    s_conn_busy = false;
    s_conn_done = true;
    vTaskDelete(nullptr);
}

static void apply_and_connect(void) {
    strncpy(s_cfg.ssid, s_edit_ssid, NET_SSID_LEN - 1);
    s_cfg.ssid[NET_SSID_LEN - 1] = '\0';
    strncpy(s_cfg.pass, s_edit_pass, NET_PASS_LEN - 1);
    s_cfg.pass[NET_PASS_LEN - 1] = '\0';
    strncpy(s_cfg.server, s_edit_srv, NET_SERVER_LEN - 1);
    s_cfg.server[NET_SERVER_LEN - 1] = '\0';
    strncpy(s_cfg.http_user, s_edit_hu, NET_USER_LEN - 1);
    s_cfg.http_user[NET_USER_LEN - 1] = '\0';
    strncpy(s_cfg.http_pass, s_edit_hp, NET_PASS_LEN - 1);
    s_cfg.http_pass[NET_PASS_LEN - 1] = '\0';

    net_config_save(&s_cfg);
    ap_set_auth(s_cfg.http_user, s_cfg.http_pass);

    if (s_conn_busy) {
        Serial.println("[SET] connect already running");
        return;
    }

    // connect on core 0: 20+ s of association attempts must not freeze LVGL
    s_conn_busy = true;
    s_conn_done = false;
    if (xTaskCreatePinnedToCore(connect_task, "wifi", 4096, nullptr, 1, nullptr, 0) != pdPASS) {
        s_conn_busy = false;
        net_connect(&s_cfg, 20000);
        settings_rebuild();
    } else {
        settings_rebuild();      // shows "connecting..." via net_status_text()
    }
}

static void settings_row_cb(lv_event_t* e) {
    int id = (int)(intptr_t)lv_event_get_user_data(e);

    switch (id) {
        case ROW_SSID:   edit_field("WiFi network", s_edit_ssid, NET_SSID_LEN, false); break;
        case ROW_PASS:   edit_field("WiFi password", s_edit_pass, NET_PASS_LEN, true); break;
        case ROW_SCAN:   open_scan_modal(); break;
        case ROW_SERVER: edit_field("Server URL", s_edit_srv, NET_SERVER_LEN, false); break;
        case ROW_HUSER:  edit_field("HTTP user (.htpasswd)", s_edit_hu, NET_USER_LEN, false); break;
        case ROW_HPASS:  edit_field("HTTP password (.htpasswd)", s_edit_hp, NET_PASS_LEN, true); break;
        case ROW_SLIDE: {
            static const uint16_t steps[] = { 3, 5, 8, 15, 30, 60 };
            uint16_t cur = s_cfg.slide_sec;
            int next = 0;
            for (int i = 0; i < 6; i++) {
                if (steps[i] == cur) { next = (i + 1) % 6; break; }
            }
            s_cfg.slide_sec = steps[next];
            net_config_save(&s_cfg);
            settings_rebuild();
            break;
        }
        case ROW_DIAG:
            Serial.println("[DIAG] running net test, see the serial log");
            s_diag_pending = true;
            break;
        default: break;
    }
}

static void settings_rebuild(void) {
    if (!s_settings_list) return;
    lv_obj_clean(s_settings_list);

    char buf[110];
    static const struct { int id; const char* sym; } rows[] = {
        { ROW_SSID,   LV_SYMBOL_WIFI      },
        { ROW_PASS,   LV_SYMBOL_EDIT      },
        { ROW_SCAN,   LV_SYMBOL_REFRESH   },
        { ROW_SERVER, LV_SYMBOL_DIRECTORY },
        { ROW_HUSER,  LV_SYMBOL_EDIT      },
        { ROW_HPASS,  LV_SYMBOL_KEYBOARD  },
        { ROW_SLIDE,  LV_SYMBOL_IMAGE     },
        { ROW_DIAG,   LV_SYMBOL_LIST      },
    };
    const int row_count = sizeof(rows) / sizeof(rows[0]);

    for (int i = 0; i < row_count; i++) {
        const char* label = "";
        const char* value = "";

        switch (rows[i].id) {
            case ROW_SSID:   label = "WiFi";         value = s_edit_ssid[0] ? s_edit_ssid : "<not set>"; break;
            case ROW_PASS:   label = "WiFi pass";    value = s_edit_pass[0] ? "********" : "<not set>"; break;
            case ROW_SCAN:   label = "Network";      value = net_is_connected() ? net_ip_string() : net_status_text(); break;
            case ROW_SERVER: label = "Server";       value = s_edit_srv; break;
            case ROW_HUSER:  label = "HTTP user";    value = s_edit_hu[0] ? s_edit_hu : "<none>"; break;
            case ROW_HPASS:  label = "HTTP pass";    value = s_edit_hp[0] ? "********" : "<none>"; break;
            case ROW_SLIDE: {
                label = "Slide";
                snprintf(buf, sizeof(buf), "%us", (unsigned)s_cfg.slide_sec);
                value = buf;
                break;
            }
            default: break;
        }

        char line[110];
        if (value[0]) snprintf(line, sizeof(line), " %s:  %s", label, value);
        else          snprintf(line, sizeof(line), " %s", label);

        lv_obj_t* b = lv_list_add_btn(s_settings_list, rows[i].sym, line);
        lv_obj_set_style_text_font(b, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_color(b, lv_color_hex(0xE8E8F0), LV_PART_MAIN);
        lv_obj_add_event_cb(b, settings_row_cb, LV_EVENT_CLICKED, (void*)(intptr_t)rows[i].id);
    }
}

static void tone_btn_cb(lv_event_t* e) {
    (void)e;
    ap_test_tone(1500);
}

static void click_btn_cb(lv_event_t* e) {
    (void)e;
    ap_test_click(2000);
}

static void save_btn_cb(lv_event_t* e) {
    (void)e;
    apply_and_connect();
}

static void build_settings(void) {
    s_settings = mk_screen();
    mk_topbar(s_settings, "Settings", back_to_home_cb, NULL);

    strncpy(s_edit_ssid, s_cfg.ssid, NET_SSID_LEN - 1);
    strncpy(s_edit_pass, s_cfg.pass, NET_PASS_LEN - 1);
    strncpy(s_edit_srv,  s_cfg.server, NET_SERVER_LEN - 1);
    strncpy(s_edit_hu,   s_cfg.http_user, NET_USER_LEN - 1);
    strncpy(s_edit_hp,   s_cfg.http_pass, NET_PASS_LEN - 1);

    s_settings_list = lv_list_create(s_settings);
    lv_obj_set_size(s_settings_list, SCR_W, SCR_H - TOP_H - 34);
    lv_obj_align(s_settings_list, LV_ALIGN_TOP_MID, 0, TOP_H);
    lv_obj_set_style_bg_color(s_settings_list, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_settings_list, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_settings_list, 2, LV_PART_MAIN);

    // footer buttons: no scrolling needed to reach the two actions that matter
    lv_obj_t* tone = lv_btn_create(s_settings);
    lv_obj_set_size(tone, (SCR_W - 20) / 3, 30);
    lv_obj_align(tone, LV_ALIGN_BOTTOM_LEFT, 4, -2);
    lv_obj_set_style_bg_color(tone, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_color(tone, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_border_width(tone, 1, LV_PART_MAIN);
    lv_obj_add_event_cb(tone, tone_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* tl = lv_label_create(tone);
    lv_label_set_text(tl, LV_SYMBOL_VOLUME_MAX " Tone");
    lv_obj_set_style_text_font(tl, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_center(tl);

    lv_obj_t* click = lv_btn_create(s_settings);
    lv_obj_set_size(click, (SCR_W - 20) / 3, 30);
    lv_obj_align(click, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_style_bg_color(click, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_color(click, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_border_width(click, 1, LV_PART_MAIN);
    lv_obj_add_event_cb(click, click_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* cl = lv_label_create(click);
    lv_label_set_text(cl, LV_SYMBOL_BELL " Click");
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_center(cl);

    lv_obj_t* save = lv_btn_create(s_settings);
    lv_obj_set_size(save, (SCR_W - 20) / 3, 30);
    lv_obj_align(save, LV_ALIGN_BOTTOM_RIGHT, -4, -2);
    lv_obj_set_style_bg_color(save, lv_color_hex(0x00323C), LV_PART_MAIN);
    lv_obj_set_style_border_color(save, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_border_width(save, 1, LV_PART_MAIN);
    lv_obj_add_event_cb(save, save_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* sl2 = lv_label_create(save);
    lv_label_set_text(sl2, LV_SYMBOL_SAVE " Save");
    lv_obj_set_style_text_font(sl2, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_center(sl2);

    settings_rebuild();
}

// =============================================================================
// Home + browse + slideshow screens
// =============================================================================
static void home_music_cb(lv_event_t* e)    { (void)e; open_browse(MODE_MUSIC); }
static void home_images_cb(lv_event_t* e)   { (void)e; open_browse(MODE_IMAGES); }
static void home_settings_cb(lv_event_t* e) { (void)e; show_screen(s_settings); }

static void build_home(void) {
    s_home = mk_screen();
    mk_topbar(s_home, "CYD Media", NULL, NULL);

    const char* names[3] = { "Music", "Images", "Settings" };
    const char* syms[3]  = { LV_SYMBOL_AUDIO, LV_SYMBOL_IMAGE, LV_SYMBOL_SETTINGS };
    lv_event_cb_t cbs[3] = { home_music_cb, home_images_cb, home_settings_cb };

    for (int i = 0; i < 3; i++) {
        lv_obj_t* b = lv_btn_create(s_home);
        lv_obj_set_size(b, SCR_W - 80, 46);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, TOP_H + 10 + i * 56);
        lv_obj_set_style_radius(b, 10, LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x1A1A22), LV_PART_MAIN);
        lv_obj_set_style_border_color(b, lv_color_hex(0x00E5FF), LV_PART_MAIN);
        lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
        lv_obj_add_event_cb(b, cbs[i], LV_EVENT_CLICKED, NULL);

        lv_obj_t* l = lv_label_create(b);
        lv_label_set_text_fmt(l, "%s  %s", syms[i], names[i]);
        lv_obj_set_style_text_color(l, lv_color_hex(0xE8E8F0), LV_PART_MAIN);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_center(l);
    }

    // connection state, so a WiFi problem is visible without a serial console
    s_lbl_net = lv_label_create(s_home);
    lv_label_set_text(s_lbl_net, net_status_text());
    lv_obj_set_style_text_color(s_lbl_net, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_net, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_net, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void playpause_cb(lv_event_t* e) {
    (void)e;
    if (s_playing) {
        ap_stop();
        s_playing = false;
    } else if (s_play_url[0]) {
        s_playing = ap_play_url(s_play_url);
    }
    update_player_ui();
}

static void stop_cb(lv_event_t* e) {
    (void)e;
    ap_stop();
    s_playing = false;
    update_player_ui();
}

static void volume_cb(lv_event_t* e) {
    lv_obj_t* sl = lv_event_get_target(e);
    uint8_t v = (uint8_t)lv_slider_get_value(sl);
    s_cfg.volume = v;
    ap_set_volume(v);
    net_config_save(&s_cfg);
}

static void build_browse(void) {
    s_browse = mk_screen();
    mk_topbar(s_browse, "Browsing", browse_back_cb, &s_lbl_browse_title);

    s_list = lv_list_create(s_browse);
    lv_obj_set_size(s_list, SCR_W, SCR_H - TOP_H - BAR_H);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, TOP_H);
    lv_obj_set_style_bg_color(s_list, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_list, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_list, 2, LV_PART_MAIN);

    // fixed player dock
    lv_obj_t* dock = lv_obj_create(s_browse);
    lv_obj_set_size(dock, SCR_W, BAR_H);
    lv_obj_align(dock, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(dock, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_width(dock, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(dock, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dock, 2, LV_PART_MAIN);
    lv_obj_clear_flag(dock, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_now = lv_label_create(dock);
    lv_label_set_text(s_lbl_now, "nothing playing");
    lv_label_set_long_mode(s_lbl_now, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_lbl_now, SCR_W - 8);
    lv_obj_set_style_text_color(s_lbl_now, lv_color_hex(0xCCCCDD), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_now, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_now, LV_ALIGN_TOP_LEFT, 4, 0);

    lv_obj_t* pp = lv_btn_create(dock);
    lv_obj_set_size(pp, 38, 30);
    lv_obj_align(pp, LV_ALIGN_BOTTOM_LEFT, 2, 0);
    lv_obj_set_style_radius(pp, 15, LV_PART_MAIN);
    lv_obj_set_style_bg_color(pp, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_add_event_cb(pp, playpause_cb, LV_EVENT_CLICKED, NULL);
    s_lbl_pp_icon = lv_label_create(pp);
    lv_label_set_text(s_lbl_pp_icon, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(s_lbl_pp_icon, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_center(s_lbl_pp_icon);

    lv_obj_t* stopb = lv_btn_create(dock);
    lv_obj_set_size(stopb, 30, 30);
    lv_obj_align(stopb, LV_ALIGN_BOTTOM_LEFT, 44, 0);
    lv_obj_set_style_radius(stopb, 15, LV_PART_MAIN);
    lv_obj_set_style_bg_color(stopb, lv_color_hex(0x2A2A36), LV_PART_MAIN);
    lv_obj_add_event_cb(stopb, stop_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* sl2 = lv_label_create(stopb);
    lv_label_set_text(sl2, LV_SYMBOL_STOP);
    lv_obj_center(sl2);

    s_lbl_audio_state = lv_label_create(dock);
    lv_label_set_text(s_lbl_audio_state, "stopped");
    lv_obj_set_style_text_color(s_lbl_audio_state, lv_color_hex(0x777788), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_audio_state, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_audio_state, LV_ALIGN_BOTTOM_LEFT, 78, -2);

    lv_obj_t* vol = lv_slider_create(dock);
    lv_obj_set_size(vol, SCR_W - 176, 8);
    lv_obj_align(vol, LV_ALIGN_BOTTOM_RIGHT, -6, -6);
    lv_slider_set_range(vol, 0, 100);
    lv_slider_set_value(vol, s_cfg.volume, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vol, lv_color_hex(0x00E5FF), LV_PART_INDICATOR);
    lv_obj_add_event_cb(vol, volume_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void build_slideshow(void) {
    s_slide = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_slide, SCR_W, SCR_H);
    lv_obj_set_pos(s_slide, 0, 0);
    lv_obj_set_style_bg_color(s_slide, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_slide, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_slide, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_slide, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_slide, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_slide, slideshow_click_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* hint = lv_label_create(s_slide);
    lv_label_set_text(hint, "tap left = prev   right = next   double tap = exit");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x333333), LV_PART_MAIN);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);

    lv_obj_add_flag(s_slide, LV_OBJ_FLAG_HIDDEN);
}

// =============================================================================
// setup / loop
// =============================================================================
void setup() {
    Serial.begin(115200);
    delay(300);
    Serial.println("\n=== CYD network media client ===");

    // 16 KB of file entries: heap, because .bss is nearly exhausted on the CYD
    s_entries = (rd_entry_t*)calloc(RD_MAX_ENTRIES, sizeof(rd_entry_t));
    if (!s_entries) Serial.println("[MEM] entry table allocation failed");

    net_config_load(&s_cfg);
    ap_set_volume(s_cfg.volume);
    ap_set_auth(s_cfg.http_user, s_cfg.http_pass);
    ap_init();
    ap_set_event_cb(audio_event);

    tft.init();
    tft.setRotation(LCD_ROTATION);   // landscape, 90° counter-clockwise
    tft.setBrightness(200);
    tft.fillScreen(TFT_BLACK);
    Serial.printf("[TFT] %ldx%ld\n", (long)tft.width(), (long)tft.height());

    lv_init();
    lv_color_t* b1 = (lv_color_t*)heap_caps_malloc(SCR_W * 20 * sizeof(lv_color_t),
                                                   MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    lv_color_t* b2 = (lv_color_t*)heap_caps_malloc(SCR_W * 20 * sizeof(lv_color_t),
                                                   MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b1) {
        Serial.println("[LVGL] buffer alloc failed");
        return;
    }
    static lv_disp_draw_buf_t draw_buf;
    lv_disp_draw_buf_init(&draw_buf, b1, b2, SCR_W * 20);

    static lv_disp_drv_t dd;
    lv_disp_drv_init(&dd);
    dd.hor_res  = tft.width();
    dd.ver_res  = tft.height();
    dd.flush_cb = disp_flush_cb;
    dd.draw_buf = &draw_buf;
    lv_disp_drv_register(&dd);

    static lv_indev_drv_t id;
    lv_indev_drv_init(&id);
    id.type    = LV_INDEV_TYPE_POINTER;
    id.read_cb = touch_read_cb;
    lv_indev_drv_register(&id);

    build_home();
    build_browse();
    build_settings();
    build_slideshow();
    show_screen(s_home);

    bool ok = net_connect(&s_cfg, 24000);
    if (ok) {
        Serial.printf("[NET] IP %s\n", net_ip_string());
        link_after_connect();
    } else {
        Serial.println("[NET] offline - open Settings");
    }
    update_link_label();

    Serial.println("[UI] ready");
}

void loop() {
    lv_timer_handler();

    if (s_diag_pending) {
        s_diag_pending = false;
        diag_run();
    }

    // the WiFi connect task finished
    if (s_conn_done) {
        s_conn_done = false;
        update_link_label();
        settings_rebuild();
    }

    // a worker task finished: apply its result here, in the UI task
    if (s_job_done) {
        s_job_done = false;
        if (s_job_kind == JOB_LIST) browse_on_loaded();
        s_job_kind = JOB_NONE;
    }

    // slideshow: decode + blit here, on the display task
    if (s_slide_need_draw && s_slide_active) {
        s_slide_need_draw = false;
        slideshow_draw_current();
    }

    // auto-advance, but never while a download is in flight
    if (s_slide_active && !s_job_busy) {
        uint32_t dwell = (uint32_t)s_cfg.slide_sec * 1000UL;
        if (dwell < 3000UL) dwell = 3000UL;
        if (millis() - s_slide_last >= dwell) slideshow_step(+1);
    }

    delay(5);
}

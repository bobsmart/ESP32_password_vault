#include "ui/ui_player.h"
#include "media_library.h"
#include "sd_card_manager.h"
#include "audio_mp3.h"
// FS headers MUST precede LovyanGFX so its filesystem templates instantiate
#include <FS.h>
#include <SD_MMC.h>
#include "display_instance.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// =============================================================================
// Palette
// =============================================================================
#define C_BG        0x101014
#define C_BAR       0x1A1A22
#define C_BAR2      0x22222C
#define C_ACCENT    0x00E5FF
#define C_TEXT      0xE8E8F0
#define C_DIM       0x8A8A99
#define C_WARN      0xFFB020

// =============================================================================
// State
// =============================================================================
static ui_callbacks_t s_cb;

static lv_obj_t* s_home = NULL;
static lv_obj_t* s_music = NULL;
static lv_obj_t* s_images = NULL;
static lv_obj_t* s_settings = NULL;

static lv_obj_t* s_tabview = NULL;
static lv_obj_t* s_list_folders = NULL;
static lv_obj_t* s_list_artists = NULL;
static lv_obj_t* s_list_albums = NULL;
static lv_obj_t* s_list_playlist = NULL;
static lv_obj_t* s_lbl_path = NULL;
static lv_obj_t* s_lbl_toast = NULL;

static lv_obj_t* s_mini_title = NULL;
static lv_obj_t* s_mini_sub = NULL;
static lv_obj_t* s_lbl_play_icon = NULL;
static lv_obj_t* s_slider_vol = NULL;
static lv_obj_t* s_slider_bright = NULL;
static lv_obj_t* s_lbl_card = NULL;
static lv_obj_t* s_sw_bt = NULL;
static lv_obj_t* s_lbl_bt = NULL;

static lv_obj_t* s_modal = NULL;
static lv_obj_t* s_viewer = NULL;

static ui_mode_t s_mode = UI_MODE_HOME;

// Static storage (never on the LVGL task stack)
static media_file_item_t s_dir_items[MAX_MEDIA_FILES];
static int s_dir_count = 0;
static int s_dir_top_count = 0;
static media_file_item_t s_img_items[MAX_MEDIA_FILES];
static int s_img_count = 0;

static const char* s_artist_names[LIB_MAX_GROUPS];
static const char* s_album_names[LIB_MAX_GROUPS];
static int s_group_idx[LIB_MAX_TRACKS];
static int s_group_n = 0;
static char s_dir[80] = "/";
static char s_cur_artist[48] = "";

// =============================================================================
// Small helpers
// =============================================================================
static lv_obj_t* mk_bar(lv_obj_t* parent, int32_t h, uint32_t color) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_set_size(o, LV_PCT(100), h);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(o, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(o, 4, LV_PART_MAIN);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t* mk_screen(lv_obj_t* parent) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(o, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(o, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(o, 0, LV_PART_MAIN);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t* mk_icon_btn(lv_obj_t* parent, const char* symbol, int32_t size, lv_event_cb_t cb, void* ud) {
    lv_obj_t* b = lv_btn_create(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_set_style_radius(b, size / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_BAR2), LV_PART_MAIN);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, symbol);
    lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), LV_PART_MAIN);
    lv_obj_center(l);
    return b;
}

static void set_screen(ui_mode_t mode) {
    s_mode = mode;
    if (s_home)     { if (mode == UI_MODE_HOME)     lv_obj_clear_flag(s_home, LV_OBJ_FLAG_HIDDEN);     else lv_obj_add_flag(s_home, LV_OBJ_FLAG_HIDDEN); }
    if (s_music)    { if (mode == UI_MODE_MUSIC)    lv_obj_clear_flag(s_music, LV_OBJ_FLAG_HIDDEN);    else lv_obj_add_flag(s_music, LV_OBJ_FLAG_HIDDEN); }
    if (s_images)   { if (mode == UI_MODE_IMAGES)   lv_obj_clear_flag(s_images, LV_OBJ_FLAG_HIDDEN);   else lv_obj_add_flag(s_images, LV_OBJ_FLAG_HIDDEN); }
    if (s_settings) { if (mode == UI_MODE_SETTINGS) lv_obj_clear_flag(s_settings, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_settings, LV_OBJ_FLAG_HIDDEN); }
}

// =============================================================================
// Modal
// =============================================================================
static void modal_close(void) {
    if (s_modal) {
        lv_obj_del(s_modal);
        s_modal = NULL;
    }
}

static void modal_close_cb(lv_event_t* e) {
    (void)e;
    modal_close();
}

static lv_obj_t* modal_create(const char* title, lv_obj_t** list_out) {
    modal_close();
    lv_obj_t* scr = lv_scr_act();
    s_modal = lv_obj_create(scr);
    lv_obj_set_size(s_modal, LV_PCT(90), LV_PCT(82));
    lv_obj_center(s_modal);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(C_BAR), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_modal, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_modal, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_modal, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_modal, 6, LV_PART_MAIN);

    lv_obj_t* hdr = mk_bar(s_modal, 32, C_BAR2);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_t* l = lv_label_create(hdr);
    lv_label_set_text(l, title ? title : "");
    lv_obj_set_style_text_color(l, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t* close = mk_icon_btn(hdr, LV_SYMBOL_CLOSE, 24, modal_close_cb, NULL);
    lv_obj_align(close, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(close, lv_color_hex(0xCC3344), LV_PART_MAIN);

    lv_obj_t* list = lv_list_create(s_modal);
    lv_obj_set_size(list, LV_PCT(100), LV_PCT(80));
    lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);

    if (list_out) *list_out = list;
    return s_modal;
}

// =============================================================================
// Track-group modal (artist / album contents)
// =============================================================================
static void group_track_click_cb(lv_event_t* e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_cb.play_track) s_cb.play_track(idx);
    modal_close();
}

static void group_track_long_cb(lv_event_t* e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_cb.add_track) s_cb.add_track(idx);
    if (s_cb.add_track) ui_toast("Added to playlist");
}

static void open_group_modal(const char* title, const int* idxs, int n) {
    lv_obj_t* list = NULL;
    modal_create(title, &list);
    if (!list) return;

    if (n == 0) {
        lv_list_add_btn(list, LV_SYMBOL_FILE, " (empty)");
        return;
    }

    for (int i = 0; i < n; i++) {
        const track_t* t = media_library_track(idxs[i]);
        if (!t) continue;
        char buf[96];
        snprintf(buf, sizeof(buf), " %s", t->title);
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_AUDIO, buf);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_add_event_cb(b, group_track_click_cb, LV_EVENT_CLICKED, (void*)(intptr_t)idxs[i]);
        lv_obj_add_event_cb(b, group_track_long_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)idxs[i]);
    }
}

// =============================================================================
// FOLDERS tab
// =============================================================================
static void folder_enter(const char* path) {
    strncpy(s_dir, path, sizeof(s_dir) - 1);
    s_dir[sizeof(s_dir) - 1] = '\0';
}

static void folder_parent(void) {
    char* slash = strrchr(s_dir, '/');
    if (slash && slash != s_dir) {
        *slash = '\0';
    } else {
        strcpy(s_dir, "/");
    }
}

static void folder_item_click_cb(lv_event_t* e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_dir_count) return;

    if (s_dir_items[i].is_directory) {
        if (strcmp(s_dir_items[i].filename, "..") == 0) {
            folder_parent();
            ui_refresh_music();
        } else {
            folder_enter(s_dir_items[i].full_path);
            ui_refresh_music();
        }
        return;
    }

    int lib = media_library_find_by_path(s_dir_items[i].full_path);
    if (lib >= 0) {
        if (s_cb.play_track) s_cb.play_track(lib);
    } else {
        ui_toast("Track not indexed - rescan");
    }
}

static void folder_item_long_cb(lv_event_t* e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_dir_count) return;

    if (s_dir_items[i].is_directory) {
        if (strcmp(s_dir_items[i].filename, "..") == 0) return;
        if (s_cb.add_folder) {
            s_cb.add_folder(s_dir_items[i].full_path);
            ui_toast("Folder added to playlist");
        }
    } else {
        int lib = media_library_find_by_path(s_dir_items[i].full_path);
        if (lib >= 0 && s_cb.add_track) {
            s_cb.add_track(lib);
            ui_toast("Added to playlist");
        }
    }
}

static void refresh_folders(void) {
    if (!s_list_folders) return;

    lv_obj_clean(s_list_folders);

    // 1. Immediate level: folders + audio files
    s_dir_count = sd_card_scan_files(s_dir, s_dir_items, MAX_MEDIA_FILES, SD_FILTER_AUDIO);
    s_dir_top_count = s_dir_count;

    // 2. Recurse into every subfolder so nested tracks are listed too
    for (int i = 0; i < s_dir_top_count && s_dir_count < MAX_MEDIA_FILES; i++) {
        if (!s_dir_items[i].is_directory) continue;
        if (strcmp(s_dir_items[i].filename, "..") == 0) continue;
        s_dir_count = sd_card_scan_deep(s_dir_items[i].full_path, s_dir_items,
                                        s_dir_count, MAX_MEDIA_FILES, SD_FILTER_AUDIO, 4);
    }

    if (s_lbl_path) lv_label_set_text(s_lbl_path, s_dir);

    if (s_dir_count == 0) {
        lv_obj_t* b = lv_list_add_btn(s_list_folders, LV_SYMBOL_FILE, " No music in this folder");
        lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < s_dir_count; i++) {
        char buf[120];
        lv_obj_t* b;

        if (s_dir_items[i].is_directory) {
            snprintf(buf, sizeof(buf), " %s", s_dir_items[i].filename);
            b = lv_list_add_btn(s_list_folders, LV_SYMBOL_DIRECTORY, buf);
            lv_obj_set_style_text_color(b, lv_color_hex(C_ACCENT), LV_PART_MAIN);
        } else if (i >= s_dir_top_count) {
            // Nested track: show its path relative to the current folder
            const char* rel = s_dir_items[i].full_path;
            size_t dlen = strlen(s_dir);
            if (dlen > 0 && strncmp(rel, s_dir, dlen) == 0) {
                rel += dlen;
                if (*rel == '/') rel++;
            }
            snprintf(buf, sizeof(buf), " %s", rel);
            b = lv_list_add_btn(s_list_folders, LV_SYMBOL_AUDIO, buf);
            lv_obj_set_style_text_color(b, lv_color_hex(0xA8A8BC), LV_PART_MAIN);
        } else {
            snprintf(buf, sizeof(buf), " %s   %lu KB", s_dir_items[i].filename,
                     (unsigned long)(s_dir_items[i].size_bytes / 1024));
            b = lv_list_add_btn(s_list_folders, LV_SYMBOL_AUDIO, buf);
            lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        }
        lv_obj_add_event_cb(b, folder_item_click_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_add_event_cb(b, folder_item_long_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)i);
    }
}

// =============================================================================
// ARTISTS / ALBUMS tabs
// =============================================================================
static void artist_click_cb(lv_event_t* e) {
    const char* name = (const char*)lv_event_get_user_data(e);
    s_group_n = media_library_by_artist(name, s_group_idx, LIB_MAX_TRACKS);
    open_group_modal(name, s_group_idx, s_group_n);
}

static void artist_long_cb(lv_event_t* e) {
    const char* name = (const char*)lv_event_get_user_data(e);
    int n = media_library_by_artist(name, s_group_idx, LIB_MAX_TRACKS);
    for (int i = 0; i < n; i++) {
        if (s_cb.add_track) s_cb.add_track(s_group_idx[i]);
    }
    ui_toast("Artist added to playlist");
}

static void album_click_cb(lv_event_t* e) {
    const char* name = (const char*)lv_event_get_user_data(e);
    s_group_n = media_library_by_album(name, s_group_idx, LIB_MAX_TRACKS);
    open_group_modal(name, s_group_idx, s_group_n);
}

static void album_long_cb(lv_event_t* e) {
    const char* name = (const char*)lv_event_get_user_data(e);
    int n = media_library_by_album(name, s_group_idx, LIB_MAX_TRACKS);
    for (int i = 0; i < n; i++) {
        if (s_cb.add_track) s_cb.add_track(s_group_idx[i]);
    }
    ui_toast("Album added to playlist");
}

static void refresh_artists(void) {
    if (!s_list_artists) return;
    lv_obj_clean(s_list_artists);

    int n = media_library_artists(s_artist_names, LIB_MAX_GROUPS);
    if (n == 0) {
        lv_obj_t* b = lv_list_add_btn(s_list_artists, LV_SYMBOL_FILE, " No tracks indexed");
        lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < n; i++) {
        lv_obj_t* b = lv_list_add_btn(s_list_artists, LV_SYMBOL_AUDIO, s_artist_names[i]);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_add_event_cb(b, artist_click_cb, LV_EVENT_CLICKED, (void*)s_artist_names[i]);
        lv_obj_add_event_cb(b, artist_long_cb, LV_EVENT_LONG_PRESSED, (void*)s_artist_names[i]);
    }
}

static void refresh_albums(void) {
    if (!s_list_albums) return;
    lv_obj_clean(s_list_albums);

    int n = media_library_albums(s_album_names, LIB_MAX_GROUPS);
    if (n == 0) {
        lv_obj_t* b = lv_list_add_btn(s_list_albums, LV_SYMBOL_FILE, " No albums indexed");
        lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < n; i++) {
        lv_obj_t* b = lv_list_add_btn(s_list_albums, LV_SYMBOL_DIRECTORY, s_album_names[i]);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_add_event_cb(b, album_click_cb, LV_EVENT_CLICKED, (void*)s_album_names[i]);
        lv_obj_add_event_cb(b, album_long_cb, LV_EVENT_LONG_PRESSED, (void*)s_album_names[i]);
    }
}

// =============================================================================
// PLAYLIST tab
// =============================================================================
static void playlist_click_cb(lv_event_t* e) {
    int pos = (int)(intptr_t)lv_event_get_user_data(e);
    int lib = playlist_at(pos);
    if (lib >= 0 && s_cb.play_track) s_cb.play_track(lib);
}

static void playlist_long_cb(lv_event_t* e) {
    int pos = (int)(intptr_t)lv_event_get_user_data(e);
    if (playlist_remove_at(pos)) {
        ui_toast("Removed from playlist");
        ui_refresh_music();
    }
}

static void playlist_clear_cb(lv_event_t* e) {
    (void)e;
    playlist_clear();
    ui_toast("Playlist cleared");
    ui_refresh_music();
}

static void refresh_playlist(void) {
    if (!s_list_playlist) return;
    lv_obj_clean(s_list_playlist);

    int n = playlist_count();
    if (n == 0) {
        lv_obj_t* b = lv_list_add_btn(s_list_playlist, LV_SYMBOL_LIST,
                                      " Playlist empty - long press a song or folder");
        lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < n; i++) {
        const track_t* t = media_library_track(playlist_at(i));
        if (!t) continue;
        char buf[96];
        snprintf(buf, sizeof(buf), " %d. %s", i + 1, t->title);
        lv_obj_t* b = lv_list_add_btn(s_list_playlist, LV_SYMBOL_AUDIO, buf);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_add_event_cb(b, playlist_click_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_add_event_cb(b, playlist_long_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)i);
    }
}

// =============================================================================
// IMAGES
// =============================================================================
static void viewer_close_cb(lv_event_t* e) {
    (void)e;
    if (s_viewer) {
        lv_obj_del(s_viewer);
        s_viewer = NULL;
    }
    lv_obj_invalidate(lv_scr_act());
}

static void image_click_cb(lv_event_t* e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_img_count) return;

    modal_close();

    // Full screen viewer
    if (s_viewer) viewer_close_cb(NULL);

    s_viewer = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_viewer, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_viewer, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_viewer, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_viewer, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_viewer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_viewer, viewer_close_cb, LV_EVENT_CLICKED, NULL);

    lv_refr_now(NULL);

    bool ok = false;
    const char* p = s_img_items[i].full_path;
    const char* dot = strrchr(s_img_items[i].filename, '.');

    if (dot && (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0)) {
        ok = get_display().drawJpgFile(SD_MMC, p, 0, 0, 480, 320, 0, 0, 1.0f);
    } else if (dot && strcasecmp(dot, ".png") == 0) {
        ok = get_display().drawPngFile(SD_MMC, p, 0, 0, 480, 320, 0, 0, 1.0f);
    } else if (dot && strcasecmp(dot, ".bmp") == 0) {
        ok = get_display().drawBmpFile(SD_MMC, p, 0, 0, 480, 320, 0, 0, 1.0f);
    }

    if (!ok) {
        lv_obj_t* l = lv_label_create(s_viewer);
        lv_label_set_text(l, "Cannot render this image\n(format not supported)");
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_text_color(l, lv_color_hex(C_WARN), LV_PART_MAIN);
        lv_obj_center(l);
    } else {
        lv_obj_t* hint = lv_label_create(s_viewer);
        lv_label_set_text(hint, LV_SYMBOL_CLOSE);
        lv_obj_set_style_text_color(hint, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
        lv_obj_align(hint, LV_ALIGN_TOP_RIGHT, -8, 8);
        lv_obj_set_style_bg_color(hint, lv_color_hex(0x000000), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(hint, LV_OPA_40, LV_PART_MAIN);
        lv_obj_set_style_pad_all(hint, 4, LV_PART_MAIN);
    }
}

// =============================================================================
// Settings + transport callbacks
// =============================================================================
static void back_to_home_cb(lv_event_t* e) {
    (void)e;
    modal_close();
    set_screen(UI_MODE_HOME);
}

static void home_music_cb(lv_event_t* e) {
    (void)e;
    set_screen(UI_MODE_MUSIC);
    ui_refresh_music();
}

static void home_images_cb(lv_event_t* e) {
    (void)e;
    set_screen(UI_MODE_IMAGES);
}

static void home_settings_cb(lv_event_t* e) {
    (void)e;
    set_screen(UI_MODE_SETTINGS);
    if (s_lbl_card) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%llu MB used of %llu MB",
                 (unsigned long long)sd_card_get_used_mb(),
                 (unsigned long long)sd_card_get_total_mb());
        lv_label_set_text(s_lbl_card, buf);
    }
}

static void transport_cb(lv_event_t* e) {
    int action = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_cb.transport) s_cb.transport(action);
}

static void volume_slider_cb(lv_event_t* e) {
    lv_obj_t* s = lv_event_get_target(e);
    uint8_t v = (uint8_t)lv_slider_get_value(s);
    if (s_cb.volume) s_cb.volume(v);
}

static void bright_slider_cb(lv_event_t* e) {
    lv_obj_t* s = lv_event_get_target(e);
    uint8_t v = (uint8_t)lv_slider_get_value(s);
    if (s_cb.brightness) s_cb.brightness(v);
}

static void rescan_cb(lv_event_t* e) {
    (void)e;
    if (s_cb.rescan) s_cb.rescan();
    ui_toast("Rescanned SD card");
    ui_refresh_music();
}

static void bt_switch_cb(lv_event_t* e) {
    lv_obj_t* sw = lv_event_get_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);

    if (on) ui_toast("Starting Bluetooth..."); else ui_toast("Bluetooth off");

    if (s_cb.bt_set_enabled) s_cb.bt_set_enabled(on);
    ui_refresh_bt();
}

static void playlist_btn_cb(lv_event_t* e) {
    (void)e;
    lv_obj_t* list = NULL;
    modal_create("Current Playlist", &list);
    if (!list) return;

    int n = playlist_count();
    if (n == 0) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_LIST, " Playlist empty");
        lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), LV_PART_MAIN);
        return;
    }
    for (int i = 0; i < n; i++) {
        const track_t* t = media_library_track(playlist_at(i));
        if (!t) continue;
        char buf[96];
        snprintf(buf, sizeof(buf), " %d. %s", i + 1, t->title);
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_AUDIO, buf);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_add_event_cb(b, playlist_click_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_add_event_cb(b, playlist_long_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)i);
    }
}

// =============================================================================
// Screen builders
// =============================================================================
static void build_home(void) {
    s_home = mk_screen(lv_scr_act());

    lv_obj_t* title = lv_label_create(s_home);
    lv_label_set_text(title, "ESP32-S3  Media Player");
    lv_obj_set_style_text_color(title, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 14);

    const char* names[3] = { "Music", "Images", "Settings" };
    const char* syms[3]  = { LV_SYMBOL_AUDIO, LV_SYMBOL_IMAGE, LV_SYMBOL_SETTINGS };
    lv_event_cb_t cbs[3] = { home_music_cb, home_images_cb, home_settings_cb };

    for (int i = 0; i < 3; i++) {
        lv_obj_t* b = lv_btn_create(s_home);
        lv_obj_set_size(b, 300, 62);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 56 + i * 74);
        lv_obj_set_style_radius(b, 14, LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_BAR), LV_PART_MAIN);
        lv_obj_set_style_border_color(b, lv_color_hex(C_ACCENT), LV_PART_MAIN);
        lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
        lv_obj_add_event_cb(b, cbs[i], LV_EVENT_CLICKED, NULL);

        lv_obj_t* l = lv_label_create(b);
        lv_label_set_text_fmt(l, "%s  %s", syms[i], names[i]);
        lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, LV_PART_MAIN);
        lv_obj_center(l);
    }
}

static void build_music(void) {
    s_music = mk_screen(lv_scr_act());

    // ---- Top bar ----
    lv_obj_t* top = mk_bar(s_music, 36, C_BAR);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t* back = mk_icon_btn(top, LV_SYMBOL_LEFT, 26, back_to_home_cb, NULL);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* tt = lv_label_create(top);
    lv_label_set_text(tt, LV_SYMBOL_AUDIO " Music");
    lv_obj_set_style_text_color(tt, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    lv_obj_align(tt, LV_ALIGN_LEFT_MID, 34, 0);

    s_lbl_toast = lv_label_create(top);
    lv_label_set_text(s_lbl_toast, "");
    lv_obj_set_style_text_color(s_lbl_toast, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_toast, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_toast, LV_ALIGN_RIGHT_MID, -4, 0);

    // ---- Tabs ----
    s_tabview = lv_tabview_create(s_music, LV_DIR_TOP, 30);
    lv_obj_set_size(s_tabview, LV_PCT(100), 320 - 36 - 64);
    lv_obj_align(s_tabview, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_set_style_bg_color(s_tabview, lv_color_hex(C_BG), LV_PART_MAIN);

    lv_obj_t* page;

    page = lv_tabview_add_tab(s_tabview, "Folders");
    s_lbl_path = lv_label_create(page);
    lv_label_set_text(s_lbl_path, "/");
    lv_obj_set_style_text_color(s_lbl_path, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_path, &lv_font_montserrat_12, LV_PART_MAIN);
    s_list_folders = lv_list_create(page);
    lv_obj_set_size(s_list_folders, LV_PCT(100), LV_PCT(88));
    lv_obj_align(s_list_folders, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_list_folders, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list_folders, 0, LV_PART_MAIN);

    page = lv_tabview_add_tab(s_tabview, "Artists");
    s_list_artists = lv_list_create(page);
    lv_obj_set_size(s_list_artists, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_list_artists, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list_artists, 0, LV_PART_MAIN);

    page = lv_tabview_add_tab(s_tabview, "Albums");
    s_list_albums = lv_list_create(page);
    lv_obj_set_size(s_list_albums, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_list_albums, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list_albums, 0, LV_PART_MAIN);

    page = lv_tabview_add_tab(s_tabview, "Playlist");
    lv_obj_t* clr = lv_btn_create(page);
    lv_obj_set_size(clr, 92, 26);
    lv_obj_align(clr, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_radius(clr, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_color(clr, lv_color_hex(0x662233), LV_PART_MAIN);
    lv_obj_add_event_cb(clr, playlist_clear_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* cl = lv_label_create(clr);
    lv_label_set_text(cl, LV_SYMBOL_TRASH " Clear");
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_center(cl);

    s_list_playlist = lv_list_create(page);
    lv_obj_set_size(s_list_playlist, LV_PCT(100), LV_PCT(84));
    lv_obj_align(s_list_playlist, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_list_playlist, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list_playlist, 0, LV_PART_MAIN);

    // ---- Fixed mini player bar ----
    lv_obj_t* mini = mk_bar(s_music, 64, C_BAR);
    lv_obj_align(mini, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_border_side(mini, LV_BORDER_SIDE_TOP, LV_PART_MAIN);
    lv_obj_set_style_border_color(mini, lv_color_hex(0x30303C), LV_PART_MAIN);
    lv_obj_set_style_border_width(mini, 1, LV_PART_MAIN);

    lv_obj_t* prev = mk_icon_btn(mini, LV_SYMBOL_PREV, 34, transport_cb, (void*)(intptr_t)UI_ACTION_PREV);
    lv_obj_align(prev, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* play = mk_icon_btn(mini, "", 44, transport_cb, (void*)(intptr_t)UI_ACTION_PLAY_PAUSE);
    lv_obj_align(play, LV_ALIGN_LEFT_MID, 38, 0);
    lv_obj_set_style_bg_color(play, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    s_lbl_play_icon = lv_label_create(play);
    lv_label_set_text(s_lbl_play_icon, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(s_lbl_play_icon, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_center(s_lbl_play_icon);

    lv_obj_t* next = mk_icon_btn(mini, LV_SYMBOL_NEXT, 34, transport_cb, (void*)(intptr_t)UI_ACTION_NEXT);
    lv_obj_align(next, LV_ALIGN_LEFT_MID, 86, 0);

    s_mini_title = lv_label_create(mini);
    lv_label_set_text(s_mini_title, "Nothing playing");
    lv_label_set_long_mode(s_mini_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_mini_title, 150);
    lv_obj_set_style_text_color(s_mini_title, lv_color_hex(C_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_mini_title, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_mini_title, LV_ALIGN_LEFT_MID, 126, -9);

    s_mini_sub = lv_label_create(mini);
    lv_label_set_text(s_mini_sub, "");
    lv_obj_set_style_text_color(s_mini_sub, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_mini_sub, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_mini_sub, LV_ALIGN_LEFT_MID, 126, 9);

    s_slider_vol = lv_slider_create(mini);
    lv_obj_set_size(s_slider_vol, 74, 8);
    lv_obj_align(s_slider_vol, LV_ALIGN_LEFT_MID, 284, 0);
    lv_slider_set_range(s_slider_vol, 0, 100);
    lv_slider_set_value(s_slider_vol, mp3_player_get_volume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_slider_vol, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_add_event_cb(s_slider_vol, volume_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t* vicon = lv_label_create(mini);
    lv_label_set_text(vicon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_color(vicon, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_align(vicon, LV_ALIGN_LEFT_MID, 262, 0);

    lv_obj_t* pl = mk_icon_btn(mini, LV_SYMBOL_LIST, 38, playlist_btn_cb, NULL);
    lv_obj_align(pl, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(pl, lv_color_hex(0x2C3A44), LV_PART_MAIN);
}

static void build_images(void) {
    s_images = mk_screen(lv_scr_act());

    lv_obj_t* top = mk_bar(s_images, 36, C_BAR);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t* back = mk_icon_btn(top, LV_SYMBOL_LEFT, 26, back_to_home_cb, NULL);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* tt = lv_label_create(top);
    lv_label_set_text(tt, LV_SYMBOL_IMAGE " Images");
    lv_obj_set_style_text_color(tt, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    lv_obj_align(tt, LV_ALIGN_LEFT_MID, 34, 0);

    lv_obj_t* list = lv_list_create(s_images);
    lv_obj_set_size(list, LV_PCT(100), LV_PCT(84));
    lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);

    // Recursive scan: photos anywhere under /Images
    s_img_count = sd_card_scan_deep(sd_images_root(), s_img_items, 0,
                                    MAX_MEDIA_FILES, SD_FILTER_IMAGE, 4);
    if (s_img_count == 0) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_FILE, " No images in /Images (.jpg / .png / .bmp)");
        lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < s_img_count; i++) {
        char buf[120];
        const char* rel = s_img_items[i].full_path;
        const char* root = sd_images_root();
        size_t rlen = strlen(root);
        if (rlen > 1 && strncmp(rel, root, rlen) == 0) {
            rel += rlen;
            if (*rel == '/') rel++;
        } else if (*rel == '/') {
            rel++;
        }
        snprintf(buf, sizeof(buf), " %s   %lu KB", rel,
                 (unsigned long)(s_img_items[i].size_bytes / 1024));
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_IMAGE, buf);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_PART_MAIN);
        lv_obj_add_event_cb(b, image_click_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }
}

static void build_settings(void) {
    s_settings = mk_screen(lv_scr_act());

    lv_obj_t* top = mk_bar(s_settings, 36, C_BAR);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t* back = mk_icon_btn(top, LV_SYMBOL_LEFT, 26, back_to_home_cb, NULL);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* tt = lv_label_create(top);
    lv_label_set_text(tt, LV_SYMBOL_SETTINGS " Settings");
    lv_obj_set_style_text_color(tt, lv_color_hex(C_ACCENT), LV_PART_MAIN);
    lv_obj_align(tt, LV_ALIGN_LEFT_MID, 34, 0);

    // Volume
    lv_obj_t* lv1 = lv_label_create(s_settings);
    lv_label_set_text(lv1, LV_SYMBOL_VOLUME_MAX "  Volume");
    lv_obj_set_style_text_color(lv1, lv_color_hex(C_TEXT), LV_PART_MAIN);
    lv_obj_align(lv1, LV_ALIGN_TOP_LEFT, 16, 56);

    lv_obj_t* vs = lv_slider_create(s_settings);
    lv_obj_set_size(vs, 300, 12);
    lv_obj_align(vs, LV_ALIGN_TOP_LEFT, 150, 56);
    lv_slider_set_range(vs, 0, 100);
    lv_slider_set_value(vs, mp3_player_get_volume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vs, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_add_event_cb(vs, volume_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    // Brightness
    lv_obj_t* lv2 = lv_label_create(s_settings);
    lv_label_set_text(lv2, "Brightness");
    lv_obj_set_style_text_color(lv2, lv_color_hex(C_TEXT), LV_PART_MAIN);
    lv_obj_align(lv2, LV_ALIGN_TOP_LEFT, 16, 90);

    s_slider_bright = lv_slider_create(s_settings);
    lv_obj_set_size(s_slider_bright, 300, 12);
    lv_obj_align(s_slider_bright, LV_ALIGN_TOP_LEFT, 150, 90);
    lv_slider_set_range(s_slider_bright, 10, 100);
    lv_slider_set_value(s_slider_bright, 80, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_slider_bright, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_add_event_cb(s_slider_bright, bright_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    // Bluetooth (BLE remote pairing)
    lv_obj_t* lvbt = lv_label_create(s_settings);
    lv_label_set_text(lvbt, LV_SYMBOL_BLUETOOTH "  Bluetooth");
    lv_obj_set_style_text_color(lvbt, lv_color_hex(C_TEXT), LV_PART_MAIN);
    lv_obj_align(lvbt, LV_ALIGN_TOP_LEFT, 16, 124);

    s_sw_bt = lv_switch_create(s_settings);
    lv_obj_set_size(s_sw_bt, 52, 26);
    lv_obj_align(s_sw_bt, LV_ALIGN_TOP_LEFT, 150, 120);
    lv_obj_set_style_bg_color(s_sw_bt, lv_color_hex(C_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(s_sw_bt, bt_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    s_lbl_bt = lv_label_create(s_settings);
    lv_label_set_text(s_lbl_bt, "Off");
    lv_obj_set_style_text_color(s_lbl_bt, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_bt, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_bt, LV_ALIGN_TOP_LEFT, 214, 126);

    // Card info
    lv_obj_t* lv3 = lv_label_create(s_settings);
    lv_label_set_text(lv3, LV_SYMBOL_SD_CARD "  Card");
    lv_obj_set_style_text_color(lv3, lv_color_hex(C_TEXT), LV_PART_MAIN);
    lv_obj_align(lv3, LV_ALIGN_TOP_LEFT, 16, 158);

    s_lbl_card = lv_label_create(s_settings);
    char buf[64];
    snprintf(buf, sizeof(buf), "%llu MB used of %llu MB",
             (unsigned long long)sd_card_get_used_mb(),
             (unsigned long long)sd_card_get_total_mb());
    lv_label_set_text(s_lbl_card, buf);
    lv_obj_set_style_text_color(s_lbl_card, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_align(s_lbl_card, LV_ALIGN_TOP_LEFT, 150, 158);

    // Rescan
    lv_obj_t* rs = lv_btn_create(s_settings);
    lv_obj_set_size(rs, 160, 38);
    lv_obj_align(rs, LV_ALIGN_TOP_LEFT, 16, 190);
    lv_obj_set_style_radius(rs, 10, LV_PART_MAIN);
    lv_obj_set_style_bg_color(rs, lv_color_hex(C_BAR2), LV_PART_MAIN);
    lv_obj_add_event_cb(rs, rescan_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* rl = lv_label_create(rs);
    lv_label_set_text(rl, LV_SYMBOL_REFRESH "  Rescan card");
    lv_obj_center(rl);

    // About
    lv_obj_t* about = lv_label_create(s_settings);
    lv_label_set_text(about, "ESP32-S3 media player · ES3C40P\nMP3/WAV/FLAC audio · JPEG/BMP/PNG images · BLE remote");
    lv_obj_set_style_text_color(about, lv_color_hex(C_DIM), LV_PART_MAIN);
    lv_obj_set_style_text_font(about, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(about, LV_ALIGN_BOTTOM_LEFT, 16, -10);
}

// =============================================================================
// Public API
// =============================================================================
void ui_init(void) {
    lv_obj_t* scr = lv_scr_act();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), LV_PART_MAIN);

    build_home();
    build_music();
    build_images();
    build_settings();

    // Folder browser starts at /Music (falls back to card root)
    strncpy(s_dir, sd_music_root(), sizeof(s_dir) - 1);
    s_dir[sizeof(s_dir) - 1] = '\0';

    set_screen(UI_MODE_HOME);
}

void ui_set_callbacks(const ui_callbacks_t* cb) {
    if (cb) s_cb = *cb;
}

void ui_show_mode(ui_mode_t mode) {
    set_screen(mode);
}

void ui_refresh_music(void) {
    refresh_folders();
    refresh_artists();
    refresh_albums();
    refresh_playlist();
}

void ui_set_now_playing(const char* title, const char* artist, bool playing, bool paused) {
    if (artist) {
        strncpy(s_cur_artist, artist, sizeof(s_cur_artist) - 1);
        s_cur_artist[sizeof(s_cur_artist) - 1] = '\0';
    }

    if (s_mini_title) {
        lv_label_set_text(s_mini_title, (title && title[0]) ? title : "Nothing playing");
    }
    if (s_mini_sub) {
        char buf[96];
        if (s_cur_artist[0]) snprintf(buf, sizeof(buf), "%s%s", s_cur_artist, paused ? "  ·  paused" : "");
        else snprintf(buf, sizeof(buf), "%s", paused ? "paused" : "");
        lv_label_set_text(s_mini_sub, buf);
    }
    if (s_lbl_play_icon) {
        lv_label_set_text(s_lbl_play_icon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
}

void ui_update_progress(void) {
    if (!s_mini_sub) return;

    uint32_t pos = mp3_player_position_sec();
    uint32_t dur = mp3_player_duration_sec();
    if (dur == 0) return;

    char stamp_tail[24];
    snprintf(stamp_tail, sizeof(stamp_tail), "%lu:%02lu / %lu:%02lu",
             (unsigned long)(pos / 60), (unsigned long)(pos % 60),
             (unsigned long)(dur / 60), (unsigned long)(dur % 60));

    char buf[96];
    if (s_cur_artist[0]) {
        snprintf(buf, sizeof(buf), "%s  ·  %s", s_cur_artist, stamp_tail);
    } else {
        snprintf(buf, sizeof(buf), "%s", stamp_tail);
    }
    lv_label_set_text(s_mini_sub, buf);
}

void ui_toast(const char* msg) {
    if (s_lbl_toast && msg) {
        lv_label_set_text(s_lbl_toast, msg);
    }
}

void ui_sync_volume(uint8_t pct) {
    if (s_slider_vol) lv_slider_set_value(s_slider_vol, pct, LV_ANIM_OFF);
}

void ui_refresh_bt(void) {
    if (!s_lbl_bt) return;

    const char* st = s_cb.bt_status ? s_cb.bt_status() : "Off";
    const char* cur = lv_label_get_text(s_lbl_bt);
    if (!cur || strcmp(cur, st) != 0) {
        lv_label_set_text(s_lbl_bt, st);
    }

    if (s_sw_bt) {
        bool on = (strcmp(st, "Off") != 0);
        bool checked = lv_obj_has_state(s_sw_bt, LV_STATE_CHECKED);
        if (on && !checked) lv_obj_add_state(s_sw_bt, LV_STATE_CHECKED);
        else if (!on && checked) lv_obj_clear_state(s_sw_bt, LV_STATE_CHECKED);
    }
}

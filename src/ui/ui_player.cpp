#include "ui/ui_player.h"
#include "sd_card_manager.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t* s_lbl_title = NULL;
static lv_obj_t* s_lbl_status = NULL;
static lv_obj_t* s_video_viewport = NULL;
static lv_obj_t* s_btn_play = NULL;
static lv_obj_t* s_lbl_play_icon = NULL;
static lv_obj_t* s_slider_progress = NULL;
static lv_obj_t* s_lbl_time = NULL;
static lv_obj_t* s_slider_volume = NULL;
static lv_obj_t* s_file_browser_modal = NULL;
static lv_obj_t* s_file_list = NULL;   // inline list inside the main viewport

// Static (BSS) storage for the file list — deliberately NOT on the stack, because
// the LVGL/loop task stack is only ~8 KB and MAX_MEDIA_FILES entries are ~5 KB.
static media_file_item_t s_files[MAX_MEDIA_FILES];
static int s_file_count = 0;

static bool s_is_playing = false;
static uint32_t s_total_duration = 0;

static ui_play_pause_cb_t s_play_pause_cb = NULL;
static ui_seek_cb_t s_seek_cb = NULL;
static ui_volume_cb_t s_volume_cb = NULL;
static ui_file_open_cb_t s_file_open_cb = NULL;
static ui_file_select_cb_t s_file_select_cb = NULL;

static void btn_play_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        s_is_playing = !s_is_playing;
        ui_set_playback_state(s_is_playing);
        if (s_play_pause_cb) {
            s_play_pause_cb(s_is_playing);
        }
    }
}

static void slider_progress_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED || code == LV_EVENT_RELEASED) {
        int32_t val = lv_slider_get_value(s_slider_progress);
        if (code == LV_EVENT_RELEASED && s_seek_cb && s_total_duration > 0) {
            uint32_t seek_sec = (val * s_total_duration) / 1000;
            s_seek_cb(seek_sec);
        }
    }
}

static void slider_volume_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        int32_t val = lv_slider_get_value(s_slider_volume);
        if (s_volume_cb) {
            s_volume_cb((uint8_t)val);
        }
    }
}

static void btn_files_event_cb(lv_event_t* e) {
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        if (s_file_open_cb) {
            s_file_open_cb();
        }
        ui_open_file_browser();
    }
}

static void modal_close_event_cb(lv_event_t* e) {
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_close_file_browser();
    }
}

static void file_item_clicked_cb(lv_event_t* e) {
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        // user_data carries (index + 1); 0/NULL means "not selectable"
        int idx = (int)(intptr_t)lv_event_get_user_data(e) - 1;
        if (idx >= 0 && idx < s_file_count && !s_files[idx].is_directory && s_file_select_cb) {
            s_file_select_cb(s_files[idx].full_path, s_files[idx].filename);
        }
        ui_close_file_browser();
    }
}

void ui_close_file_browser(void) {
    if (s_file_browser_modal) {
        lv_obj_del(s_file_browser_modal);
        s_file_browser_modal = NULL;
    }
}

void ui_open_file_browser(void) {
    if (s_file_browser_modal) {
        ui_close_file_browser();
        return;
    }

    lv_obj_t* scr = lv_scr_act();

    // Modal background overlay
    s_file_browser_modal = lv_obj_create(scr);
    lv_obj_set_size(s_file_browser_modal, LV_PCT(88), LV_PCT(84));
    lv_obj_center(s_file_browser_modal);
    lv_obj_set_style_bg_color(s_file_browser_modal, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_file_browser_modal, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_file_browser_modal, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_file_browser_modal, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_file_browser_modal, 8, LV_PART_MAIN);

    // Modal Header
    lv_obj_t* header = lv_obj_create(s_file_browser_modal);
    lv_obj_set_size(header, LV_PCT(100), 34);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(0x252525), LV_PART_MAIN);
    lv_obj_set_style_pad_all(header, 4, LV_PART_MAIN);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* lbl_title = lv_label_create(header);
    lv_label_set_text(lbl_title, LV_SYMBOL_SD_CARD " MicroSD Media Files");
    lv_obj_set_style_text_color(lbl_title, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_align(lbl_title, LV_ALIGN_LEFT_MID, 6, 0);

    lv_obj_t* btn_close = lv_btn_create(header);
    lv_obj_set_size(btn_close, 26, 26);
    lv_obj_align(btn_close, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(btn_close, lv_color_hex(0xEE3333), LV_PART_MAIN);
    lv_obj_set_style_radius(btn_close, 13, LV_PART_MAIN);
    lv_obj_add_event_cb(btn_close, modal_close_event_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* lbl_close = lv_label_create(btn_close);
    lv_label_set_text(lbl_close, LV_SYMBOL_CLOSE);
    lv_obj_center(lbl_close);

    // File List Container
    lv_obj_t* list = lv_list_create(s_file_browser_modal);
    lv_obj_set_size(list, LV_PCT(100), LV_PCT(80));
    lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x161616), LV_PART_MAIN);
    lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);

    if (!sd_card_is_mounted()) {
        // Retry once — the card may have been inserted after boot
        sd_card_init();
    }

    if (!sd_card_is_mounted()) {
        lv_obj_t* btn = lv_list_add_btn(list, LV_SYMBOL_WARNING, " MicroSD card not mounted");
        lv_obj_set_style_text_color(btn, lv_color_hex(0xFFAA00), LV_PART_MAIN);
        return;
    }

    // Scan card root (mount-relative path "/") — FS prepends the "/sdcard" mount point
    s_file_count = sd_card_scan_media_files("/", s_files, MAX_MEDIA_FILES);

    if (s_file_count == 0) {
        lv_obj_t* btn = lv_list_add_btn(list, LV_SYMBOL_FILE, " No .mjpeg / .avi / .jpg files found");
        lv_obj_set_style_text_color(btn, lv_color_hex(0x888888), LV_PART_MAIN);

        char info[64];
        snprintf(info, sizeof(info), " Card: %llu MB used / %llu MB",
                 (unsigned long long)sd_card_get_used_mb(),
                 (unsigned long long)sd_card_get_total_mb());
        lv_obj_t* b2 = lv_list_add_btn(list, LV_SYMBOL_SD_CARD, info);
        lv_obj_set_style_text_color(b2, lv_color_hex(0x666666), LV_PART_MAIN);
    } else {
        for (int i = 0; i < s_file_count; i++) {
            char desc[128];
            lv_obj_t* btn;

            if (s_files[i].is_directory) {
                snprintf(desc, sizeof(desc), " %s  (folder)", s_files[i].filename);
                btn = lv_list_add_btn(list, LV_SYMBOL_DIRECTORY, desc);
                lv_obj_set_style_text_color(btn, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
            } else {
                snprintf(desc, sizeof(desc), " %s  (%lu KB)",
                         s_files[i].filename,
                         (unsigned long)(s_files[i].size_bytes / 1024));
                btn = lv_list_add_btn(list, LV_SYMBOL_VIDEO, desc);
                // Index+1 as user data (NULL/0 is reserved for "no user data")
                lv_obj_add_event_cb(btn, file_item_clicked_cb, LV_EVENT_CLICKED,
                                    (void*)(intptr_t)(i + 1));
            }
        }
    }
}

void ui_set_file_select_callback(ui_file_select_cb_t select_cb) {
    s_file_select_cb = select_cb;
}

// Fill an lv_list with the scanned media entries (shared helper)
static void populate_list(lv_obj_t* list) {
    if (!list) return;

    lv_obj_clean(list);

    if (!sd_card_is_mounted()) {
        sd_card_init();   // retry in case the card was inserted after boot
    }

    if (!sd_card_is_mounted()) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_WARNING, " Insert a MicroSD card");
        lv_obj_set_style_text_color(b, lv_color_hex(0xFFAA00), LV_PART_MAIN);
        lv_obj_t* b2 = lv_list_add_btn(list, LV_SYMBOL_FILE, " No card detected");
        lv_obj_set_style_text_color(b2, lv_color_hex(0x777777), LV_PART_MAIN);
        return;
    }

    s_file_count = sd_card_scan_media_files("/", s_files, MAX_MEDIA_FILES);

    if (s_file_count == 0) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_FILE, " No videos on card");
        lv_obj_set_style_text_color(b, lv_color_hex(0xAAAAAA), LV_PART_MAIN);

        lv_obj_t* b2 = lv_list_add_btn(list, LV_SYMBOL_LIST, " Supported: .mjpeg / .mjpg / .avi / .jpg");
        lv_obj_set_style_text_color(b2, lv_color_hex(0x777777), LV_PART_MAIN);
        lv_obj_set_style_text_font(b2, &lv_font_montserrat_12, LV_PART_MAIN);

        char info[64];
        snprintf(info, sizeof(info), " Card: %llu / %llu MB used",
                 (unsigned long long)sd_card_get_used_mb(),
                 (unsigned long long)sd_card_get_total_mb());
        lv_obj_t* b3 = lv_list_add_btn(list, LV_SYMBOL_SD_CARD, info);
        lv_obj_set_style_text_color(b3, lv_color_hex(0x666666), LV_PART_MAIN);
        lv_obj_set_style_text_font(b3, &lv_font_montserrat_12, LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < s_file_count; i++) {
        char desc[128];
        lv_obj_t* btn;

        if (s_files[i].is_directory) {
            snprintf(desc, sizeof(desc), " %s  (folder)", s_files[i].filename);
            btn = lv_list_add_btn(list, LV_SYMBOL_DIRECTORY, desc);
            lv_obj_set_style_text_color(btn, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
        } else {
            snprintf(desc, sizeof(desc), " %s  (%lu KB)",
                     s_files[i].filename,
                     (unsigned long)(s_files[i].size_bytes / 1024));
            btn = lv_list_add_btn(list, LV_SYMBOL_VIDEO, desc);
            lv_obj_set_style_text_color(btn, lv_color_hex(0xE0E0E0), LV_PART_MAIN);
            lv_obj_add_event_cb(btn, file_item_clicked_cb, LV_EVENT_CLICKED,
                                (void*)(intptr_t)(i + 1));
        }
    }
}

// Re-scan the card and rebuild the inline list inside the main viewport
void ui_refresh_file_list(void) {
    populate_list(s_file_list);
}

// Show the inline file list (idle) or hide it so decoded video frames stay visible
void ui_show_file_list(bool visible) {
    if (!s_file_list) return;
    if (visible) {
        lv_obj_clear_flag(s_file_list, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_file_list, LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_init(void) {
    lv_obj_t* scr = lv_scr_act();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x121212), LV_PART_MAIN);

    // ==========================================
    // 1. TOP HEADER BAR
    // ==========================================
    lv_obj_t* header = lv_obj_create(scr);
    lv_obj_set_size(header, LV_PCT(100), 38);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(0x1E1E1E), LV_PART_MAIN);
    lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_border_color(header, lv_color_hex(0x2D2D2D), LV_PART_MAIN);
    lv_obj_set_style_border_width(header, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(header, 6, LV_PART_MAIN);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_title = lv_label_create(header);
    lv_label_set_text(s_lbl_title, LV_SYMBOL_VIDEO " ESP32-S3 Video Player");
    lv_obj_set_style_text_color(s_lbl_title, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_title, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_lbl_title, LV_ALIGN_LEFT_MID, 6, 0);

    s_lbl_status = lv_label_create(header);
    lv_label_set_text(s_lbl_status, LV_SYMBOL_SD_CARD " Ready");
    lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x888888), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_status, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_status, LV_ALIGN_RIGHT_MID, -6, 0);

    // ==========================================
    // 2. CENTER VIDEO VIEWPORT
    // ==========================================
    s_video_viewport = lv_obj_create(scr);
    lv_obj_set_size(s_video_viewport, LV_PCT(96), LV_PCT(62));
    lv_obj_align(s_video_viewport, LV_ALIGN_CENTER, 0, -12);
    lv_obj_set_style_bg_color(s_video_viewport, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_video_viewport, lv_color_hex(0x2A2A2A), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_video_viewport, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_video_viewport, 10, LV_PART_MAIN);
    lv_obj_clear_flag(s_video_viewport, LV_OBJ_FLAG_SCROLLABLE);

    // Inline media browser living inside the viewport (replaces the old placeholder)
    s_file_list = lv_list_create(s_video_viewport);
    lv_obj_set_size(s_file_list, LV_PCT(100), LV_PCT(100));
    lv_obj_center(s_file_list);
    lv_obj_set_style_bg_color(s_file_list, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_file_list, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_file_list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_file_list, 2, LV_PART_MAIN);

    // ==========================================
    // 3. BOTTOM CONTROL DOCK
    // ==========================================
    lv_obj_t* footer = lv_obj_create(scr);
    lv_obj_set_size(footer, LV_PCT(100), 80);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(footer, lv_color_hex(0x181818), LV_PART_MAIN);
    lv_obj_set_style_border_side(footer, LV_BORDER_SIDE_TOP, LV_PART_MAIN);
    lv_obj_set_style_border_color(footer, lv_color_hex(0x2D2D2D), LV_PART_MAIN);
    lv_obj_set_style_border_width(footer, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(footer, 6, LV_PART_MAIN);
    lv_obj_clear_flag(footer, LV_OBJ_FLAG_SCROLLABLE);

    // Progress bar / scrubber
    s_slider_progress = lv_slider_create(footer);
    lv_obj_set_size(s_slider_progress, LV_PCT(70), 10);
    lv_obj_align(s_slider_progress, LV_ALIGN_TOP_LEFT, 10, 6);
    lv_slider_set_range(s_slider_progress, 0, 1000);
    lv_obj_set_style_bg_color(s_slider_progress, lv_color_hex(0x00E5FF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider_progress, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider_progress, slider_progress_event_cb, LV_EVENT_ALL, NULL);

    s_lbl_time = lv_label_create(footer);
    lv_label_set_text(s_lbl_time, "00:00 / 00:00");
    lv_obj_set_style_text_color(s_lbl_time, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_time, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align_to(s_lbl_time, s_slider_progress, LV_ALIGN_OUT_RIGHT_MID, 12, 0);

    // Play / Pause Button
    s_btn_play = lv_btn_create(footer);
    lv_obj_set_size(s_btn_play, 44, 40);
    lv_obj_align(s_btn_play, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(s_btn_play, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_radius(s_btn_play, 20, LV_PART_MAIN);
    lv_obj_add_event_cb(s_btn_play, btn_play_event_cb, LV_EVENT_CLICKED, NULL);

    s_lbl_play_icon = lv_label_create(s_btn_play);
    lv_label_set_text(s_lbl_play_icon, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(s_lbl_play_icon, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_center(s_lbl_play_icon);

    // Files Button (SD Card Browser)
    lv_obj_t* btn_files = lv_btn_create(footer);
    lv_obj_set_size(btn_files, 40, 40);
    lv_obj_align_to(btn_files, s_btn_play, LV_ALIGN_OUT_LEFT_MID, -24, 0);
    lv_obj_set_style_bg_color(btn_files, lv_color_hex(0x2A2A2A), LV_PART_MAIN);
    lv_obj_set_style_radius(btn_files, 20, LV_PART_MAIN);
    lv_obj_add_event_cb(btn_files, btn_files_event_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* lbl_files = lv_label_create(btn_files);
    lv_label_set_text(lbl_files, LV_SYMBOL_DIRECTORY);
    lv_obj_center(lbl_files);

    // Volume Slider & Icon
    lv_obj_t* lbl_vol = lv_label_create(footer);
    lv_label_set_text(lbl_vol, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_color(lbl_vol, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
    lv_obj_align_to(lbl_vol, s_btn_play, LV_ALIGN_OUT_RIGHT_MID, 20, 0);

    s_slider_volume = lv_slider_create(footer);
    lv_obj_set_size(s_slider_volume, 70, 8);
    lv_obj_align_to(s_slider_volume, lbl_vol, LV_ALIGN_OUT_RIGHT_MID, 8, 0);
    lv_slider_set_range(s_slider_volume, 0, 100);
    lv_slider_set_value(s_slider_volume, 80, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_slider_volume, lv_color_hex(0x00E5FF), LV_PART_INDICATOR);
    lv_obj_add_event_cb(s_slider_volume, slider_volume_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

void ui_set_playback_state(bool is_playing) {
    s_is_playing = is_playing;
    if (s_lbl_play_icon) {
        lv_label_set_text(s_lbl_play_icon, is_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
}

void ui_set_progress(uint32_t current_sec, uint32_t total_sec) {
    s_total_duration = total_sec;
    if (s_slider_progress && total_sec > 0) {
        uint32_t val = (current_sec * 1000) / total_sec;
        lv_slider_set_value(s_slider_progress, val, LV_ANIM_OFF);
    }
    if (s_lbl_time) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%02u:%02u / %02u:%02u",
                 (unsigned)(current_sec / 60), (unsigned)(current_sec % 60),
                 (unsigned)(total_sec / 60), (unsigned)(total_sec % 60));
        lv_label_set_text(s_lbl_time, buf);
    }
}

void ui_set_title(const char* title) {
    if (s_lbl_title && title) {
        char buf[64];
        snprintf(buf, sizeof(buf), LV_SYMBOL_VIDEO " %s", title);
        lv_label_set_text(s_lbl_title, buf);
    }
}

void ui_set_status(const char* status) {
    if (s_lbl_status && status) {
        lv_label_set_text(s_lbl_status, status);
    }
}

void ui_set_volume(uint8_t vol_percent) {
    if (s_slider_volume) {
        lv_slider_set_value(s_slider_volume, vol_percent > 100 ? 100 : vol_percent, LV_ANIM_OFF);
    }
}

void ui_register_callbacks(ui_play_pause_cb_t play_cb,
                           ui_seek_cb_t seek_cb,
                           ui_volume_cb_t vol_cb,
                           ui_file_open_cb_t file_cb) {
    s_play_pause_cb = play_cb;
    s_seek_cb = seek_cb;
    s_volume_cb = vol_cb;
    s_file_open_cb = file_cb;
}

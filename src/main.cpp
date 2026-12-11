// =============================================================================
//  CYD password vault — UI
//
//  Screens (320x240 landscape, LVGL 8):
//    status  : WiFi state. No config -> AP mode with SSID/password to connect to.
//              Configured -> SSID, IP, gateway, RSSI, channel.
//    unlock  : master password (or create a new vault when none exists)
//    list    : entries; tap to open, + to add, lock to close the vault
//    detail  : username / password (masked, reveal on demand) / note, delete
//    add     : name, user, password, note
//    edit    : generic keyboard modal used by unlock and add
//
//  Security notes:
//    * decrypted entries never leave RAM; they are wiped by vault_lock()
//    * the vault locks itself after VAULT_AUTOLOCK_MS of no touch input
//    * the master password is never stored, and the password fields are masked
// =============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <esp_bt.h>
#include <nvs.h>
#include <lvgl.h>

#include "LGFX_CYD.h"
#include "pin_config.h"
#include "display_instance.h"
#include "vault.h"
#include "wifi_portal.h"
#include "web_ui.h"
#include "touch_soft.h"
#include "vault_port.h"
#include "ble_kbd.h"
#include "hid_map.h"
#include "radio.h"

// -----------------------------------------------------------------------------
// Display / LVGL plumbing
// -----------------------------------------------------------------------------
static LGFX_CYD tft;

LGFX_CYD& get_display(void) { return tft; }

#define SCR_W 320
#define SCR_H 240
#define TOP_H 28
#define VAULT_AUTOLOCK_MS 120000UL

static void disp_flush_cb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* px) {
    uint32_t w = (uint32_t)(area->x2 - area->x1 + 1);
    uint32_t h = (uint32_t)(area->y2 - area->y1 + 1);

    tft.startWrite();
    tft.setAddrWindow(area->x1, area->y1, w, h);
    tft.writePixels((lgfx::rgb565_t*)px, w * h);
    tft.endWrite();

    lv_disp_flush_ready(drv);
}

static void touch_read_cb(lv_indev_drv_t* drv, lv_indev_data_t* data) {
    (void)drv;
    uint16_t x, y;

    // software SPI: the hardware VSPI bus belongs to the SD card
    if (touch_soft_read(&x, &y)) {
        data->state   = LV_INDEV_STATE_PR;
        data->point.x = x;
        data->point.y = y;
        vault_touch();
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

// -----------------------------------------------------------------------------
// UI state
// -----------------------------------------------------------------------------
static lv_obj_t* s_scr_status   = nullptr;
static lv_obj_t* s_scr_unlock   = nullptr;
static lv_obj_t* s_scr_list     = nullptr;
static lv_obj_t* s_scr_detail   = nullptr;
static lv_obj_t* s_scr_add      = nullptr;
static lv_obj_t* s_scr_wifi     = nullptr;
static lv_obj_t* s_scr_vsettings = nullptr;   // vault settings (change master, lock)
static lv_obj_t* s_scr_pinset    = nullptr;   // set/remove the 6-digit unlock PIN
static lv_obj_t* s_scr_master   = nullptr;    // change master password

static lv_obj_t* s_lbl_status   = nullptr;   // one-line status at the bottom of the status screen
static lv_obj_t* s_lbl_vault_btn = nullptr;  // "Vault" or "No SD" on the status screen
static lv_obj_t* s_lbl_net_body = nullptr;   // AP / STA detail block
static lv_obj_t* s_list         = nullptr;
static lv_obj_t* s_ta_master    = nullptr;
static lv_obj_t* s_ta_confirm   = nullptr;
static lv_obj_t* s_btn_primary  = nullptr;   // "Unlock" or "Create vault"
static lv_obj_t* s_lbl_unlock_title   = nullptr;
static lv_obj_t* s_lbl_unlock_passcap = nullptr;
static lv_obj_t* s_lbl_unlock_confcap = nullptr;
static lv_obj_t* s_lbl_unlock_btn     = nullptr;
static lv_obj_t* s_btn_unlock_mode    = nullptr;  // "Use master password" / "Use PIN"
static lv_obj_t* s_lbl_unlock_mode    = nullptr;
static lv_obj_t* s_lbl_pin_row        = nullptr;  // vault settings: PIN state
static lv_obj_t* s_btn_pin_remove     = nullptr;
static lv_obj_t* s_ta_pin1            = nullptr;
static lv_obj_t* s_ta_pin2            = nullptr;
static lv_obj_t* s_lbl_pin_msg        = nullptr;
static bool      s_unlock_pin_mode    = false;    // is the unlock field asking for a PIN?
static lv_obj_t* s_lbl_bt_status      = nullptr;  // status screen: BLE keyboard state
static lv_obj_t* s_btn_wifi_setup     = nullptr;  // hidden while the radio is in BLE mode
static lv_obj_t* s_lbl_radio_btn      = nullptr;  // top bar toggle (WiFi <-> Bluetooth)
static lv_obj_t* s_kb_unlock          = nullptr;

// WiFi setup screen
static lv_obj_t* s_lbl_ap_ssid   = nullptr;
static lv_obj_t* s_lbl_ap_pass   = nullptr;
static lv_obj_t* s_lbl_mode      = nullptr;
static lv_obj_t* s_lbl_wifi_net  = nullptr;
static lv_obj_t* s_lbl_wifi_msg  = nullptr;
static char      s_wifi_edit_ssid[WIFI_SSID_LEN];
static char      s_wifi_edit_pass[WIFI_PASS_LEN];
static char      s_join_ssid[WIFI_SSID_LEN];
static char      s_join_pass[WIFI_PASS_LEN];

// scan / join jobs (network work never runs in the LVGL task)
static volatile bool s_scan_request = false;
static volatile bool s_scan_ready   = false;
static char          s_scan_ssids[16][WIFI_SSID_LEN];
static volatile int  s_scan_count   = 0;
static lv_obj_t*     s_scan_modal   = nullptr;

static volatile int  s_wifi_job      = 0;    // 0 idle, 1 join, 2 ap-only on, 3 ap-only off
static volatile bool s_wifi_job_busy = false;
static volatile bool s_wifi_job_done = false;
static volatile bool s_wifi_job_ok   = false;

static lv_obj_t* s_detail_idx   = nullptr;   // unused handle keep-slot
static int       s_detail_i     = -1;
static bool      s_detail_show  = false;
static lv_obj_t* s_lbl_d_name   = nullptr;
static lv_obj_t* s_lbl_d_user   = nullptr;
static lv_obj_t* s_lbl_d_pass   = nullptr;
static lv_obj_t* s_lbl_d_note   = nullptr;

static char      s_add_name[VAULT_NAME_LEN];
static char      s_add_user[VAULT_USER_LEN];
static char      s_add_pass[VAULT_PASS_LEN];
static char      s_add_note[VAULT_NOTE_LEN];
static lv_obj_t* s_lbl_add_name = nullptr;
static lv_obj_t* s_lbl_add_user = nullptr;
static lv_obj_t* s_lbl_add_pass = nullptr;
static lv_obj_t* s_lbl_add_note = nullptr;
static lv_obj_t* s_lbl_add_title = nullptr;
static int       s_add_edit_idx  = -1;        // -1 = new entry, >= 0 = editing

static lv_obj_t* s_ta_newpass   = nullptr;
static lv_obj_t* s_ta_newpass2  = nullptr;
static lv_obj_t* s_lbl_vset     = nullptr;

static lv_obj_t* s_modal        = nullptr;
static char*     s_modal_target = nullptr;
static size_t    s_modal_cap    = 0;
static bool      s_modal_secret = false;

static uint32_t  s_last_touch   = 0;

static void (*s_modal_done)(void) = nullptr;

// -----------------------------------------------------------------------------
// Small helpers
// -----------------------------------------------------------------------------
static lv_obj_t* mk_screen(void) {
    lv_obj_t* s = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s, SCR_W, SCR_H);
    lv_obj_set_pos(s, 0, 0);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static lv_obj_t* mk_topbar(lv_obj_t* parent, const char* title, lv_event_cb_t back_cb) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_set_size(bar, SCR_W, TOP_H);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(bar, 0, LV_PART_MAIN);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* l = lv_label_create(bar);
    lv_label_set_text(l, title);
    lv_obj_set_style_text_color(l, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(l, back_cb ? LV_ALIGN_LEFT_MID : LV_ALIGN_CENTER, back_cb ? 34 : 0, 0);

    if (back_cb) {
        lv_obj_t* b = lv_btn_create(bar);
        lv_obj_set_size(b, 30, TOP_H - 4);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x1A1A22), LV_PART_MAIN);
        lv_obj_set_style_border_width(b, 0, LV_PART_MAIN);
        lv_obj_align(b, LV_ALIGN_LEFT_MID, 2, 0);
        lv_obj_add_event_cb(b, back_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t* bl = lv_label_create(b);
        lv_label_set_text(bl, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_font(bl, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_center(bl);
    }
    return bar;
}

static lv_obj_t* mk_button(lv_obj_t* parent, const char* text, int x, int y, int w, int h,
                           lv_event_cb_t cb, uint32_t colour) {
    lv_obj_t* b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_color(b, lv_color_hex(colour), LV_PART_MAIN);
    lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), LV_PART_MAIN);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_center(l);
    return b;
}

// A settings row with two fixed columns, so a long value never crowds the caption:
//   [ 6 .. 110 ] caption      [ 116 .. 306 ] value, right aligned
#define ROW_H      30
#define ROW_CAP_W  104
#define ROW_VAL_X  116
#define ROW_VAL_W  (SCR_W - 16 - ROW_VAL_X - 6)

static lv_obj_t* mk_row(lv_obj_t* parent, int y, const char* caption, uint32_t colour,
                        lv_obj_t** value_out, lv_event_cb_t cb) {
    lv_obj_t* b = lv_btn_create(parent);
    lv_obj_set_size(b, SCR_W - 16, ROW_H);
    lv_obj_set_pos(b, 8, y);
    lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1A1A22), LV_PART_MAIN);
    lv_obj_set_style_border_color(b, lv_color_hex(0x333344), LV_PART_MAIN);
    lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(b, 0, LV_PART_MAIN);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* cap = lv_label_create(b);
    lv_label_set_text(cap, caption);
    lv_obj_set_width(cap, ROW_CAP_W);
    lv_label_set_long_mode(cap, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(cap, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_set_style_text_color(cap, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(cap, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_pos(cap, 6, 9);

    lv_obj_t* val = lv_label_create(b);
    lv_label_set_text(val, "-");
    lv_obj_set_width(val, ROW_VAL_W);
    lv_label_set_long_mode(val, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_set_style_text_color(val, lv_color_hex(colour), LV_PART_MAIN);
    lv_obj_set_style_text_font(val, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_pos(val, ROW_VAL_X, 9);

    if (value_out) *value_out = val;
    return b;
}

static void show_screen(lv_obj_t* target) {
    lv_obj_t* all[9] = { s_scr_status, s_scr_unlock, s_scr_list, s_scr_detail, s_scr_add,
                         s_scr_wifi, s_scr_vsettings, s_scr_master, s_scr_pinset };
    for (int i = 0; i < 8; i++) {
        if (!all[i]) continue;
        if (all[i] == target) lv_obj_clear_flag(all[i], LV_OBJ_FLAG_HIDDEN);
        else                  lv_obj_add_flag(all[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (target) lv_obj_move_foreground(target);
}

// -----------------------------------------------------------------------------
// Keyboard modal (used by unlock fields and add-entry fields)
// -----------------------------------------------------------------------------
static void modal_close(void) {
    if (s_modal) {
        lv_obj_del_async(s_modal);   // never free an object from inside its own event
        s_modal = nullptr;
    }
    s_modal_target = nullptr;
    s_modal_done = nullptr;
}

static void kb_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t* kb = lv_event_get_target(e);

    if (code == LV_EVENT_READY) {
        lv_obj_t* ta = lv_keyboard_get_textarea(kb);
        if (ta && s_modal_target && s_modal_cap) {
            const char* txt = lv_textarea_get_text(ta);
            strncpy(s_modal_target, txt ? txt : "", s_modal_cap - 1);
            s_modal_target[s_modal_cap - 1] = '\0';
        }
        void (*cb)(void) = s_modal_done;
        modal_close();
        if (cb) cb();
    } else if (code == LV_EVENT_CANCEL) {
        modal_close();
    }
}

static void open_modal(const char* title, char* buf, size_t cap, bool secret,
                       void (*done)(void)) {
    modal_close();

    s_modal_target = buf;
    s_modal_cap    = cap;
    s_modal_secret = secret;

    s_modal = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_modal, SCR_W, SCR_H);
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_modal, 4, LV_PART_MAIN);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* l = lv_label_create(s_modal);
    lv_label_set_text(l, title);
    lv_obj_set_style_text_color(l, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 4, 0);

    lv_obj_t* ta = lv_textarea_create(s_modal);
    lv_obj_set_size(ta, SCR_W - 16, 32);
    lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, 16);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, secret);
    lv_textarea_set_max_length(ta, (uint16_t)(cap - 1));
    lv_textarea_set_text(ta, buf);

    lv_obj_t* kb = lv_keyboard_create(s_modal);
    lv_obj_set_size(kb, SCR_W, 180);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_add_event_cb(kb, kb_event_cb, LV_EVENT_ALL, NULL);

    s_modal_done = done;
    lv_obj_move_foreground(s_modal);
}

// -----------------------------------------------------------------------------
// Status screen
// -----------------------------------------------------------------------------
// One radio at a time: the toggle stores the choice and restarts, so each mode
// starts with a clean heap instead of inheriting the other radio's fragments.
// Switching restarts the device and locks the vault, so it asks first.
static radio_mode_t s_radio_target = RADIO_BLE;

static void radio_confirm_cb(lv_event_t* e) {
    lv_obj_t* mbox = lv_event_get_current_target(e);
    uint16_t btn = lv_msgbox_get_active_btn(mbox);

    if (btn == 0) {
        Serial.printf("[UI] radio switch confirmed -> %s\n",
                      s_radio_target == RADIO_BLE ? "Bluetooth" : "WiFi");
        lv_msgbox_close(mbox);
        lv_refr_now(NULL);
        if (!radio_switch_to(s_radio_target)) {   // does not return on success
            if (s_lbl_status) {
                lv_label_set_text_fmt(s_lbl_status,
                    "mode not saved (NVS full?) - still on %s", radio_mode_name());
            }
        }
    } else {
        lv_msgbox_close(mbox);
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "radio unchanged");
    }
}

static void radio_toggle_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    s_radio_target = radio_is_wifi() ? RADIO_BLE : RADIO_WIFI;

    static const char* btns[] = { "Switch", "Cancel", "" };
    lv_obj_t* mbox = lv_msgbox_create(NULL,
        s_radio_target == RADIO_BLE ? "Use Bluetooth?" : "Use WiFi?",
        s_radio_target == RADIO_BLE
            ? "WiFi turns off, the Bluetooth keyboard turns on, the device restarts and the "
              "vault locks. The web interface and network management are unavailable in this mode."
            : "Bluetooth turns off, WiFi turns on, the device restarts and the vault locks. "
              "The web interface becomes available again.",
        btns, true);

    lv_obj_set_width(mbox, SCR_W - 40);
    lv_obj_add_event_cb(mbox, radio_confirm_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void refresh_radio_ui(void) {
    bool wifi = radio_is_wifi();

    if (s_lbl_radio_btn) {
        lv_label_set_text(s_lbl_radio_btn, wifi ? LV_SYMBOL_WIFI : LV_SYMBOL_BLUETOOTH);
        lv_obj_set_style_text_color(s_lbl_radio_btn,
                                    lv_color_hex(wifi ? 0x00E5FF : 0x66DD88), LV_PART_MAIN);
    }

    // no network management exists in Bluetooth mode
    if (s_btn_wifi_setup) {
        if (wifi) lv_obj_clear_flag(s_btn_wifi_setup, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_btn_wifi_setup, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh_bt_status(void) {
    if (!s_lbl_bt_status) return;

    if (radio_is_wifi()) {
        lv_label_set_text(s_lbl_bt_status,
            LV_SYMBOL_WIFI "  WiFi mode - Bluetooth off (tap " LV_SYMBOL_BLUETOOTH " to switch)");
        lv_obj_set_style_text_color(s_lbl_bt_status, lv_color_hex(0x666677), LV_PART_MAIN);
        return;
    }

    if (ble_kbd_is_connected()) {
        lv_label_set_text(s_lbl_bt_status, LV_SYMBOL_BLUETOOTH "  Bluetooth: host connected");
        lv_obj_set_style_text_color(s_lbl_bt_status, lv_color_hex(0x66DD88), LV_PART_MAIN);
    } else {
        lv_label_set_text(s_lbl_bt_status, LV_SYMBOL_BLUETOOTH "  Bluetooth: advertising");
        lv_obj_set_style_text_color(s_lbl_bt_status, lv_color_hex(0x8888AA), LV_PART_MAIN);
    }
}

static void refresh_status_texts(void) {
    if (!s_lbl_net_body) return;
    refresh_radio_ui();
    refresh_bt_status();

    if (s_lbl_vault_btn) {
        lv_label_set_text(s_lbl_vault_btn,
                          vault_storage_ok() ? LV_SYMBOL_KEYBOARD "  Vault"
                                             : LV_SYMBOL_WARNING "  No SD card");
    }

    if (!radio_is_wifi()) {
        char buf[240];
        snprintf(buf, sizeof(buf),
                 "Bluetooth keyboard mode\n\n"
                 "Pair from the host:\n"
                 "    CYD-Vault-%04X\n\n"
                 "Then tap the green arrow next to a\n"
                 "credential to type it:\n"
                 "    username, TAB, password",
                 (unsigned)(ESP.getEfuseMac() & 0xFFFF));
        lv_label_set_text(s_lbl_net_body, buf);
        if (s_lbl_status) {
            lv_label_set_text(s_lbl_status,
                              "WiFi is off - tap " LV_SYMBOL_WIFI " to switch back");
        }
        return;
    }

    if (wifi_state() == WIFI_STATE_STA) {
        char buf[220];
        snprintf(buf, sizeof(buf),
                 "Network:  %s\nIP:       %s\nGateway:  %s\nChannel:  %d    RSSI: %d dBm",
                 wifi_ssid(), wifi_ip(), wifi_gateway(), wifi_channel(), wifi_rssi());
        lv_label_set_text(s_lbl_net_body, buf);
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "vault is locked");
    } else {
        char buf[260];
        snprintf(buf, sizeof(buf),
                 "No network configured.\n\n"
                 "Join this access point:\n"
                 "    SSID:  %s\n"
                 "    Pass:  %s\n\n"
                 "Then open  %s",
                 wifi_ap_ssid(), wifi_ap_pass(), wifi_ap_url());
        lv_label_set_text(s_lbl_net_body, buf);
        if (s_lbl_status) lv_label_set_text(s_lbl_status, wifi_state_text());
    }
}

static void add_refresh(void);
static void add_open_fresh(void);
static void build_unlock(void);
static void refresh_unlock_screen(void);
static void refresh_list(void);

// The unlock screen is reconfigured in place instead of being deleted and rebuilt:
// tearing down a full screen (with its keyboard) on every tap left the prompt hidden
// behind the old objects. "Create" and "Unlock" differ only by one field and labels.
// Pin mode reuses the single password field: digits only, 6 characters, numeric
// keypad. Nothing else about the screen changes, so the in-place reconfiguration
// below stays valid.
static void apply_unlock_mode(void) {
    bool pin_ok = vault_exists() && vault_pin_enabled();
    if (!pin_ok) s_unlock_pin_mode = false;

    if (s_ta_master) {
        lv_textarea_set_text(s_ta_master, "");
        if (s_unlock_pin_mode) {
            lv_textarea_set_accepted_chars(s_ta_master, "0123456789");
            lv_textarea_set_max_length(s_ta_master, VAULT_PIN_LEN);
            lv_textarea_set_placeholder_text(s_ta_master, "6-digit PIN");
        } else {
            lv_textarea_set_accepted_chars(s_ta_master, NULL);
            lv_textarea_set_max_length(s_ta_master, 64);
            lv_textarea_set_placeholder_text(s_ta_master, "master password");
        }
    }
    if (s_kb_unlock) {
        lv_keyboard_set_mode(s_kb_unlock,
                             s_unlock_pin_mode ? LV_KEYBOARD_MODE_NUMBER
                                               : LV_KEYBOARD_MODE_TEXT_LOWER);
    }
    if (s_lbl_unlock_passcap) {
        lv_label_set_text(s_lbl_unlock_passcap,
                          s_unlock_pin_mode ? "enter the 6-digit PIN" : "master password");
    }
    if (s_lbl_unlock_btn) {
        lv_label_set_text(s_lbl_unlock_btn,
                          (!vault_exists() ? LV_SYMBOL_OK " Create"
                                           : (s_unlock_pin_mode ? LV_SYMBOL_OK " Unlock"
                                                                : LV_SYMBOL_OK " Unlock")));
    }
    if (s_btn_unlock_mode) {
        if (pin_ok) {
            lv_obj_clear_flag(s_btn_unlock_mode, LV_OBJ_FLAG_HIDDEN);
            if (s_lbl_unlock_mode) {
                lv_label_set_text(s_lbl_unlock_mode,
                                  s_unlock_pin_mode ? "Use master password" : "Use 6-digit PIN");
            }
        } else {
            lv_obj_add_flag(s_btn_unlock_mode, LV_OBJ_FLAG_HIDDEN);
        }
    }
    Serial.printf("[UI] unlock mode: %s\n", s_unlock_pin_mode ? "PIN" : "password");
}

static void unlock_mode_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    s_unlock_pin_mode = !s_unlock_pin_mode;
    apply_unlock_mode();
}

static void refresh_unlock_screen(void) {
    bool creating = !vault_exists();

    Serial.printf("[UI] unlock screen: %s (storage %d, exists %d, unlocked %d)\n",
                  creating ? "create" : "unlock", (int)vault_storage_ok(),
                  (int)vault_exists(), (int)vault_is_unlocked());

    if (!s_scr_unlock) {
        build_unlock();
        return;
    }

    if (s_lbl_unlock_title) {
        lv_label_set_text(s_lbl_unlock_title, creating ? "Create vault" : "Unlock vault");
    }
    if (s_lbl_unlock_btn) {
        lv_label_set_text(s_lbl_unlock_btn, creating ? LV_SYMBOL_OK " Create"
                                                     : LV_SYMBOL_OK " Unlock");
    }
    if (s_lbl_unlock_passcap) {
        lv_label_set_text(s_lbl_unlock_passcap,
                          creating ? "choose a master password" : "master password");
    }

    if (s_lbl_unlock_confcap) {
        if (creating) lv_obj_clear_flag(s_lbl_unlock_confcap, LV_OBJ_FLAG_HIDDEN);
        else          lv_obj_add_flag(s_lbl_unlock_confcap, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ta_confirm) {
        if (creating) lv_obj_clear_flag(s_ta_confirm, LV_OBJ_FLAG_HIDDEN);
        else          lv_obj_add_flag(s_ta_confirm, LV_OBJ_FLAG_HIDDEN);
    }

    if (s_kb_unlock) {
        lv_obj_set_size(s_kb_unlock, SCR_W, creating ? 104 : 124);
        lv_obj_align(s_kb_unlock, LV_ALIGN_BOTTOM_MID, 0, 0);
    }

    // a stored PIN is the default way in; the toggle switches to the password
    s_unlock_pin_mode = (!creating && vault_pin_enabled());
    apply_unlock_mode();

    if (s_ta_master)  lv_textarea_set_text(s_ta_master, "");
    if (s_ta_confirm) lv_textarea_set_text(s_ta_confirm, "");
    if (s_kb_unlock && s_ta_master) lv_keyboard_set_textarea(s_kb_unlock, s_ta_master);
}

static void vault_button_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    if (!vault_storage_ok()) {
        // a card inserted after boot is picked up here instead of requiring a reboot
        if (!vault_storage_retry()) {
            if (s_lbl_status) {
                lv_label_set_text_fmt(s_lbl_status, "vault unavailable: %s",
                                      vault_last_error());
            }
            return;
        }
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "SD card mounted");
    }

    if (vault_is_unlocked()) {
        refresh_list();
        show_screen(s_scr_list);
        Serial.println("[UI] vault already unlocked, showing the entry list");
    } else {
        refresh_unlock_screen();
        show_screen(s_scr_unlock);
        Serial.println("[UI] showing the unlock screen");
    }
}

static void refresh_wifi_screen(void);

static void wifi_setup_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    refresh_wifi_screen();
    show_screen(s_scr_wifi);
}

// -----------------------------------------------------------------------------
// Unlock / create
// -----------------------------------------------------------------------------
static void refresh_list(void);
static void refresh_unlock_screen(void);
static void build_unlock(void);

static void primary_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    if (!vault_storage_ok()) {
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "vault unavailable: %s", vault_last_error());
        }
        return;
    }

    // PIN mode: the same field carries six digits
    if (s_unlock_pin_mode && vault_exists() && vault_pin_enabled()) {
        const char* pin = s_ta_master ? lv_textarea_get_text(s_ta_master) : "";
        if ((int)strlen(pin) != VAULT_PIN_LEN) {
            if (s_lbl_status) {
                lv_label_set_text_fmt(s_lbl_status, "the PIN is %d digits", VAULT_PIN_LEN);
            }
            return;
        }
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "checking PIN...");
        lv_refr_now(NULL);          // the KDF blocks this task for about a second

        if (!vault_pin_unlock(pin)) {
            if (s_lbl_status) {
                lv_label_set_text_fmt(s_lbl_status, "PIN rejected: %s", vault_last_error());
            }
            if (s_ta_master) lv_textarea_set_text(s_ta_master, "");
            if (vault_pin_attempts_left() == 0) {   // file removed: fall back to the password
                s_unlock_pin_mode = false;
                apply_unlock_mode();
            }
            return;
        }
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "unlocked with the PIN");
        lv_textarea_set_text(s_ta_master, "");
        s_last_touch = millis();
        refresh_list();
        show_screen(s_scr_list);
        return;
    }

    const char* master = s_ta_master ? lv_textarea_get_text(s_ta_master) : "";
    if (!master || strlen(master) < VAULT_MASTER_MIN) {
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "master password: at least %d characters",
                                  VAULT_MASTER_MIN);
        }
        return;
    }

    if (!vault_exists()) {
        const char* again = s_ta_confirm ? lv_textarea_get_text(s_ta_confirm) : "";
        if (strcmp(master, again) != 0) {
            if (s_lbl_status) lv_label_set_text(s_lbl_status, "the two entries do not match");
            return;
        }
        if (!vault_create(master)) {
            if (s_lbl_status) {
                lv_label_set_text_fmt(s_lbl_status, "create failed: %s", vault_last_error());
            }
            return;
        }
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "vault created");
    } else {
        if (!vault_unlock(master)) {
            if (s_lbl_status) {
                lv_label_set_text_fmt(s_lbl_status, "unlock failed: %s", vault_last_error());
            }
            return;
        }
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "unlocked");
    }

    lv_textarea_set_text(s_ta_master, "");
    if (s_ta_confirm) lv_textarea_set_text(s_ta_confirm, "");

    s_last_touch = millis();
    refresh_list();
    show_screen(s_scr_list);
}

static void unlock_back_cb(lv_event_t* e) {
    (void)e;
    if (s_ta_master) lv_textarea_set_text(s_ta_master, "");
    if (s_ta_confirm) lv_textarea_set_text(s_ta_confirm, "");
    if (radio_is_wifi()) {
        web_ui_begin();      // management UI on port 80, both AP and station mode
    }

    refresh_status_texts();
    show_screen(s_scr_status);
}

// -----------------------------------------------------------------------------
// Entry list
// -----------------------------------------------------------------------------
// Numbers in blue: on a small panel 0/O and 1/l/I are easy to confuse, so every
// run of digits is wrapped in an LVGL recolour command.
#define PW_DIGIT_RGB "3BA9FF"
// Arrow action: username, TAB, password - typed into whatever host is paired.
static void type_credential(int idx) {
    s_last_touch = millis();

    const vault_entry_t* en = vault_get(idx);
    if (!en) return;

    if (radio_is_wifi()) {
        if (s_lbl_status) {
            lv_label_set_text(s_lbl_status,
                "Bluetooth is off - tap the " LV_SYMBOL_BLUETOOTH " button to switch modes");
        }
        Serial.println("[UI] type requested in WiFi mode");
        return;
    }

    if (!ble_kbd_is_connected()) {
        if (s_lbl_status) {
            lv_label_set_text(s_lbl_status,
                "Bluetooth: no host connected - pair 'CYD-Vault-KB' first");
        }
        Serial.println("[UI] type requested but no BT host is connected");
        return;
    }

    if (ble_kbd_type_credentials(en->user, en->pass)) {
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "typing '%s' over Bluetooth", en->name);
        }
    } else if (s_lbl_status) {
        lv_label_set_text(s_lbl_status, "Bluetooth busy, try again");
    }
}

// the arrow on the detail screen types the entry currently shown
static void detail_type_cb(lv_event_t* e) {
    (void)e;
    if (s_detail_i >= 0) type_credential(s_detail_i);
}

// the arrow on a list row types that row
static void list_type_cb(lv_event_t* e) {
    lv_event_stop_bubbling(e);          // do not also open the row
    type_credential((int)(intptr_t)lv_event_get_user_data(e));
}

static void set_password_label(lv_obj_t* lbl, const char* pass) {
    if (!lbl) return;
    lv_label_set_recolor(lbl, true);

    static char buf[VAULT_PASS_LEN * 12];
    if (vport_recolor_digits(pass, PW_DIGIT_RGB, buf, sizeof(buf)) < 0) {
        lv_label_set_text(lbl, pass);          // extremely unlikely: fall back to plain
        return;
    }
    lv_label_set_text(lbl, buf);
}

static void detail_open(int idx);

static void list_item_cb(lv_event_t* e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_last_touch = millis();
    detail_open(idx);
}

static void refresh_list(void) {
    if (!s_list) return;
    lv_obj_clean(s_list);

    int n = vault_count();
    if (n == 0) {
        lv_obj_t* b = lv_list_add_btn(s_list, LV_SYMBOL_FILE, " vault is empty - tap + to add");
        lv_obj_set_style_text_color(b, lv_color_hex(0x888899), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < n; i++) {
        const vault_entry_t* en = vault_get(i);
        if (!en) break;

        char line[VAULT_NAME_LEN + VAULT_USER_LEN + 8];
        if (en->user[0]) snprintf(line, sizeof(line), " %s   (%s)", en->name, en->user);
        else             snprintf(line, sizeof(line), " %s", en->name);

        lv_obj_t* b = lv_list_add_btn(s_list, LV_SYMBOL_KEYBOARD, line);
        lv_obj_set_style_text_font(b, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_add_event_cb(b, list_item_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);

        // keep the text clear of the arrow, then add the arrow itself
        lv_obj_t* txt = lv_obj_get_child(b, 1);
        if (txt) {
            lv_obj_set_width(txt, SCR_W - 104);
            lv_label_set_long_mode(txt, LV_LABEL_LONG_DOT);
        }
        lv_obj_t* arrow = lv_btn_create(b);
        lv_obj_remove_style_all(arrow);
        lv_obj_set_size(arrow, 30, 24);
        lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -2, 0);
        lv_obj_set_style_bg_color(arrow, lv_color_hex(0x16321F), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(arrow, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(arrow, 4, LV_PART_MAIN);
        lv_obj_t* ai = lv_label_create(arrow);
        lv_label_set_text(ai, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_color(ai, lv_color_hex(0x66DD88), LV_PART_MAIN);
        lv_obj_set_style_text_font(ai, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_center(ai);
        lv_obj_add_event_cb(arrow, list_type_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }
}

static void add_open_fresh(void) {
    s_add_edit_idx = -1;
    s_add_name[0] = '\0';
    s_add_user[0] = '\0';
    s_add_pass[0] = '\0';
    s_add_note[0] = '\0';
    if (s_lbl_add_title) lv_label_set_text(s_lbl_add_title, "New entry");
    add_refresh();
    show_screen(s_scr_add);
}

static void add_open_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    add_open_fresh();
}

static void lock_cb(lv_event_t* e) {
    (void)e;
    vault_lock();
    refresh_list();
    refresh_status_texts();
    if (s_lbl_status) lv_label_set_text(s_lbl_status, "vault locked");
    show_screen(s_scr_status);
}

// -----------------------------------------------------------------------------
// Detail
// -----------------------------------------------------------------------------
static void detail_render(void) {
    const vault_entry_t* en = vault_get(s_detail_i);
    if (!en) return;

    lv_label_set_text(s_lbl_d_name, en->name);
    lv_label_set_text(s_lbl_d_user, en->user[0] ? en->user : "-");
    lv_label_set_text(s_lbl_d_note, en->note[0] ? en->note : "-");
    if (s_detail_show) set_password_label(s_lbl_d_pass, en->pass);
    else               lv_label_set_text(s_lbl_d_pass, "••••••••");
}

static void detail_open(int idx) {
    s_detail_i = idx;
    s_detail_show = false;
    detail_render();
    show_screen(s_scr_detail);
}

static void detail_edit_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    const vault_entry_t* en = vault_get(s_detail_i);
    if (!en) return;

    s_add_edit_idx = s_detail_i;
    strncpy(s_add_name, en->name, sizeof(s_add_name) - 1);
    strncpy(s_add_user, en->user, sizeof(s_add_user) - 1);
    strncpy(s_add_pass, en->pass, sizeof(s_add_pass) - 1);
    strncpy(s_add_note, en->note, sizeof(s_add_note) - 1);
    s_add_name[sizeof(s_add_name) - 1] = '\0';
    s_add_user[sizeof(s_add_user) - 1] = '\0';
    s_add_pass[sizeof(s_add_pass) - 1] = '\0';
    s_add_note[sizeof(s_add_note) - 1] = '\0';

    if (s_lbl_add_title) lv_label_set_text(s_lbl_add_title, "Edit entry");
    add_refresh();
    show_screen(s_scr_add);
}

static void detail_reveal_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    s_detail_show = !s_detail_show;
    detail_render();
}

static void detail_delete_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    if (vault_remove(s_detail_i)) {
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "entry deleted");
    } else {
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "delete failed");
    }
    refresh_list();
    show_screen(s_scr_list);
}

static void detail_back_cb(lv_event_t* e) {
    (void)e;
    s_detail_show = false;
    show_screen(s_scr_list);
}

// -----------------------------------------------------------------------------
// Add entry
// -----------------------------------------------------------------------------
static void add_refresh(void) {
    if (s_lbl_add_name) lv_label_set_text(s_lbl_add_name, s_add_name[0] ? s_add_name : "<name>");
    if (s_lbl_add_user) lv_label_set_text(s_lbl_add_user, s_add_user[0] ? s_add_user : "<username>");
    if (s_lbl_add_pass) lv_label_set_text(s_lbl_add_pass, s_add_pass[0] ? "••••••••" : "••••••");
    if (s_lbl_add_note) lv_label_set_text(s_lbl_add_note, s_add_note[0] ? s_add_note : "<note>");
}

static void add_name_cb(lv_event_t* e)  { (void)e; open_modal("Name",     s_add_name, sizeof(s_add_name), false, add_refresh); }
static void add_user_cb(lv_event_t* e)  { (void)e; open_modal("Username", s_add_user, sizeof(s_add_user), false, add_refresh); }
static void add_pass_cb(lv_event_t* e)  { (void)e; open_modal("Password", s_add_pass, sizeof(s_add_pass), true,  add_refresh); }
static void add_note_cb(lv_event_t* e)  { (void)e; open_modal("Note",     s_add_note, sizeof(s_add_note), false, add_refresh); }

static void add_save_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    if (!s_add_name[0]) {
        if (s_lbl_status) lv_label_set_text(s_lbl_status, "a name is required");
        return;
    }

    bool ok;
    if (s_add_edit_idx >= 0) {
        vault_entry_t en;
        memset(&en, 0, sizeof(en));
        strncpy(en.name, s_add_name, sizeof(en.name) - 1);
        strncpy(en.user, s_add_user, sizeof(en.user) - 1);
        strncpy(en.pass, s_add_pass, sizeof(en.pass) - 1);
        strncpy(en.note, s_add_note, sizeof(en.note) - 1);
        ok = vault_update(s_add_edit_idx, &en);
    } else {
        ok = (vault_add(s_add_name, s_add_user, s_add_pass, s_add_note) >= 0);
    }

    if (!ok) {
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "save failed: %s", vault_last_error());
        }
        return;
    }

    if (s_lbl_status) lv_label_set_text(s_lbl_status,
                                        s_add_edit_idx >= 0 ? "entry updated" : "entry saved");
    s_add_edit_idx = -1;
    refresh_list();
    show_screen(s_scr_list);
}

static void add_back_cb(lv_event_t* e) {
    (void)e;
    show_screen(s_scr_list);
}

// -----------------------------------------------------------------------------
// Screen construction
// -----------------------------------------------------------------------------
static void build_status(void) {
    s_scr_status = mk_screen();
    mk_topbar(s_scr_status, "CYD Vault", NULL);

    s_lbl_net_body = lv_label_create(s_scr_status);
    lv_obj_set_width(s_lbl_net_body, SCR_W - 16);
    lv_label_set_long_mode(s_lbl_net_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_lbl_net_body, lv_color_hex(0xE8E8F0), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_net_body, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_net_body, LV_ALIGN_TOP_LEFT, 8, TOP_H + 2);

    lv_obj_t* vb = mk_button(s_scr_status, LV_SYMBOL_KEYBOARD "  Vault", 8, SCR_H - 76, 148, 32,
                             vault_button_cb, 0x00E5FF);
    s_lbl_vault_btn = lv_obj_get_child(vb, 0);
    s_btn_wifi_setup = mk_button(s_scr_status, LV_SYMBOL_WIFI "  WiFi setup", 164,
                                 SCR_H - 76, 148, 32, wifi_setup_cb, 0x00E5FF);

    // top-right: one tap moves the radio between WiFi and Bluetooth (reboots)
    lv_obj_t* rb = mk_button(s_scr_status, LV_SYMBOL_WIFI, SCR_W - 40, 2, 34, TOP_H - 4,
                             radio_toggle_cb, 0x8888AA);
    s_lbl_radio_btn = lv_obj_get_child(rb, 0);

    s_lbl_bt_status = lv_label_create(s_scr_status);
    lv_label_set_text(s_lbl_bt_status, "");
    lv_obj_set_style_text_color(s_lbl_bt_status, lv_color_hex(0x66DD88), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_bt_status, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_bt_status, LV_ALIGN_BOTTOM_LEFT, 8, -40);

    s_lbl_status = lv_label_create(s_scr_status);
    lv_label_set_text(s_lbl_status, "");
    lv_obj_set_width(s_lbl_status, SCR_W - 16);
    lv_label_set_long_mode(s_lbl_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0xFFAA00), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_status, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_status, LV_ALIGN_BOTTOM_LEFT, 8, -6);
}

static void build_unlock(void) {
    s_scr_unlock = mk_screen();
    lv_obj_t* bar = mk_topbar(s_scr_unlock, "Unlock vault", unlock_back_cb);
    s_lbl_unlock_title = lv_obj_get_child(bar, 0);   // child 1 is the back button

    s_lbl_unlock_passcap = lv_label_create(s_scr_unlock);
    lv_label_set_text(s_lbl_unlock_passcap, "master password");
    lv_obj_set_style_text_color(s_lbl_unlock_passcap, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_unlock_passcap, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_unlock_passcap, LV_ALIGN_TOP_LEFT, 10, TOP_H + 6);

    s_ta_master = lv_textarea_create(s_scr_unlock);
    lv_obj_set_size(s_ta_master, SCR_W - 20, 34);
    lv_obj_align(s_ta_master, LV_ALIGN_TOP_MID, 0, TOP_H + 22);
    lv_textarea_set_one_line(s_ta_master, true);
    lv_textarea_set_password_mode(s_ta_master, true);
    lv_textarea_set_max_length(s_ta_master, 64);
    lv_textarea_set_placeholder_text(s_ta_master, "master password");

    // always created; hidden by refresh_unlock_screen() when the vault exists
    s_lbl_unlock_confcap = lv_label_create(s_scr_unlock);
    lv_label_set_text(s_lbl_unlock_confcap, "repeat it");
    lv_obj_set_style_text_color(s_lbl_unlock_confcap, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_unlock_confcap, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_unlock_confcap, LV_ALIGN_TOP_LEFT, 10, TOP_H + 62);

    s_ta_confirm = lv_textarea_create(s_scr_unlock);
    lv_obj_set_size(s_ta_confirm, SCR_W - 20, 34);
    lv_obj_align(s_ta_confirm, LV_ALIGN_TOP_MID, 0, TOP_H + 78);
    lv_textarea_set_one_line(s_ta_confirm, true);
    lv_textarea_set_password_mode(s_ta_confirm, true);
    lv_textarea_set_max_length(s_ta_confirm, 64);
    lv_textarea_set_placeholder_text(s_ta_confirm, "repeat the password");

    // shown only when a PIN exists and the vault is not being created
    s_btn_unlock_mode = mk_button(s_scr_unlock, "", 8, TOP_H + 60, SCR_W - 16, 24,
                                  unlock_mode_cb, 0x8888AA);
    s_lbl_unlock_mode = lv_label_create(s_btn_unlock_mode);
    lv_label_set_text(s_lbl_unlock_mode, "Use 6-digit PIN");
    lv_obj_set_style_text_font(s_lbl_unlock_mode, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_unlock_mode, lv_color_hex(0x88CCFF), LV_PART_MAIN);
    lv_obj_center(s_lbl_unlock_mode);

    s_kb_unlock = lv_keyboard_create(s_scr_unlock);
    lv_obj_set_size(s_kb_unlock, SCR_W, 124);
    lv_obj_align(s_kb_unlock, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb_unlock, s_ta_master);

    // in the top bar: the keyboard owns the lower half of the screen
    lv_obj_t* btn = mk_button(s_scr_unlock, LV_SYMBOL_OK " Unlock",
                              SCR_W - 104, 2, 100, TOP_H - 4, primary_cb, 0x00E5FF);
    s_lbl_unlock_btn = lv_obj_get_child(btn, 0);

    refresh_unlock_screen();
}

static void build_list(void) {
    s_scr_list = mk_screen();
    mk_topbar(s_scr_list, "Entries", NULL);

    mk_button(s_scr_list, LV_SYMBOL_PLUS, SCR_W - 110, 2, 33, TOP_H - 4, add_open_cb, 0x00E5FF);
    lv_obj_t* gear = mk_button(s_scr_list, LV_SYMBOL_SETTINGS, SCR_W - 74, 2, 33, TOP_H - 4,
                               NULL, 0x8888AA);
    lv_obj_add_event_cb(gear, [](lv_event_t* e) {
        (void)e;
        s_last_touch = millis();
        if (s_lbl_vset) {
            lv_label_set_text_fmt(s_lbl_vset, "%d stored", vault_count());
        }
        show_screen(s_scr_vsettings);
    }, LV_EVENT_CLICKED, NULL);
    mk_button(s_scr_list, LV_SYMBOL_CLOSE, SCR_W - 38, 2, 33, TOP_H - 4, lock_cb, 0xFF6666);

    s_list = lv_list_create(s_scr_list);
    lv_obj_set_size(s_list, SCR_W, SCR_H - TOP_H);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, TOP_H);
    lv_obj_set_style_bg_color(s_list, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_list, 2, LV_PART_MAIN);
}

static void build_detail(void) {
    s_scr_detail = mk_screen();
    mk_topbar(s_scr_detail, "Entry", detail_back_cb);

    const int x = 10;
    int y = TOP_H + 6;

    s_lbl_d_name = lv_label_create(s_scr_detail);
    lv_obj_set_style_text_color(s_lbl_d_name, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_d_name, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_width(s_lbl_d_name, SCR_W - 20);
    lv_label_set_long_mode(s_lbl_d_name, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_d_name, LV_ALIGN_TOP_LEFT, x, y);

    y += 24;
    lv_obj_t* l1 = lv_label_create(s_scr_detail);
    lv_label_set_text(l1, "username");
    lv_obj_set_style_text_color(l1, lv_color_hex(0x666677), LV_PART_MAIN);
    lv_obj_set_style_text_font(l1, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(l1, LV_ALIGN_TOP_LEFT, x, y);

    s_lbl_d_user = lv_label_create(s_scr_detail);
    lv_obj_set_width(s_lbl_d_user, SCR_W - 20);
    lv_label_set_long_mode(s_lbl_d_user, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_lbl_d_user, lv_color_hex(0xE8E8F0), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_d_user, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_lbl_d_user, LV_ALIGN_TOP_LEFT, x, y + 13);

    y += 42;
    lv_obj_t* l2 = lv_label_create(s_scr_detail);
    lv_label_set_text(l2, "password");
    lv_obj_set_style_text_color(l2, lv_color_hex(0x666677), LV_PART_MAIN);
    lv_obj_set_style_text_font(l2, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(l2, LV_ALIGN_TOP_LEFT, x, y);

    // the arrow types this credential into the paired host
    lv_obj_t* send = mk_button(s_scr_detail, LV_SYMBOL_RIGHT, SCR_W - 44, y - 2, 36, 26,
                               detail_type_cb, 0x66DD88);
    if (lv_obj_get_child(send, 0)) {
        lv_obj_set_style_text_font(lv_obj_get_child(send, 0), &lv_font_montserrat_12, LV_PART_MAIN);
    }

    s_lbl_d_pass = lv_label_create(s_scr_detail);
    lv_obj_set_width(s_lbl_d_pass, SCR_W - 20 - 44);
    lv_label_set_long_mode(s_lbl_d_pass, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_lbl_d_pass, lv_color_hex(0xE8E8F0), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_d_pass, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_lbl_d_pass, LV_ALIGN_TOP_LEFT, x, y + 13);

    y += 42;
    s_lbl_d_note = lv_label_create(s_scr_detail);
    lv_obj_set_width(s_lbl_d_note, SCR_W - 20);
    lv_label_set_long_mode(s_lbl_d_note, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_lbl_d_note, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_d_note, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_d_note, LV_ALIGN_TOP_LEFT, x, y);

    mk_button(s_scr_detail, LV_SYMBOL_EYE_OPEN " Reveal", 8, SCR_H - 36, 94, 30,
              detail_reveal_cb, 0x00E5FF);
    mk_button(s_scr_detail, LV_SYMBOL_EDIT " Edit", 112, SCR_H - 36, 92, 30,
              detail_edit_cb, 0xFFAA00);
    mk_button(s_scr_detail, LV_SYMBOL_TRASH " Delete", SCR_W - 110, SCR_H - 36, 102, 30,
              detail_delete_cb, 0xFF6666);
}

static void build_add(void) {
    s_scr_add = mk_screen();
    lv_obj_t* bar = mk_topbar(s_scr_add, "New entry", add_back_cb);
    // keep a handle on the title (child 0; child 1 is the back button) so the same
    // screen can serve both "New entry" and "Edit entry"
    s_lbl_add_title = lv_obj_get_child(bar, 0);
    if (s_lbl_add_title) Serial.printf("[UI] add-screen title handle %s\n",
                                       s_lbl_add_title ? "ok" : "missing");

    struct { const char* label; lv_event_cb_t cb; lv_obj_t** out; } rows[] = {
        { "Name",     add_name_cb, &s_lbl_add_name },
        { "Username", add_user_cb, &s_lbl_add_user },
        { "Password", add_pass_cb, &s_lbl_add_pass },
        { "Note",     add_note_cb, &s_lbl_add_note },
    };

    int y = TOP_H + 2;
    for (int i = 0; i < 4; i++) {
        mk_row(s_scr_add, y, rows[i].label, 0xE8E8F0, rows[i].out, rows[i].cb);
        y += ROW_H + 3;
    }

    mk_button(s_scr_add, LV_SYMBOL_SAVE "  Save", 8, SCR_H - 38, SCR_W - 16, 30,
              add_save_cb, 0x00E5FF);
}



// -----------------------------------------------------------------------------
// Vault settings: change the master password (re-encrypts) and lock
// -----------------------------------------------------------------------------
static void vsettings_msg(const char* msg) {
    if (s_lbl_vset) lv_label_set_text(s_lbl_vset, msg);
}

static void open_master_change_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    if (s_ta_newpass)  lv_textarea_set_text(s_ta_newpass, "");
    if (s_ta_newpass2) lv_textarea_set_text(s_ta_newpass2, "");
    vsettings_msg("the vault is re-encrypted with the new key");
    show_screen(s_scr_master);
}

static void master_save_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    const char* p1 = s_ta_newpass  ? lv_textarea_get_text(s_ta_newpass)  : "";
    const char* p2 = s_ta_newpass2 ? lv_textarea_get_text(s_ta_newpass2) : "";

    if (!p1 || strlen(p1) < VAULT_MASTER_MIN) {
        vsettings_msg("new password: at least 6 characters");
        return;
    }
    if (strcmp(p1, p2) != 0) {
        vsettings_msg("the two entries do not match");
        return;
    }
    if (!vault_change_master(p1)) {
        vsettings_msg("change failed: see the serial log");
        return;
    }

    if (s_ta_newpass)  lv_textarea_set_text(s_ta_newpass, "");
    if (s_ta_newpass2) lv_textarea_set_text(s_ta_newpass2, "");
    vsettings_msg("master password changed, vault re-encrypted");
    show_screen(s_scr_vsettings);
}

static void master_back_cb(lv_event_t* e) {
    (void)e;
    if (s_ta_newpass)  lv_textarea_set_text(s_ta_newpass, "");
    if (s_ta_newpass2) lv_textarea_set_text(s_ta_newpass2, "");
    show_screen(s_scr_vsettings);
}

static void build_master(void) {
    s_scr_master = mk_screen();
    mk_topbar(s_scr_master, "New master password", master_back_cb);

    lv_obj_t* l1 = lv_label_create(s_scr_master);
    lv_label_set_text(l1, "new password (min 6)");
    lv_obj_set_style_text_color(l1, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(l1, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(l1, LV_ALIGN_TOP_LEFT, 10, TOP_H + 4);

    s_ta_newpass = lv_textarea_create(s_scr_master);
    lv_obj_set_size(s_ta_newpass, SCR_W - 20, 32);
    lv_obj_align(s_ta_newpass, LV_ALIGN_TOP_MID, 0, TOP_H + 18);
    lv_textarea_set_one_line(s_ta_newpass, true);
    lv_textarea_set_password_mode(s_ta_newpass, true);
    lv_textarea_set_max_length(s_ta_newpass, 64);

    lv_obj_t* l2 = lv_label_create(s_scr_master);
    lv_label_set_text(l2, "repeat it");
    lv_obj_set_style_text_color(l2, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(l2, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(l2, LV_ALIGN_TOP_LEFT, 10, TOP_H + 54);

    s_ta_newpass2 = lv_textarea_create(s_scr_master);
    lv_obj_set_size(s_ta_newpass2, SCR_W - 20, 32);
    lv_obj_align(s_ta_newpass2, LV_ALIGN_TOP_MID, 0, TOP_H + 68);
    lv_textarea_set_one_line(s_ta_newpass2, true);
    lv_textarea_set_password_mode(s_ta_newpass2, true);
    lv_textarea_set_max_length(s_ta_newpass2, 64);

    lv_obj_t* kb = lv_keyboard_create(s_scr_master);
    lv_obj_set_size(kb, SCR_W, 120);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_ta_newpass);

    mk_button(s_scr_master, LV_SYMBOL_SAVE " Change", SCR_W - 108, 2, 104, TOP_H - 4,
              master_save_cb, 0x00E5FF);
}

static void vsettings_lock_cb(lv_event_t* e) {
    (void)e;
    vault_lock();
    refresh_list();
    refresh_status_texts();
    if (s_lbl_status) lv_label_set_text(s_lbl_status, "vault locked");
    show_screen(s_scr_status);
}

static void vsettings_back_cb(lv_event_t* e) {
    (void)e;
    show_screen(s_scr_list);
}

// -----------------------------------------------------------------------------
// PIN setup (vault settings -> Unlock PIN)
//
// The PIN is a convenience for the panel: it decrypts the vault keys, so it must
// live behind a slow KDF and is wiped after five wrong tries.
// -----------------------------------------------------------------------------
static void pin_msg(const char* msg) {
    if (s_lbl_pin_msg) lv_label_set_text(s_lbl_pin_msg, msg);
}

static void refresh_pin_setup(void) {
    if (!s_scr_pinset) return;

    bool on = vault_pin_enabled();
    pin_msg(on ? "Unlock PIN - change it" : "Unlock PIN");

    if (s_btn_pin_remove) {
        if (on) lv_obj_clear_flag(s_btn_pin_remove, LV_OBJ_FLAG_HIDDEN);
        else    lv_obj_add_flag(s_btn_pin_remove, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_ta_pin1) lv_textarea_set_text(s_ta_pin1, "");
    if (s_ta_pin2) lv_textarea_set_text(s_ta_pin2, "");
}

static void pin_setup_back_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    if (s_lbl_pin_row) {
        lv_label_set_text(s_lbl_pin_row, vault_pin_enabled() ? "6-digit PIN" : "not set");
    }
    show_screen(s_scr_vsettings);
}

static void pin_save_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();

    const char* p1 = s_ta_pin1 ? lv_textarea_get_text(s_ta_pin1) : "";
    const char* p2 = s_ta_pin2 ? lv_textarea_get_text(s_ta_pin2) : "";

    if ((int)strlen(p1) != VAULT_PIN_LEN) {
        pin_msg("the PIN must be 6 digits");
        return;
    }
    if (strcmp(p1, p2) != 0) {
        pin_msg("the two PINs do not match");
        return;
    }
    if (!vault_pin_set(p1)) {
        pin_msg(vault_last_error());
        return;
    }

    lv_textarea_set_text(s_ta_pin1, "");
    lv_textarea_set_text(s_ta_pin2, "");
    if (s_lbl_pin_row) lv_label_set_text(s_lbl_pin_row, "6-digit PIN");
    pin_msg("PIN saved - unlock with it from now on");
    Serial.println("[PIN] unlock PIN stored");
}

static void pin_remove_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    vault_pin_clear();
    if (s_lbl_pin_row) lv_label_set_text(s_lbl_pin_row, "not set");
    refresh_pin_setup();
    pin_msg("PIN removed - master password only");
}

static void build_pin_setup(void) {
    s_scr_pinset = mk_screen();
    lv_obj_t* bar = mk_topbar(s_scr_pinset, "Unlock PIN", pin_setup_back_cb);
    s_lbl_pin_msg = lv_obj_get_child(bar, 0);

    lv_obj_t* c1 = lv_label_create(s_scr_pinset);
    lv_label_set_text(c1, "6-digit PIN");
    lv_obj_set_style_text_color(c1, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(c1, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(c1, LV_ALIGN_TOP_LEFT, 10, TOP_H + 2);

    s_ta_pin1 = lv_textarea_create(s_scr_pinset);
    lv_obj_set_size(s_ta_pin1, SCR_W - 20, 30);
    lv_obj_align(s_ta_pin1, LV_ALIGN_TOP_MID, 0, TOP_H + 16);
    lv_textarea_set_one_line(s_ta_pin1, true);
    lv_textarea_set_password_mode(s_ta_pin1, true);
    lv_textarea_set_accepted_chars(s_ta_pin1, "0123456789");
    lv_textarea_set_max_length(s_ta_pin1, VAULT_PIN_LEN);
    lv_textarea_set_placeholder_text(s_ta_pin1, "PIN");

    lv_obj_t* c2 = lv_label_create(s_scr_pinset);
    lv_label_set_text(c2, "repeat it");
    lv_obj_set_style_text_color(c2, lv_color_hex(0x8888AA), LV_PART_MAIN);
    lv_obj_set_style_text_font(c2, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(c2, LV_ALIGN_TOP_LEFT, 10, TOP_H + 50);

    s_ta_pin2 = lv_textarea_create(s_scr_pinset);
    lv_obj_set_size(s_ta_pin2, SCR_W - 20, 30);
    lv_obj_align(s_ta_pin2, LV_ALIGN_TOP_MID, 0, TOP_H + 64);
    lv_textarea_set_one_line(s_ta_pin2, true);
    lv_textarea_set_password_mode(s_ta_pin2, true);
    lv_textarea_set_accepted_chars(s_ta_pin2, "0123456789");
    lv_textarea_set_max_length(s_ta_pin2, VAULT_PIN_LEN);
    lv_textarea_set_placeholder_text(s_ta_pin2, "repeat the PIN");

    s_btn_pin_remove = mk_button(s_scr_pinset, LV_SYMBOL_TRASH " Remove", SCR_W - 128,
                                 TOP_H + 96, 118, 24, pin_remove_cb, 0xFF6666);

    lv_obj_t* save = mk_button(s_scr_pinset, LV_SYMBOL_SAVE " Save PIN", 10,
                               TOP_H + 96, 150, 24, pin_save_cb, 0x00E5FF);

    lv_obj_t* kb = lv_keyboard_create(s_scr_pinset);
    lv_obj_set_size(kb, SCR_W, 92);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_NUMBER);
    lv_keyboard_set_textarea(kb, s_ta_pin1);

    lv_obj_add_event_cb(s_ta_pin1, [](lv_event_t* e) {
        lv_obj_t* kb2 = (lv_obj_t*)lv_event_get_user_data(e);
        lv_keyboard_set_textarea(kb2, s_ta_pin1);
    }, LV_EVENT_CLICKED, kb);
    lv_obj_add_event_cb(s_ta_pin2, [](lv_event_t* e) {
        lv_obj_t* kb2 = (lv_obj_t*)lv_event_get_user_data(e);
        lv_keyboard_set_textarea(kb2, s_ta_pin2);
    }, LV_EVENT_CLICKED, kb);

    (void)save;
    refresh_pin_setup();
}

static void open_pin_setup_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    refresh_pin_setup();
    show_screen(s_scr_pinset);
}

static void build_vsettings(void) {
    s_scr_vsettings = mk_screen();
    mk_topbar(s_scr_vsettings, "Vault settings", vsettings_back_cb);

    mk_row(s_scr_vsettings, TOP_H + 4, "Entries", 0xE8E8F0, &s_lbl_vset, NULL);

    // change master password
    lv_obj_t* b1 = mk_button(s_scr_vsettings, "", 8, TOP_H + 40, SCR_W - 16, 30,
                             open_master_change_cb, 0x00E5FF);
    lv_obj_t* t1 = lv_label_create(b1);
    lv_label_set_text(t1, LV_SYMBOL_KEYBOARD "  Change master password");
    lv_obj_set_style_text_font(t1, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(t1, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_center(t1);

    // unlock PIN: the row label shows the current state
    lv_obj_t* b2 = mk_button(s_scr_vsettings, "", 8, TOP_H + 74, SCR_W - 16, 30,
                             open_pin_setup_cb, 0x66DD88);
    lv_obj_t* t2 = lv_label_create(b2);
    lv_obj_align(t2, LV_ALIGN_LEFT_MID, 8, 0);
    lv_label_set_text(t2, LV_SYMBOL_EDIT "  Unlock PIN");
    lv_obj_set_style_text_font(t2, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(t2, lv_color_hex(0x66DD88), LV_PART_MAIN);

    s_lbl_pin_row = lv_label_create(b2);
    lv_label_set_text(s_lbl_pin_row, vault_pin_enabled() ? "6-digit PIN" : "not set");
    lv_obj_set_style_text_font(s_lbl_pin_row, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_pin_row, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
    lv_obj_align(s_lbl_pin_row, LV_ALIGN_RIGHT_MID, -8, 0);

    mk_button(s_scr_vsettings, LV_SYMBOL_CLOSE "  Lock vault", 8, TOP_H + 108, 150, 30,
              vsettings_lock_cb, 0xFF6666);

    lv_obj_t* hint = lv_label_create(s_scr_vsettings);
    lv_obj_set_width(hint, SCR_W - 16);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_label_set_text(hint,
        "A new master password re-encrypts the vault and clears the PIN. "
        "The PIN unlocks with 6 digits, so five wrong tries delete it.");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x666677), LV_PART_MAIN);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 8, -4);
}

// -----------------------------------------------------------------------------
// WiFi setup screen
// -----------------------------------------------------------------------------
static char s_ap_edit_ssid[WIFI_SSID_LEN];
static char s_ap_edit_pass[WIFI_PASS_LEN];

static void refresh_wifi_screen(void) {
    if (!s_scr_wifi) return;

    if (s_lbl_ap_ssid) lv_label_set_text(s_lbl_ap_ssid, wifi_ap_ssid());
    if (s_lbl_ap_pass) lv_label_set_text(s_lbl_ap_pass, wifi_ap_pass());

    if (s_lbl_mode) {
        if (wifi_is_ap_only()) {
            lv_label_set_text(s_lbl_mode, "AP only");
            lv_obj_set_style_text_color(s_lbl_mode, lv_color_hex(0xFFAA00), LV_PART_MAIN);
        } else if (wifi_state() == WIFI_STATE_STA) {
            lv_label_set_text(s_lbl_mode, "joined a network");
            lv_obj_set_style_text_color(s_lbl_mode, lv_color_hex(0x66DD88), LV_PART_MAIN);
        } else {
            lv_label_set_text(s_lbl_mode, "access point");
            lv_obj_set_style_text_color(s_lbl_mode, lv_color_hex(0x8888AA), LV_PART_MAIN);
        }
    }

    if (s_lbl_wifi_net) {
        char buf[96];
    if (wifi_state() == WIFI_STATE_STA) {
            snprintf(buf, sizeof(buf), "%s  -  %s", wifi_ssid(), wifi_ip());
        } else if (wifi_is_configured()) {
            snprintf(buf, sizeof(buf), "saved: %s (not connected)", wifi_ssid());
        } else {
            snprintf(buf, sizeof(buf), "no network saved");
        }
        lv_label_set_text(s_lbl_wifi_net, buf);
    }
}

// ---- AP credential editing ----
static void ap_cred_done(void) {
    if (!wifi_set_ap_credentials(s_ap_edit_ssid, s_ap_edit_pass)) {
        if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "AP password needs 8+ characters");
    } else {
        if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "access point updated");
    }
    refresh_wifi_screen();
    refresh_status_texts();
}

static void ap_ssid_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    strncpy(s_ap_edit_ssid, wifi_ap_ssid(), sizeof(s_ap_edit_ssid) - 1);
    strncpy(s_ap_edit_pass, wifi_ap_pass(), sizeof(s_ap_edit_pass) - 1);
    open_modal("Access point name", s_ap_edit_ssid, sizeof(s_ap_edit_ssid), false, ap_cred_done);
}

static void ap_pass_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    strncpy(s_ap_edit_ssid, wifi_ap_ssid(), sizeof(s_ap_edit_ssid) - 1);
    strncpy(s_ap_edit_pass, wifi_ap_pass(), sizeof(s_ap_edit_pass) - 1);
    open_modal("Access point password (8+)", s_ap_edit_pass, sizeof(s_ap_edit_pass), false, ap_cred_done);
}

// ---- mode toggle ----
static void mode_toggle_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    if (s_wifi_job_busy) return;

    s_wifi_job = wifi_is_ap_only() ? 3 : 2;   // loop() spawns the worker
    s_wifi_job_done = false;
    if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "switching network mode...");
}

// ---- joining a network ----
static void join_run(const char* ssid, const char* pass) {
    Serial.printf("[UI] joining '%s'\n", ssid);
    bool ok = wifi_join(ssid, pass);
    s_wifi_job_ok = ok;
    s_wifi_job_busy = false;
    s_wifi_job_done = true;
}

static void join_password_done(void) {
    // never associate from the LVGL task: hand it to the worker in loop()
    if (s_wifi_job_busy) return;
    s_wifi_job = 1;
    s_wifi_job_done = false;
}

static void scan_pick_cb(lv_event_t* e) {
    const char* ssid = (const char*)lv_event_get_user_data(e);
    if (ssid) {
        strncpy(s_join_ssid, ssid, sizeof(s_join_ssid) - 1);
        s_join_ssid[sizeof(s_join_ssid) - 1] = '\0';
    }
    if (s_scan_modal) {
        lv_obj_del_async(s_scan_modal);
        s_scan_modal = nullptr;
    }
    s_join_pass[0] = '\0';
    open_modal("WiFi password", s_join_pass, sizeof(s_join_pass), false, join_password_done);
}

static void scan_cancel_cb(lv_event_t* e) {
    (void)e;
    if (s_scan_modal) {
        lv_obj_del_async(s_scan_modal);
        s_scan_modal = nullptr;
    }
}

static void build_scan_modal(void) {
    if (s_scan_modal) {
        lv_obj_del_async(s_scan_modal);
        s_scan_modal = nullptr;
    }

    s_scan_modal = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_scan_modal, SCR_W, SCR_H);
    lv_obj_set_pos(s_scan_modal, 0, 0);
    lv_obj_set_style_bg_color(s_scan_modal, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_scan_modal, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_scan_modal, 4, LV_PART_MAIN);
    lv_obj_clear_flag(s_scan_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* hd = lv_label_create(s_scan_modal);
    lv_label_set_text_fmt(hd, "networks (%d)", s_scan_count);
    lv_obj_set_style_text_color(hd, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(hd, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(hd, LV_ALIGN_TOP_LEFT, 4, 0);

    lv_obj_t* list = lv_list_create(s_scan_modal);
    lv_obj_set_size(list, SCR_W - 8, SCR_H - 26);
    lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x101014), LV_PART_MAIN);
    lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);

    lv_obj_t* cancel = lv_list_add_btn(list, LV_SYMBOL_CLOSE, " cancel");
    lv_obj_add_event_cb(cancel, scan_cancel_cb, LV_EVENT_CLICKED, NULL);

    if (s_scan_count == 0) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_WARNING, " no networks found");
        lv_obj_set_style_text_color(b, lv_color_hex(0xFFAA00), LV_PART_MAIN);
        return;
    }

    for (int i = 0; i < s_scan_count; i++) {
        lv_obj_t* b = lv_list_add_btn(list, LV_SYMBOL_WIFI, s_scan_ssids[i]);
        lv_obj_set_style_text_font(b, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_add_event_cb(b, scan_pick_cb, LV_EVENT_CLICKED, (void*)s_scan_ssids[i]);
    }
}

static void join_network_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    if (s_scan_request) return;

    s_scan_request = true;
    s_scan_ready = false;
    if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "scanning for networks...");
}

static void forget_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    wifi_forget();
    if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "saved network forgotten");
    refresh_wifi_screen();
    refresh_status_texts();
}

static void wifi_back_cb(lv_event_t* e) {
    (void)e;
    s_last_touch = millis();
    if (radio_is_wifi()) {
        web_ui_begin();      // management UI on port 80, both AP and station mode
    }

    refresh_status_texts();
    show_screen(s_scr_status);
}

static void build_wifi(void) {
    s_scr_wifi = mk_screen();
    mk_topbar(s_scr_wifi, "WiFi setup", wifi_back_cb);

    struct { const char* cap; lv_event_cb_t cb; lv_obj_t** out; uint32_t colour; } rows[] = {
        { "AP name",     ap_ssid_cb,         &s_lbl_ap_ssid,  0x00E5FF },
        { "AP password", ap_pass_cb,         &s_lbl_ap_pass,  0x00E5FF },
        { "AP mode",     mode_toggle_cb,     &s_lbl_mode,     0xFFAA00 },
        { "Join network", join_network_cb,   &s_lbl_wifi_net, 0x66DD88 },
    };

    int y = TOP_H + 4;
    for (int i = 0; i < 4; i++) {
        mk_row(s_scr_wifi, y, rows[i].cap, rows[i].colour, rows[i].out, rows[i].cb);
        y += ROW_H + 4;
    }

    mk_button(s_scr_wifi, LV_SYMBOL_TRASH "  Forget network", 8, y + 2, 150, 28,
              forget_cb, 0xFF6666);

    s_lbl_wifi_msg = lv_label_create(s_scr_wifi);
    lv_label_set_text_fmt(s_lbl_wifi_msg, "AP: %s  -  %s", wifi_ap_ssid(), wifi_ap_url());
    lv_obj_set_width(s_lbl_wifi_msg, SCR_W - 16);
    lv_label_set_long_mode(s_lbl_wifi_msg, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(s_lbl_wifi_msg, lv_color_hex(0x666677), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_wifi_msg, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_wifi_msg, LV_ALIGN_BOTTOM_LEFT, 8, -4);

    refresh_wifi_screen();
}

// -----------------------------------------------------------------------------
// setup / loop
// -----------------------------------------------------------------------------
// Heap accounting at boot: the WiFi stack needs ~90 KB in one go, so it helps to
// see which stage is holding what.
static void mem_log(const char* tag) {
    Serial.printf("[MEM] %-24s free %6u  largest %6u\n", tag,
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

static void mem_log(const char* tag);

static void lvgl_init(void) {
    tft.init();
    tft.setRotation(LCD_ROTATION);
    tft.setBrightness(255);
    Serial.printf("[TFT] %dx%d\n", tft.width(), tft.height());

    lv_init();

    // LV_TICK_CUSTOM uses millis() (see lv_conf.h), so no tick task is needed

    // 10 lines per buffer instead of 20: the WiFi stack needs ~90 KB when it comes
    // up, so every KB held here is a KB the join cannot use. 6.4 KB per buffer
    // still flushes in 10-line stripes, which is fine over SPI at 55 MHz.
    lv_color_t* b1 = (lv_color_t*)heap_caps_malloc(SCR_W * 10 * sizeof(lv_color_t), MALLOC_CAP_DMA);
    lv_color_t* b2 = (lv_color_t*)heap_caps_malloc(SCR_W * 10 * sizeof(lv_color_t), MALLOC_CAP_DMA);
    static lv_disp_draw_buf_t draw_buf;
    lv_disp_draw_buf_init(&draw_buf, b1, b2, SCR_W * 10);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res  = SCR_W;
    disp_drv.ver_res  = SCR_H;
    disp_drv.flush_cb = disp_flush_cb;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type    = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touch_read_cb;
    lv_indev_drv_register(&indev_drv);
}

void setup(void) {
    Serial.begin(115200);
    delay(200);
    Serial.println();
    Serial.println("=== CYD password vault ===");

    // which radio this boot uses: WiFi (web UI) or Bluetooth (HID keyboard)
    radio_load();
    mem_log("boot");

    // In WiFi mode Bluetooth is never initialised, but the ESP32 still reserves
    // ~80 KB of DRAM for the BT controller because the library is linked in. That
    // reservation is what made the heap look so small; hand it back before WiFi
    // takes its share (BLE mode never runs this, so it keeps its reservation).
    if (radio_is_wifi()) {
        uint32_t before = ESP.getFreeHeap();
        esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);
        Serial.printf("[MEM] Bluetooth reservation released: +%u bytes\n",
                      (unsigned)(ESP.getFreeHeap() - before));
        mem_log("after BT release");
    }

    // Bring the WiFi driver up while the heap is still one large block. It wants
    // ~90 KB contiguous; allocating that after the SD driver, LVGL and the screens
    // have scattered the heap is how a join ends up failing with plenty of bytes
    // free but no single block big enough.
    if (radio_is_wifi()) {
        WiFi.persistent(false);
        WiFi.mode(WIFI_STA);
        mem_log("after WiFi.mode(STA)");
    }

    // ---- storage ----
    // Display and touch buses are owned by LovyanGFX, so bring it up first and let
    // the SD driver have its own SPI instance afterwards.


    // ---- UI ----
    touch_soft_begin();      // before the SD card takes VSPI
    lvgl_init();
    mem_log("after lvgl_init");

    if (!vault_storage_begin()) {
        Serial.println("[BOOT] no SD card: the vault is unavailable until one is inserted");
    }
    mem_log("after SD mount");

    build_status();
    build_unlock();
    build_list();
    build_detail();
    build_add();
    build_wifi();
    build_vsettings();
    build_pin_setup();
    build_master();

    refresh_status_texts();
    show_screen(s_scr_status);

    s_last_touch = millis();
    Serial.println("[UI] ready");
    mem_log("after screens");
    {
        lv_mem_monitor_t mon;
        lv_mem_monitor(&mon);
        Serial.printf("[MEM] lvgl pool: %u%% used, %u free, peak %u of %u\n",
                      (unsigned)mon.used_pct, (unsigned)mon.free_size,
                      (unsigned)mon.max_used, (unsigned)LV_MEM_SIZE);
    }

    // A full NVS silently drops settings (the PHY driver complains with 0x1105),
    // and that is where the radio mode, AP credentials and WiFi details live.
    {
        nvs_stats_t st;
        if (nvs_get_stats(NULL, &st) == ESP_OK) {
            Serial.printf("[NVS] %u used, %u free, %u entries (%u namespaces)\n",
                          (unsigned)st.used_entries, (unsigned)st.free_entries,
                          (unsigned)st.total_entries, (unsigned)st.namespace_count);
            if (st.free_entries < 20) {
                Serial.println("[NVS] WARNING: almost full - settings may fail to save");
            }
        }
    }

    // Exactly one radio: BLE and WiFi share the radio and the heap on the ESP32,
    // so only the mode stored in NVS is started (see include/radio.h).
    if (radio_is_wifi()) {
        web_ui_begin();      // management UI on port 80, both AP and station mode
        mem_log("after web_ui_begin");

        // associate on core 0: three attempts can take 20+ s, which must not freeze LVGL
        xTaskCreatePinnedToCore([](void*) {
            wifi_begin();
            Serial.printf("[BOOT] wifi state: %s\n", wifi_state_text());
            vTaskDelete(nullptr);
        }, "wifi", 8192, nullptr, 1, nullptr, 0);

        Serial.println("[RADIO] WiFi mode: web UI on, Bluetooth off");
    } else {
        // Same suffix scheme as the access point, but read from the MAC: in this
        // mode WiFi is never started, so its NVS-cached name is not loaded yet.
        char bt_name[24];
        snprintf(bt_name, sizeof(bt_name), "CYD-Vault-%04X",
                 (unsigned)(ESP.getEfuseMac() & 0xFFFF));

        ble_kbd_begin(bt_name);
        Serial.println("[RADIO] Bluetooth mode: HID keyboard on, WiFi off");
    }
}

void loop(void) {
    lv_timer_handler();
    wifi_loop();
    web_ui_loop();

    // refresh the Bluetooth state line twice a second, only while it is on screen
    static uint32_t bt_tick = 0;
    if (lv_scr_act() == s_scr_status && millis() - bt_tick > 500) {
        bt_tick = millis();
        refresh_bt_status();
    }

    // scan for networks (blocking, so it runs here with the result applied after)
    if (s_scan_request && !s_wifi_job_busy) {
        s_scan_request = false;
        s_scan_count = wifi_scan(s_scan_ssids, 16);
        s_scan_ready = true;
    }

    if (s_scan_ready) {
        s_scan_ready = false;
        if (s_scan_count > 0) build_scan_modal();
        else if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "no networks found");
    }

    // join / mode switching on core 0: association can take 20+ s.
    // NOTE: this must be guarded by s_wifi_job_done as well, otherwise the worker
    // is re-spawned on the next iteration (before the completion handler clears the
    // request) and several joins fight over the radio until the heap runs out:
    //   E wifi:create wifi task: failed to create task
    if (s_wifi_job != 0 && !s_wifi_job_busy && !s_wifi_job_done) {
        s_wifi_job_busy = true;
        if (s_lbl_wifi_msg) lv_label_set_text(s_lbl_wifi_msg, "connecting...");
        s_scan_request = false;
        s_scan_ready = false;

        if (xTaskCreatePinnedToCore([](void*) {
                if (s_wifi_job == 1)      join_run(s_join_ssid, s_join_pass);
                else if (s_wifi_job == 2) {
                    s_wifi_job_ok = wifi_set_ap_only(true);
                    s_wifi_job_busy = false;
                    s_wifi_job_done = true;
                } else if (s_wifi_job == 3) {
                    s_wifi_job_ok = wifi_set_ap_only(false);
                    s_wifi_job_busy = false;
                    s_wifi_job_done = true;
                }
                vTaskDelete(nullptr);
            }, "wifijob", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
            Serial.println("[WIFI] job task create failed (out of memory)");
            s_wifi_job_busy = false;
            s_wifi_job = 0;
        }
    }

    if (s_wifi_job_done) {
        s_wifi_job_done = false;
        s_wifi_job = 0;
        refresh_wifi_screen();
        refresh_status_texts();

        if (s_lbl_wifi_msg) {
            lv_label_set_text_fmt(s_lbl_wifi_msg, "%s  (IP %s)",
                                  s_wifi_job_ok ? "connected" : "not connected",
                                  wifi_state() == WIFI_STATE_STA ? wifi_ip() : "-");
        }
        if (s_wifi_job_ok) show_screen(s_scr_status);
    }

    // auto-lock: the vault closes itself when nobody touches the screen *or* uses
    // the web interface (both call vault_touch())
    if (vault_is_unlocked()) {
        static uint32_t last_check = 0;
        if (millis() - last_check > 1000) {
            last_check = millis();
            if (vault_idle_ms() > VAULT_AUTOLOCK_MS) {
                Serial.println("[UI] auto-lock");
                vault_lock();
                refresh_list();
                refresh_status_texts();
                if (s_lbl_status) lv_label_set_text(s_lbl_status, "auto-locked");
                show_screen(s_scr_status);
            }
        }
    }

    // keep the status screen honest while the network changes
    static uint32_t last_refresh = 0;
    if (millis() - last_refresh > 4000) {
        last_refresh = millis();
        if (!lv_obj_has_flag(s_scr_status, LV_OBJ_FLAG_HIDDEN)) refresh_status_texts();
    }

    delay(5);
}

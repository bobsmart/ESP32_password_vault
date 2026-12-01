#include <Arduino.h>
#include <lvgl.h>
#include <esp_heap_caps.h>

#include "pin_config.h"
#include "LGFX_CYD.h"

// =============================================================================
// Cheap Yellow Display — bring-up / hardware verification firmware
//   * ILI9341 240x320 on SPI2
//   * XPT2046 resistive touch on SPI3
//   * LVGL 8 test UI + live touch readout (for calibration)
// =============================================================================

static LGFX_CYD tft;

#define LV_BUF_PIXELS (LCD_WIDTH * 20)   // 20 lines, double buffered
static lv_disp_draw_buf_t s_draw_buf;
static lv_color_t* s_buf1 = nullptr;
static lv_color_t* s_buf2 = nullptr;

static lv_obj_t* s_lbl_touch = nullptr;
static lv_obj_t* s_lbl_click = nullptr;

// -----------------------------------------------------------------------------
// LVGL glue
// -----------------------------------------------------------------------------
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
    bool pressed = tft.getTouch(&x, &y);

    if (pressed) {
        data->state = LV_INDEV_STATE_PR;
        data->point.x = x;
        data->point.y = y;

        if (s_lbl_touch) {
            lv_label_set_text_fmt(s_lbl_touch, "touch: %4u , %4u", x, y);
        }
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

// -----------------------------------------------------------------------------
// Demo UI
// -----------------------------------------------------------------------------
static void btn_cb(lv_event_t* e) {
    const char* name = (const char*)lv_event_get_user_data(e);
    if (s_lbl_click) {
        lv_label_set_text_fmt(s_lbl_click, "last press: %s", name ? name : "?");
    }
    Serial.printf("[UI] button pressed: %s\n", name ? name : "?");
}

static void build_ui(void) {
    lv_obj_t* scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x101014), LV_PART_MAIN);

    // Header
    lv_obj_t* title = lv_label_create(scr);
    lv_label_set_text(title, "CYD  ESP32-2432S028R");
    lv_obj_set_style_text_color(title, lv_color_hex(0x00E5FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    // Live touch coordinate readout (use this to tune XPT2046 x_min/max)
    s_lbl_touch = lv_label_create(scr);
    lv_label_set_text(s_lbl_touch, "touch: ---- , ----");
    lv_obj_set_style_text_color(s_lbl_touch, lv_color_hex(0xAAAAAA), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_touch, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_touch, LV_ALIGN_TOP_MID, 0, 30);

    s_lbl_click = lv_label_create(scr);
    lv_label_set_text(s_lbl_click, "last press: none");
    lv_obj_set_style_text_color(s_lbl_click, lv_color_hex(0x777777), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_lbl_click, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(s_lbl_click, LV_ALIGN_TOP_MID, 0, 48);

    // Buttons
    const char* names[3] = { "One", "Two", "Three" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t* b = lv_btn_create(scr);
        lv_obj_set_size(b, 88, 46);
        lv_obj_align(b, LV_ALIGN_TOP_LEFT, 12 + i * 100, 74);
        lv_obj_set_style_radius(b, 10, LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x1E1E2A), LV_PART_MAIN);
        lv_obj_set_style_border_color(b, lv_color_hex(0x00E5FF), LV_PART_MAIN);
        lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
        lv_obj_add_event_cb(b, btn_cb, LV_EVENT_CLICKED, (void*)names[i]);

        lv_obj_t* l = lv_label_create(b);
        lv_label_set_text(l, names[i]);
        lv_obj_set_style_text_color(l, lv_color_hex(0xE8E8F0), LV_PART_MAIN);
        lv_obj_center(l);
    }

    // Colour bars — verifies panel colour order / inversion
    const uint32_t colours[6] = { 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0x00FFFF, 0xFF00FF };
    for (int i = 0; i < 6; i++) {
        lv_obj_t* bar = lv_obj_create(scr);
        lv_obj_set_size(bar, 50, 22);
        lv_obj_align(bar, LV_ALIGN_TOP_LEFT, 12 + i * 50, 134);
        lv_obj_set_style_bg_color(bar, lv_color_hex(colours[i]), LV_PART_MAIN);
        lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
    }

    lv_obj_t* note = lv_label_create(scr);
    lv_label_set_text(note,
        "red green blue yellow cyan magenta\n"
        "If order differs, flip rgb_order in LGFX_CYD.h");
    lv_obj_set_style_text_color(note, lv_color_hex(0x888899), LV_PART_MAIN);
    lv_obj_set_style_text_font(note, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(note, LV_ALIGN_TOP_MID, 0, 162);

    // Memory / build info
    lv_obj_t* info = lv_label_create(scr);
    lv_label_set_text_fmt(info, "free heap %u KB   build %s %s",
                          (unsigned)(ESP.getFreeHeap() / 1024), __DATE__, __TIME__);
    lv_obj_set_style_text_color(info, lv_color_hex(0x666677), LV_PART_MAIN);
    lv_obj_set_style_text_font(info, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(info, LV_ALIGN_BOTTOM_MID, 0, -6);
}

// -----------------------------------------------------------------------------
void setup() {
    Serial.begin(115200);
    delay(400);

    Serial.println("\n==============================================");
    Serial.println("  CYD bring-up  ·  ESP32-2432S028R");
    Serial.println("==============================================");

    Serial.printf("[SYS] CPU %lu MHz | flash %lu MB | heap %u KB | PSRAM %u KB\n",
                  (unsigned long)getCpuFrequencyMhz(),
                  (unsigned long)(ESP.getFlashChipSize() / (1024 * 1024)),
                  (unsigned)(ESP.getFreeHeap() / 1024),
                  (unsigned)(ESP.getPsramSize() / 1024));

    // RGB LED off (active LOW on most CYD builds)
    pinMode(PIN_RGB_LED_R, OUTPUT);
    pinMode(PIN_RGB_LED_G, OUTPUT);
    pinMode(PIN_RGB_LED_B, OUTPUT);
    digitalWrite(PIN_RGB_LED_R, HIGH);
    digitalWrite(PIN_RGB_LED_G, HIGH);
    digitalWrite(PIN_RGB_LED_B, HIGH);

    // Display
    tft.init();
    tft.setRotation(1);            // landscape 320x240
    tft.setBrightness(200);
    tft.fillScreen(TFT_BLACK);
    Serial.printf("[TFT] ILI9341 %ldx%ld\n", (long)tft.width(), (long)tft.height());

    // Touch sanity check
    Serial.printf("[TOUCH] XPT2046 cs=%d irq=%d\n", TOUCH_PIN_CS, TOUCH_PIN_IRQ);

    // LVGL
    lv_init();

    s_buf1 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t),
                                           MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_buf2 = (lv_color_t*)heap_caps_malloc(LV_BUF_PIXELS * sizeof(lv_color_t),
                                           MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_buf1) {
        Serial.println("[LVGL] draw buffer allocation failed!");
        return;
    }
    lv_disp_draw_buf_init(&s_draw_buf, s_buf1, s_buf2, LV_BUF_PIXELS);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res  = tft.width();
    disp_drv.ver_res  = tft.height();
    disp_drv.flush_cb = disp_flush_cb;
    disp_drv.draw_buf = &s_draw_buf;
    lv_disp_drv_register(&disp_drv);

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type    = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touch_read_cb;
    lv_indev_drv_register(&indev_drv);

    build_ui();
    Serial.println("[UI] ready");
}

void loop() {
    lv_timer_handler();
    delay(5);
}

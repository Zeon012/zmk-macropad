/*
 * TV remote status screen for the nice!view, drawn in the panel's native
 * 160x68 landscape so it reads the right way in the Sony shell's label window
 * (the stock nice!view widget is portrait and shows sideways there).
 *
 *   +------------------------------------------------+
 *   | Wired / BT 1 (state)               USB or [AA]  |
 *   |------------------------------------------------|
 *   | TV                                             |  big mode name
 *   | Samsung TV                                     |  code set, or "Keyboard"
 *   +------------------------------------------------+
 *
 * After CONFIG_TVREMOTE_SCREEN_IDLE_S seconds without a key press or mode
 * change it shows the idle picture instead: the code set's logo if the app
 * uploaded one (ir_logo.c), else the code set's name big, or a keyboard in the
 * VIDEO (Bluetooth) mode. The next key press brings the status back.
 *
 * Everything is drawn on one canvas, so CONFIG_TVREMOTE_SCREEN_FLIP can turn
 * the finished picture 180 degrees if the panel sits upside down.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include <lvgl.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/display.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/keymap.h>
#include <zmk/usb.h>

#if IS_ENABLED(CONFIG_MACROPAD_IR)
#include "ir/ir.h"
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define SCR_W 160
#define SCR_H 68
#define FMT LV_COLOR_FORMAT_L8 /* smallest format lv_draw_sw_rotate handles */
#define BUF_SIZE LV_CANVAS_BUF_SIZE(SCR_W, SCR_H, LV_COLOR_FORMAT_GET_BPP(FMT), LV_DRAW_BUF_STRIDE_ALIGN)

#define BG lv_color_white()
#define FG lv_color_black()

static lv_obj_t *canvas;
static uint8_t cbuf[BUF_SIZE] __aligned(4);
#if IS_ENABLED(CONFIG_TVREMOTE_SCREEN_FLIP)
static uint8_t cbuf_copy[BUF_SIZE] __aligned(4);
#endif

static struct {
    uint8_t battery;
    bool usb_powered;
    struct zmk_endpoint_instance endpoint;
    int profile;
    bool profile_connected;
    bool profile_bonded;
    zmk_keymap_layer_index_t layer;
} st;

/* True while the idle picture is up. Set and cleared on the display work queue. */
static bool idle_shown;

/* ---- drawing helpers ---- */

static void draw_rect(lv_layer_t *layer, int x, int y, int w, int h, lv_color_t color) {
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = color;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &dsc, &a);
}

static void draw_text(lv_layer_t *layer, int x, int y, int w, const lv_font_t *font,
                      lv_text_align_t align, const char *txt) {
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.color = FG;
    dsc.font = font;
    dsc.align = align;
    dsc.text = txt;
    lv_area_t a = {x, y, x + w - 1, y + lv_font_get_line_height(font) - 1};
    lv_draw_label(layer, &dsc, &a);
}

/* ---- what to show ---- */

static const char *mode_name(void) {
    const char *name = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(st.layer));
    return (name && name[0]) ? name : "TV";
}

/* The code set the current mode sends from, or -1 in the Bluetooth mode. */
static int mode_slot(void) {
#if IS_ENABLED(CONFIG_TVREMOTE_MODE_SWITCH)
    if (st.layer == CONFIG_TVREMOTE_LAYER_VIDEO) {
        return -1;
    }
    return st.layer == CONFIG_TVREMOTE_LAYER_DVD ? 1 : 0;
#else
    return -1;
#endif
}

static const char *set_name(void) {
#if IS_ENABLED(CONFIG_TVREMOTE_MODE_SWITCH)
    if (mode_slot() < 0) {
        return "Bluetooth keyboard";
    }
#if IS_ENABLED(CONFIG_MACROPAD_IR)
    const struct ir_set *set = ir_set_get(mode_slot());
    if (set && set->name[0]) {
        return set->name;
    }
#endif
#endif
    return "";
}

static void output_text(char *buf, size_t len) {
    if (st.endpoint.transport == ZMK_TRANSPORT_USB) {
        snprintf(buf, len, "Wired");
        return;
    }
    const char *state = !st.profile_bonded       ? "pair"
                        : st.profile_connected ? ""
                                               : "...";
    snprintf(buf, len, LV_SYMBOL_BLUETOOTH " %d %s", st.profile + 1, state);
}

/* Text centred in a box, in the big font if it fits on one line, else the small one. */
static void draw_centred(lv_layer_t *layer, int y_mid, const char *txt) {
    const lv_font_t *font = &lv_font_montserrat_28;
    lv_point_t size;
    lv_text_get_size(&size, txt, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (size.x > SCR_W - 4) {
        font = &lv_font_montserrat_14;
    }
    draw_text(layer, 2, y_mid - lv_font_get_line_height(font) / 2, SCR_W - 4, font, LV_TEXT_ALIGN_CENTER, txt);
}

/* The idle picture. Returns the logo to copy in after the layer is finished, or NULL. */
static const uint8_t *draw_idle(lv_layer_t *layer) {
    int slot = mode_slot();
    if (slot < 0) {
        char out[24];
        output_text(out, sizeof(out));
        draw_centred(layer, 24, LV_SYMBOL_KEYBOARD);
        draw_text(layer, 2, 46, SCR_W - 4, &lv_font_montserrat_14, LV_TEXT_ALIGN_CENTER, out);
        return NULL;
    }
#if IS_ENABLED(CONFIG_MACROPAD_IR)
    const uint8_t *logo = ir_logo_get(slot);
    if (logo) {
        return logo;
    }
#endif
    draw_centred(layer, SCR_H / 2, set_name()[0] ? set_name() : mode_name());
    return NULL;
}

/* Copies a 1-bit logo (ir.h format) onto the 8-bit canvas. */
static void blit_logo(const uint8_t *bits) {
#if IS_ENABLED(CONFIG_MACROPAD_IR)
    uint32_t stride = lv_draw_buf_width_to_stride(SCR_W, FMT);
    for (int y = 0; y < SCR_H && y < IR_LOGO_H; y++) {
        for (int x = 0; x < SCR_W && x < IR_LOGO_W; x++) {
            bool black = bits[y * (IR_LOGO_W / 8) + x / 8] & (0x80 >> (x % 8));
            cbuf[y * stride + x] = black ? 0x00 : 0xff;
        }
    }
#endif
}

static void redraw(void) {
    if (!canvas) {
        return;
    }
    lv_canvas_fill_bg(canvas, BG, LV_OPA_COVER);

    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);

    if (idle_shown) {
        const uint8_t *logo = draw_idle(&layer);
        lv_canvas_finish_layer(canvas, &layer);
        if (logo) {
            blit_logo(logo);
        }
        goto done;
    }

    /* Top row: Bluetooth / wired output on the left, power source on the right. */
    char out[24];
    output_text(out, sizeof(out));
    draw_text(&layer, 1, 0, 100, &lv_font_montserrat_14, LV_TEXT_ALIGN_LEFT, out);

    if (st.usb_powered) {
        draw_text(&layer, 100, 0, 59, &lv_font_montserrat_14, LV_TEXT_ALIGN_RIGHT,
                  LV_SYMBOL_USB " USB");
    } else {
        /* An AA cell: outline with a nub on the right and "AA" inside. The
         * LiPo percentage ZMK reports means nothing for two alkaline AAs. */
        draw_rect(&layer, 128, 1, 28, 15, FG);
        draw_rect(&layer, 129, 2, 26, 13, BG);
        draw_rect(&layer, 156, 5, 3, 7, FG);
        draw_text(&layer, 129, 0, 26, &lv_font_montserrat_14, LV_TEXT_ALIGN_CENTER, "AA");
    }

    draw_rect(&layer, 0, 17, SCR_W, 1, FG);

    /* Mode, big, then the code set under it. */
    draw_text(&layer, 1, 19, SCR_W - 2, &lv_font_montserrat_28, LV_TEXT_ALIGN_LEFT, mode_name());
    draw_text(&layer, 1, 51, SCR_W - 2, &lv_font_montserrat_14, LV_TEXT_ALIGN_LEFT, set_name());

    lv_canvas_finish_layer(canvas, &layer);

done:
#if IS_ENABLED(CONFIG_TVREMOTE_SCREEN_FLIP)
    {
        uint32_t stride = lv_draw_buf_width_to_stride(SCR_W, FMT);
        memcpy(cbuf_copy, cbuf, sizeof(cbuf_copy));
        lv_draw_sw_rotate(cbuf_copy, cbuf, SCR_W, SCR_H, stride, stride, LV_DISPLAY_ROTATION_180, FMT);
    }
#endif
    lv_obj_invalidate(canvas);
}

/* ---- idle picture: shown after a quiet spell, gone at the next key press ---- */

static void idle_show(struct k_work *work) {
    idle_shown = true;
    redraw();
}

static void idle_hide(struct k_work *work) {
    if (idle_shown) {
        idle_shown = false;
        redraw();
    }
}

static K_WORK_DELAYABLE_DEFINE(idle_work, idle_show);
static K_WORK_DEFINE(wake_work, idle_hide);

/* Any key press or mode change: back to the status screen, and start the quiet spell again. */
static void idle_restart(void) {
    if (!zmk_display_is_initialized()) {
        return;
    }
    k_work_submit_to_queue(zmk_display_work_q(), &wake_work);
    if (CONFIG_TVREMOTE_SCREEN_IDLE_S > 0) {
        k_work_reschedule_for_queue(zmk_display_work_q(), &idle_work, K_SECONDS(CONFIG_TVREMOTE_SCREEN_IDLE_S));
    }
}

static int tvscreen_activity_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (ev && ev->state) {
        idle_restart();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(tvscreen_activity, tvscreen_activity_listener);
ZMK_SUBSCRIPTION(tvscreen_activity, zmk_position_state_changed);

/* ---- ZMK events (handled on the display work queue) ---- */

struct battery_state {
    uint8_t level;
    bool usb;
};

static void battery_cb(struct battery_state s) {
    st.battery = s.level;
    st.usb_powered = s.usb;
    redraw();
}

static struct battery_state battery_get(const zmk_event_t *eh) {
    const struct zmk_battery_state_changed *ev = as_zmk_battery_state_changed(eh);
    return (struct battery_state){
        .level = ev ? ev->state_of_charge : zmk_battery_state_of_charge(),
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
        .usb = zmk_usb_is_powered(),
#endif
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(tvscreen_battery, struct battery_state, battery_cb, battery_get)
ZMK_SUBSCRIPTION(tvscreen_battery, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(tvscreen_battery, zmk_usb_conn_state_changed);
#endif

struct output_state {
    struct zmk_endpoint_instance endpoint;
    int profile;
    bool connected;
    bool bonded;
};

static void output_cb(struct output_state s) {
    st.endpoint = s.endpoint;
    st.profile = s.profile;
    st.profile_connected = s.connected;
    st.profile_bonded = s.bonded;
    redraw();
}

static struct output_state output_get(const zmk_event_t *eh) {
    return (struct output_state){
        .endpoint = zmk_endpoint_get_selected(),
#if IS_ENABLED(CONFIG_ZMK_BLE)
        .profile = zmk_ble_active_profile_index(),
        .connected = zmk_ble_active_profile_is_connected(),
        .bonded = !zmk_ble_active_profile_is_open(),
#endif
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(tvscreen_output, struct output_state, output_cb, output_get)
ZMK_SUBSCRIPTION(tvscreen_output, zmk_endpoint_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(tvscreen_output, zmk_usb_conn_state_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(tvscreen_output, zmk_ble_active_profile_changed);
#endif

struct layer_state {
    zmk_keymap_layer_index_t index;
};

static void layer_cb(struct layer_state s) {
    bool changed = s.index != st.layer;
    st.layer = s.index;
    redraw();
    if (changed) {
        idle_restart();
    }
}

static struct layer_state layer_get(const zmk_event_t *eh) {
    return (struct layer_state){.index = zmk_keymap_highest_layer_active()};
}

ZMK_DISPLAY_WIDGET_LISTENER(tvscreen_layer, struct layer_state, layer_cb, layer_get)
ZMK_SUBSCRIPTION(tvscreen_layer, zmk_layer_state_changed);

/* Redraw after a code set is renamed or replaced (ir_ble.c). */
void tvremote_screen_refresh(void) {
    if (zmk_display_is_initialized()) {
        k_work_submit_to_queue(zmk_display_work_q(), &tvscreen_layer_work);
    }
}

/* ZMK calls this once the display is up (CONFIG_ZMK_DISPLAY_STATUS_SCREEN_CUSTOM). */
lv_obj_t *zmk_display_status_screen(void) {
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, BG, 0);

    canvas = lv_canvas_create(screen);
    lv_canvas_set_buffer(canvas, cbuf, SCR_W, SCR_H, FMT);
    lv_obj_align(canvas, LV_ALIGN_TOP_LEFT, 0, 0);

    tvscreen_battery_init();
    tvscreen_output_init();
    tvscreen_layer_init();
    if (CONFIG_TVREMOTE_SCREEN_IDLE_S > 0) {
        k_work_schedule_for_queue(zmk_display_work_q(), &idle_work, K_SECONDS(CONFIG_TVREMOTE_SCREEN_IDLE_S));
    }
    return screen;
}

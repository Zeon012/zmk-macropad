/*
 * IR Remote app link: a Nordic-UART-style GATT service next to ZMK's HID
 * service, carrying the text protocol in bt-remote/APP-PROTOCOL.md. Lines end
 * in '\n'; every command gets one reply line starting with "ok" or "err"
 * (list commands send their lines first, then "ok <command>").
 *
 * Writes need an encrypted link, so only a phone already bonded to the remote
 * (paired as its keyboard) can use it.
 *
 * Commands handled on ZMK's low-priority work queue, never in the Bluetooth thread:
 *   ping | nec <addr> <cmd> | nec32 <code> | raw <kHz> <us,us,...> | bootloader
 *   fn <n> (send function n from the code set in use) | select <dvd|video> (the SELECT buttons)
 *   slots | slot <n> | get <n> | clear <n>
 *   begin <n> <name> | code <fn> <proto> <addr> <cmd> [button name] | commit | abort
 *   logo <n> <2720 hex digits>|clear (picture shown when idle) | logos
 *   rawbegin <fn> <kHz> <us,us,...> <count> [button name] | rawdata <hex> (raw codes, packed: see ir_raw.c)
 * Events: "mode <tv|dvd|video> <slot|->" when the mode changes and
 *         "active <n>" when the active slot changes on the remote.
 *
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#if IS_ENABLED(CONFIG_RETENTION_BOOT_MODE)
#include <zephyr/retention/bootmode.h>
#endif

#include <zmk/event_manager.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/keymap.h>
#include <zmk/workqueue.h>

#include "ir.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define FW_NAME "sony-remote"
#define FW_VERSION "1"
#define LINE_MAX 4096

/* ---- GATT service ---- */

#define NUS_UUID(n) BT_UUID_128_ENCODE(0x6e400000 + (n), 0xb5a3, 0xf393, 0xe0a9, 0xe50e24dcca9e)
static const struct bt_uuid_128 nus_svc = BT_UUID_INIT_128(NUS_UUID(1));
static const struct bt_uuid_128 nus_rx = BT_UUID_INIT_128(NUS_UUID(2));
static const struct bt_uuid_128 nus_tx = BT_UUID_INIT_128(NUS_UUID(3));

static struct bt_conn *client; /* the phone that last wrote to us */
static bool notify_on;

/* Bytes arriving from the phone build up here until a newline. */
static char rx_buf[LINE_MAX];
static size_t rx_len;
static bool rx_overflow;
/* One complete line waits here for the work queue. */
static char line[LINE_MAX];
static atomic_t line_busy;

/* ZMK's low-priority work queue (not the Bluetooth thread, not the system queue). */
#define ble_q (*zmk_workqueue_lowprio_work_q())
static void line_work_handler(struct k_work *work);
static K_WORK_DEFINE(line_work, line_work_handler);

static ssize_t rx_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                        uint16_t len, uint16_t offset, uint8_t flags);
static void tx_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value) {
    notify_on = value == BT_GATT_CCC_NOTIFY;
}

BT_GATT_SERVICE_DEFINE(ir_nus, BT_GATT_PRIMARY_SERVICE(&nus_svc),
                       BT_GATT_CHARACTERISTIC(&nus_rx.uuid,
                                              BT_GATT_CHRC_WRITE |
                                                  BT_GATT_CHRC_WRITE_WITHOUT_RESP,
                                              BT_GATT_PERM_WRITE_ENCRYPT, NULL, rx_write, NULL),
                       BT_GATT_CHARACTERISTIC(&nus_tx.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE,
                                              NULL, NULL, NULL),
                       BT_GATT_CCC(tx_ccc_changed,
                                   BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT), );

#define TX_ATTR (&ir_nus.attrs[3])

/* While set, replies go here instead of to the phone (ir_text_command, for the Studio link). */
static char *capture;
static size_t capture_len, capture_cap;
/* One command at a time, whichever link it came from. */
static K_MUTEX_DEFINE(handle_lock);

static void send_line(const char *text) {
    if (capture) {
        size_t len = strlen(text);
        if (capture_len + len + 1 < capture_cap) {
            memcpy(capture + capture_len, text, len);
            capture_len += len;
            capture[capture_len++] = '\n';
            capture[capture_len] = '\0';
        }
        return;
    }
    if (!client || !notify_on) {
        return;
    }
    size_t len = strlen(text);
    char buf[256];
    uint16_t chunk = bt_gatt_get_mtu(client) - 3;
    if (chunk > sizeof(buf)) {
        chunk = sizeof(buf);
    }
    /* text plus '\n', in MTU-sized notifications */
    size_t total = len + 1;
    for (size_t off = 0; off < total; off += chunk) {
        size_t n = MIN(chunk, total - off);
        for (size_t i = 0; i < n; i++) {
            buf[i] = off + i < len ? text[off + i] : '\n';
        }
        if (bt_gatt_notify(client, TX_ATTR, buf, n)) {
            return;
        }
    }
}

static void sendf(const char *fmt, ...) {
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    send_line(buf);
}

static ssize_t rx_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                        uint16_t len, uint16_t offset, uint8_t flags) {
    if (client != conn) {
        if (client) {
            bt_conn_unref(client);
        }
        client = bt_conn_ref(conn);
    }
    const char *p = buf;
    for (uint16_t i = 0; i < len; i++) {
        char c = p[i];
        if (c == '\r') {
            continue;
        }
        if (c != '\n') {
            if (rx_len < sizeof(rx_buf) - 1) {
                rx_buf[rx_len++] = c;
            } else {
                rx_overflow = true;
            }
            continue;
        }
        if (atomic_set(&line_busy, 1)) {
            send_line("err busy"); /* the app waits for each reply, so this is rare */
        } else if (rx_overflow) {
            atomic_set(&line_busy, 0);
            send_line("err too long");
        } else {
            memcpy(line, rx_buf, rx_len);
            line[rx_len] = '\0';
            k_work_submit_to_queue(&ble_q, &line_work);
        }
        rx_len = 0;
        rx_overflow = false;
    }
    return len;
}

/* ---- helpers ---- */

static const char *proto_names[] = {
    [IR_PROTO_NEC] = "NEC",       [IR_PROTO_NECEXT] = "NECext", [IR_PROTO_SAMSUNG32] = "Samsung32",
    [IR_PROTO_SIRC] = "SIRC",     [IR_PROTO_SIRC15] = "SIRC15", [IR_PROTO_SIRC20] = "SIRC20",
    [IR_PROTO_RC5] = "RC5",       [IR_PROTO_RC5X] = "RC5X",     [IR_PROTO_RC6] = "RC6",
};

static int proto_from_name(const char *s) {
    for (int i = 1; i < ARRAY_SIZE(proto_names); i++) {
        if (proto_names[i] && !strcasecmp(s, proto_names[i])) {
            return i;
        }
    }
    return -1;
}

static bool parse_hex(const char *s, uint32_t *out) {
    char *end;
    if (!*s) {
        return false;
    }
    unsigned long v = strtoul(s, &end, 16);
    if (*end || strlen(s) > 8) {
        return false;
    }
    *out = v;
    return true;
}

/* Flipper writes multi-byte fields as bytes in memory order ("10 E7 00 00"),
 * which the app sends without spaces ("10E70000"): little-endian. */
static bool parse_le_bytes(const char *s, uint32_t *out) {
    size_t n = strlen(s);
    if (n == 0 || n > 8 || n % 2) {
        return false;
    }
    uint32_t v = 0;
    for (size_t i = 0; i < n; i += 2) {
        char b[3] = {s[i], s[i + 1], 0};
        char *end;
        unsigned long byte = strtoul(b, &end, 16);
        if (*end) {
            return false;
        }
        v |= (uint32_t)byte << (4 * i);
    }
    *out = v;
    return true;
}

static bool parse_int(const char *s, int lo, int hi, int *out) {
    char *end;
    if (!s || !*s) {
        return false;
    }
    long v = strtol(s, &end, 10);
    if (*end || v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

/* Split off the next space-separated word; returns it and advances *rest. */
static char *word(char **rest) {
    char *s = *rest;
    while (*s == ' ') {
        s++;
    }
    if (!*s) {
        *rest = s;
        return NULL;
    }
    char *w = s;
    while (*s && *s != ' ') {
        s++;
    }
    if (*s) {
        *s++ = '\0';
    }
    *rest = s;
    return w;
}

static const char *mode_name(void) {
    static char name[12];
    const char *n = zmk_keymap_layer_name(
        zmk_keymap_layer_index_to_id(zmk_keymap_highest_layer_active()));
    if (!n || !n[0]) {
        n = "tv";
    }
    size_t i = 0;
    for (; n[i] && i < sizeof(name) - 1; i++) {
        name[i] = tolower((unsigned char)n[i]);
    }
    name[i] = '\0';
    return name;
}

static bool mode_uses_ir(void) { return strcmp(mode_name(), "video") != 0; }

/* ---- the slot being written (begin ... commit) ---- */

static struct ir_set staged;
static struct ir_raw_set staged_raw;
static int staged_slot = -1;
/* The raw code being filled by rawdata lines. */
static uint8_t *raw_fill;
static size_t raw_fill_left;

static void refresh_screen(void) {
#if IS_ENABLED(CONFIG_TVREMOTE_SCREEN)
    extern void tvremote_screen_refresh(void);
    tvremote_screen_refresh();
#endif
}

/* ---- commands ---- */

static uint16_t timings[IR_RAW_MAX];

static void cmd_send_nec32(uint32_t code) {
    size_t n = 0;
    timings[n++] = 9000;
    timings[n++] = 4500;
    for (int i = 31; i >= 0; i--) {
        timings[n++] = 560;
        timings[n++] = (code >> i) & 1 ? 1690 : 560;
    }
    timings[n++] = 560;
    ir_tx_send_raw(38, timings, n);
}

static void handle(char *rest) {
    char *verb = word(&rest);
    if (!verb) {
        return; /* blank line */
    }

    if (!strcmp(verb, "ping")) {
        int used = ir_used_slot();
        sendf("pong " FW_NAME " " FW_VERSION " slots=%d fns=%d mode=%s slot=%d",
              CONFIG_MACROPAD_IR_SLOTS, IR_FN_COUNT, mode_name(), used);
        return;
    }

    if (!strcmp(verb, "nec")) {
        uint32_t a, c;
        char *as = word(&rest), *cs = word(&rest);
        if (!as || !cs || !parse_hex(as, &a) || !parse_hex(cs, &c) || a > 0xffff || c > 0xff) {
            send_line("err usage: nec <address hex> <command hex>");
            return;
        }
        /* Same as the pocket remote: address low byte, high byte, command, ~command. */
        struct ir_code code = {.proto = IR_PROTO_NECEXT, .addr = a, .cmd = c};
        ir_tx_send(&code, false);
        send_line("ok nec");
        return;
    }

    if (!strcmp(verb, "nec32")) {
        uint32_t code;
        char *s = word(&rest);
        if (!s || !parse_hex(s, &code)) {
            send_line("err usage: nec32 <32-bit hex>");
            return;
        }
        cmd_send_nec32(code);
        send_line("ok nec32");
        return;
    }

    if (!strcmp(verb, "raw")) {
        int khz;
        char *ks = word(&rest), *list = word(&rest);
        if (!ks || !list || !parse_int(ks, 20, 60, &khz)) {
            send_line("err usage: raw <kHz> <us,us,...>");
            return;
        }
        size_t n = 0;
        char *p = list;
        while (*p) {
            char *end;
            long v = strtol(p, &end, 10);
            if (end == p || v <= 0 || v > 65535 || (*end && *end != ',')) {
                send_line("err bad timing value");
                return;
            }
            if (n == IR_RAW_MAX) {
                send_line("err too many values");
                return;
            }
            timings[n++] = v;
            p = *end ? end + 1 : end;
        }
        if (ir_tx_send_raw(khz, timings, n)) {
            send_line("err raw");
            return;
        }
        sendf("ok raw %d", (int)n);
        return;
    }

    if (!strcmp(verb, "fn")) {
        int f;
        if (!parse_int(word(&rest), 0, IR_FN_COUNT - 1, &f)) {
            send_line("err usage: fn <0-47>");
            return;
        }
        const struct ir_set *set = ir_set_get(ir_used_slot());
        if (set->codes[f].proto == IR_PROTO_NONE) {
            sendf("err no code for fn %d in slot %d", f, ir_used_slot());
            return;
        }
        ir_function_pressed(f);
        ir_function_released(f);
        sendf("ok fn %d", f);
        return;
    }

#if IS_ENABLED(CONFIG_TVREMOTE_MODE_SWITCH)
    if (!strcmp(verb, "select")) {
        extern void tvremote_select(uint8_t value);
        char *w = word(&rest);
        if (w && !strcasecmp(w, "dvd")) {
            tvremote_select(0);
        } else if (w && !strcasecmp(w, "video")) {
            tvremote_select(1);
        } else {
            send_line("err usage: select <dvd|video>");
            return;
        }
        sendf("ok select %s", w);
        return;
    }
#endif

    if (!strcmp(verb, "learn")) {
        send_line("err not supported");
        return;
    }

    if (!strcmp(verb, "slots")) {
        for (int i = 0; i < CONFIG_MACROPAD_IR_SLOTS; i++) {
            const struct ir_set *set = ir_set_get(i);
            sendf("slot %d %s %s", i, i == ir_active_slot() ? "active" : "-", set->name);
        }
        send_line("ok slots");
        return;
    }

    if (!strcmp(verb, "slot")) {
        int n;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n)) {
            send_line("err usage: slot <n>");
            return;
        }
        ir_select_slot(n);
        refresh_screen();
        sendf("ok slot %d", n);
        return;
    }

    if (!strcmp(verb, "get")) {
        int n;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n)) {
            send_line("err usage: get <n>");
            return;
        }
        const struct ir_set *set = ir_set_get(n);
        sendf("name %s", set->name);
        for (int f = 0; f < IR_FN_COUNT; f++) {
            const struct ir_code *c = &set->codes[f];
            if (c->proto == IR_PROTO_NONE || c->proto >= ARRAY_SIZE(proto_names)) {
                continue;
            }
            /* Back in the byte order the app sent (little-endian bytes). */
            sendf("code %d %s %02X%02X%02X%02X %02X%02X%02X%02X %.*s", f, proto_names[c->proto],
                  c->addr & 0xff, (c->addr >> 8) & 0xff, (c->addr >> 16) & 0xff, c->addr >> 24,
                  c->cmd & 0xff, (c->cmd >> 8) & 0xff, (c->cmd >> 16) & 0xff, c->cmd >> 24,
                  IR_FN_NAME_LEN, set->fn_names[f]);
        }
        send_line("ok get");
        return;
    }

    if (!strcmp(verb, "clear")) {
        int n;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n)) {
            send_line("err usage: clear <n>");
            return;
        }
        static struct ir_set empty;
        memset(&empty, 0, sizeof(empty));
        snprintf(empty.name, sizeof(empty.name), "Slot %d", n);
        ir_set_put(n, &empty);
        ir_raw_clear(&staged_raw);
        ir_raw_put(n, &staged_raw);
        refresh_screen();
        sendf("ok clear %d", n);
        return;
    }

    /* reset <n>: the slot's built-in set again (and no raw codes). */
    if (!strcmp(verb, "reset")) {
        int n;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n)) {
            send_line("err usage: reset <n>");
            return;
        }
        static struct ir_raw_set none;
        ir_raw_clear(&none);
        ir_raw_put(n, &none);
        ir_reset_slot(n);
        refresh_screen();
        sendf("ok reset %d", n);
        return;
    }

    if (!strcmp(verb, "begin")) {
        int n;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n)) {
            send_line("err usage: begin <n> <name>");
            return;
        }
        while (*rest == ' ') {
            rest++;
        }
        memset(&staged, 0, sizeof(staged));
        ir_raw_clear(&staged_raw);
        raw_fill = NULL;
        raw_fill_left = 0;
        strncpy(staged.name, *rest ? rest : "Unnamed", sizeof(staged.name) - 1);
        staged_slot = n;
        send_line("ok begin");
        return;
    }

    if (!strcmp(verb, "code")) {
        if (staged_slot < 0) {
            send_line("err no begin");
            return;
        }
        int fn, proto;
        uint32_t a, c;
        char *fs = word(&rest), *ps = word(&rest), *as = word(&rest), *cs = word(&rest);
        if (!fs || !ps || !as || !cs) {
            send_line("err usage: code <fn> <proto> <address bytes> <command bytes> [name]");
            return;
        }
        if (!parse_int(fs, 0, IR_FN_COUNT - 1, &fn)) {
            send_line("err bad fn");
            return;
        }
        if ((proto = proto_from_name(ps)) < 0) {
            send_line("err bad proto");
            return;
        }
        if (!parse_le_bytes(as, &a) || !parse_le_bytes(cs, &c)) {
            send_line("err bad hex");
            return;
        }
        staged.codes[fn] = (struct ir_code){.proto = proto, .addr = a, .cmd = c};
        /* optional: the rest of the line is the button's name in the remote file */
        while (*rest == ' ') {
            rest++;
        }
        strncpy(staged.fn_names[fn], rest, IR_FN_NAME_LEN - 1);
        staged.fn_names[fn][IR_FN_NAME_LEN - 1] = '\0';
        sendf("ok code %d", fn);
        return;
    }

    if (!strcmp(verb, "rawcode")) {
        send_line("err use rawbegin / rawdata");
        return;
    }

    /* rawbegin <fn> <kHz> <us,us,...> <count> [name]: a raw code's duration table; then rawdata lines carry
     * (count + 1) / 2 bytes of 4-bit table indices, high nibble first. */
    if (!strcmp(verb, "rawbegin")) {
        if (staged_slot < 0) {
            send_line("err no begin");
            return;
        }
        int fn, khz, count;
        char *fs = word(&rest), *ks = word(&rest), *ts = word(&rest), *cs = word(&rest);
        if (!fs || !ks || !ts || !cs || !parse_int(fs, 0, IR_FN_COUNT - 1, &fn) || !parse_int(ks, 20, 60, &khz) ||
            !parse_int(cs, 1, IR_RAW_MAX, &count)) {
            send_line("err usage: rawbegin <fn> <kHz> <us,us,...> <count> [name]");
            return;
        }
        uint16_t table[IR_RAW_TABLE_MAX];
        int ntab = 0;
        for (char *t = strtok(ts, ","); t; t = strtok(NULL, ",")) {
            int us;
            if (ntab == IR_RAW_TABLE_MAX || !parse_int(t, 1, 65535, &us)) {
                send_line("err bad table");
                return;
            }
            table[ntab++] = us;
        }
        raw_fill = ir_raw_add(&staged_raw, fn, khz, table, ntab, count);
        if (!raw_fill) {
            raw_fill_left = 0;
            send_line("err full");
            return;
        }
        raw_fill_left = ir_raw_data_size(&staged_raw, fn);
        staged.codes[fn] = (struct ir_code){.proto = IR_PROTO_STORED_RAW};
        while (*rest == ' ') {
            rest++;
        }
        strncpy(staged.fn_names[fn], rest, IR_FN_NAME_LEN - 1);
        staged.fn_names[fn][IR_FN_NAME_LEN - 1] = '\0';
        sendf("ok rawbegin %d %u", fn, (unsigned)raw_fill_left);
        return;
    }

    if (!strcmp(verb, "rawdata")) {
        char *hex = word(&rest);
        size_t n = hex ? strlen(hex) : 0;
        if (!raw_fill || n == 0 || n % 2 || n / 2 > raw_fill_left) {
            send_line("err bad rawdata");
            return;
        }
        for (size_t i = 0; i < n; i += 2) {
            char pair[3] = {hex[i], hex[i + 1], 0};
            if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1])) {
                send_line("err bad rawdata");
                return;
            }
            *raw_fill++ = (uint8_t)strtoul(pair, NULL, 16);
        }
        raw_fill_left -= n / 2;
        if (!raw_fill_left) {
            raw_fill = NULL;
        }
        sendf("ok rawdata %u", (unsigned)raw_fill_left);
        return;
    }

    if (!strcmp(verb, "commit")) {
        if (staged_slot < 0) {
            send_line("err no begin");
            return;
        }
        if (raw_fill_left) {
            send_line("err rawdata missing");
            return;
        }
        int n = staged_slot;
        staged_slot = -1;
        if (ir_raw_put(n, &staged_raw) || ir_set_put(n, &staged)) {
            send_line("err save failed");
            return;
        }
        refresh_screen();
        sendf("ok commit %d", n);
        return;
    }

    /* logo <n> <hex>: the slot's 160 x 68 1-bit picture (ir.h), 2720 hex digits. logo <n> clear removes it. */
    if (!strcmp(verb, "logo")) {
        int n;
        const char *data = NULL;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n) || !(data = word(&rest))) {
            send_line("err usage: logo <n> <hex>|clear");
            return;
        }
        if (!strcmp(data, "clear")) {
            ir_logo_put(n, NULL);
            refresh_screen();
            sendf("ok logo %d", n);
            return;
        }
        static uint8_t bits[IR_LOGO_BYTES];
        if (strlen(data) != 2 * IR_LOGO_BYTES) {
            sendf("err logo needs %d hex digits", 2 * IR_LOGO_BYTES);
            return;
        }
        for (int i = 0; i < IR_LOGO_BYTES; i++) {
            char pair[3] = {data[2 * i], data[2 * i + 1], 0};
            if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1])) {
                send_line("err logo: not hex");
                return;
            }
            bits[i] = (uint8_t)strtoul(pair, NULL, 16);
        }
        int err = ir_logo_put(n, bits);
        refresh_screen();
        if (err) {
            sendf("err logo save %d", err);
        } else {
            sendf("ok logo %d", n);
        }
        return;
    }

    /* logopart <n> <byte offset> <hex>: the same picture in pieces, for links with short messages (the app over
     * ZMK Studio). The pieces go in order from offset 0; the last one saves it. */
    if (!strcmp(verb, "logopart")) {
        static uint8_t part[IR_LOGO_BYTES];
        static int part_slot = -1;
        static int part_next;
        int n, off;
        const char *data = NULL;
        if (!parse_int(word(&rest), 0, CONFIG_MACROPAD_IR_SLOTS - 1, &n) ||
            !parse_int(word(&rest), 0, IR_LOGO_BYTES - 1, &off) || !(data = word(&rest))) {
            send_line("err usage: logopart <n> <offset> <hex>");
            return;
        }
        size_t len = strlen(data);
        if (len == 0 || len % 2 || off + len / 2 > IR_LOGO_BYTES) {
            send_line("err logopart: bad length");
            return;
        }
        if (off == 0) {
            part_slot = n;
            part_next = 0;
        }
        if (n != part_slot || off != part_next) {
            send_line("err logopart: out of order");
            return;
        }
        for (size_t i = 0; i < len; i += 2) {
            char pair[3] = {data[i], data[i + 1], 0};
            if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1])) {
                send_line("err logo: not hex");
                return;
            }
            part[off + i / 2] = (uint8_t)strtoul(pair, NULL, 16);
        }
        part_next = off + len / 2;
        if (part_next < IR_LOGO_BYTES) {
            sendf("ok logopart %d", part_next);
            return;
        }
        part_slot = -1;
        int err = ir_logo_put(n, part);
        refresh_screen();
        if (err) {
            sendf("err logo save %d", err);
        } else {
            sendf("ok logo %d", n);
        }
        return;
    }

    if (!strcmp(verb, "logos")) {
        for (int i = 0; i < CONFIG_MACROPAD_IR_SLOTS; i++) {
            sendf("logo %d %s", i, ir_logo_get(i) ? "yes" : "no");
        }
        send_line("ok logos");
        return;
    }

    if (!strcmp(verb, "abort")) {
        staged_slot = -1;
        send_line("ok abort");
        return;
    }

    if (!strcmp(verb, "bootloader")) {
        send_line("ok bootloader");
        k_msleep(200);
#if IS_ENABLED(CONFIG_RETENTION_BOOT_MODE)
        bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
        sys_reboot(SYS_REBOOT_WARM);
#else
        sys_reboot(0x57); /* Adafruit bootloader: GPREGRET magic for DFU */
#endif
        return;
    }

    sendf("err unknown command: %s", verb);
}

static void line_work_handler(struct k_work *work) {
    k_mutex_lock(&handle_lock, K_FOREVER);
    handle(line);
    k_mutex_unlock(&handle_lock);
    atomic_set(&line_busy, 0);
}

/* Runs one text command (same as over the phone link) and returns its reply lines in out. */
size_t ir_text_command(char *cmd, char *out, size_t cap) {
    if (cap == 0) {
        return 0;
    }
    k_mutex_lock(&handle_lock, K_FOREVER);
    out[0] = '\0';
    capture = out;
    capture_len = 0;
    capture_cap = cap;
    handle(cmd);
    capture = NULL;
    size_t len = capture_len;
    k_mutex_unlock(&handle_lock);
    return len;
}

/* ---- events to the phone ---- */

static void event_work_handler(struct k_work *work) {
    if (mode_uses_ir()) {
        sendf("mode %s %d", mode_name(), ir_used_slot());
    } else {
        sendf("mode %s -", mode_name());
    }
}
static K_WORK_DEFINE(event_work, event_work_handler);

static int active_slot_event = -1;
static void active_work_handler(struct k_work *work) { sendf("active %d", active_slot_event); }
static K_WORK_DEFINE(active_work, active_work_handler);

void ir_ble_slot_changed(int slot) {
    active_slot_event = slot;
    k_work_submit_to_queue(&ble_q, &active_work);
}

static int layer_listener(const zmk_event_t *eh) {
    k_work_submit_to_queue(&ble_q, &event_work);
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(ir_ble, layer_listener);
ZMK_SUBSCRIPTION(ir_ble, zmk_layer_state_changed);

/* ---- connection bookkeeping ---- */

static void disconnected(struct bt_conn *conn, uint8_t reason) {
    if (conn == client) {
        bt_conn_unref(client);
        client = NULL;
        notify_on = false;
        staged_slot = -1; /* a dropped link never leaves a half-written slot */
        rx_len = 0;
    }
}

BT_CONN_CB_DEFINE(ir_ble_conn_cb) = {
    .disconnected = disconnected,
};

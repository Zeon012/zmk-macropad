/*
 * IR code sets for the configurator, as a custom Studio RPC subsystem
 * (works over USB and Bluetooth), so it can label keys with the set's own
 * button names. Raw bytes, not protobuf:
 *
 *   request:  [1, slot, first_fn]
 *   response: [version 1, slot, slot_count, fn_count, first_fn, count, name_len, name...,
 *              then count entries: [fn, has_code, name_len, name...]]
 *   name_len 0 in an entry = no own name (use the standard function name).
 *
 * Up to PAGE functions per call; ask again from first_fn + count until fn_count.
 *
 *   request:  [2, text command...]    any command from bt-remote/APP-PROTOCOL.md (begin, code,
 *                                     commit, slot, clear, ...), so slots can be written over USB too
 *   response: [version 1, reply lines...]   needs Studio unlocked, else "err locked"
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <pb_encode.h>

#include <zmk/studio/core.h>
#include <zmk/studio/custom.h>

#include "ir.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define IR_STUDIO_VERSION 1
#define COMMAND_GET_SET 1
#define COMMAND_TEXT 2
#define PAGE 6
#define TEXT_REPLY_MAX 160

/* Button names are not sensitive: readable while Studio is locked. */
static struct zmk_rpc_custom_subsystem_meta ir_studio_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS(),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(tvremote__ir, &ir_studio_meta, ir_studio_handle_request);

/* Encoded after the handler returns, maybe more than once: static storage. */
static uint8_t response[MAX(7 + IR_SET_NAME_LEN + PAGE * (3 + IR_FN_NAME_LEN), 1 + TEXT_REPLY_MAX)];
static size_t response_len;

static bool encode_response_payload(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
    if (!pb_encode_tag_for_field(stream, field)) {
        return false;
    }
    return pb_encode_string(stream, response, response_len);
}

static size_t bounded_len(const char *s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) {
        n++;
    }
    return n;
}

static bool text_command(const zmk_custom_CallRequest *request, pb_callback_t *encode_response) {
#if IS_ENABLED(CONFIG_MACROPAD_IR_BLE)
    static char cmd[sizeof(request->payload.bytes) + 1];
    size_t n = request->payload.size - 1;
    memcpy(cmd, request->payload.bytes + 1, n);
    cmd[n] = '\0';
    char *end = strpbrk(cmd, "\r\n");
    if (end) {
        *end = '\0';
    }
    response[0] = IR_STUDIO_VERSION;
    if (zmk_studio_core_get_lock_state() != ZMK_STUDIO_CORE_LOCK_STATE_UNLOCKED) {
        static const char locked[] = "err locked\n";
        memcpy(response + 1, locked, sizeof(locked) - 1);
        response_len = sizeof(locked);
    } else {
        response_len = 1 + ir_text_command(cmd, (char *)response + 1, TEXT_REPLY_MAX);
    }
    encode_response->funcs.encode = encode_response_payload;
    encode_response->arg = NULL;
    return true;
#else
    return false;
#endif
}

static bool ir_studio_handle_request(const zmk_custom_CallRequest *request, pb_callback_t *encode_response) {
    if (request->payload.size >= 2 && request->payload.bytes[0] == COMMAND_TEXT) {
        return text_command(request, encode_response);
    }
    if (request->payload.size < 3 || request->payload.bytes[0] != COMMAND_GET_SET) {
        LOG_WRN("Unsupported IR request");
        return false;
    }
    int slot = request->payload.bytes[1];
    int first = request->payload.bytes[2];
    if (slot >= CONFIG_MACROPAD_IR_SLOTS || first > IR_FN_COUNT) {
        return false;
    }
    const struct ir_set *set = ir_set_get(slot);
    size_t name_len = bounded_len(set->name, IR_SET_NAME_LEN);
    int count = MIN(PAGE, IR_FN_COUNT - first);

    uint8_t *p = response;
    *p++ = IR_STUDIO_VERSION;
    *p++ = slot;
    *p++ = CONFIG_MACROPAD_IR_SLOTS;
    *p++ = IR_FN_COUNT;
    *p++ = first;
    *p++ = count;
    *p++ = name_len;
    memcpy(p, set->name, name_len);
    p += name_len;
    for (int f = first; f < first + count; f++) {
        size_t n = bounded_len(set->fn_names[f], IR_FN_NAME_LEN);
        *p++ = f;
        *p++ = set->codes[f].proto != IR_PROTO_NONE;
        *p++ = n;
        memcpy(p, set->fn_names[f], n);
        p += n;
    }
    response_len = p - response;

    encode_response->funcs.encode = encode_response_payload;
    encode_response->arg = NULL;
    return true;
}

/*
 * One picture per IR code set (a brand logo), shown by the TV remote screen
 * when the remote sits idle. The pictures are not in the firmware: the app
 * uploads them ("logo <n> <hex>", ir_ble.c) and they live in Zephyr settings
 * under ir/logo/<n>, so they stay out of this (public) repository.
 *
 * Format: IR_LOGO_W x IR_LOGO_H, 1 bit per pixel, rows top to bottom, most
 * significant bit = leftmost pixel, 1 = black.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#include "ir.h"

static uint8_t logos[CONFIG_MACROPAD_IR_SLOTS][IR_LOGO_BYTES];
static bool present[CONFIG_MACROPAD_IR_SLOTS];

const uint8_t *ir_logo_get(int slot) {
    if (slot < 0 || slot >= CONFIG_MACROPAD_IR_SLOTS || !present[slot]) {
        return NULL;
    }
    return logos[slot];
}

int ir_logo_put(int slot, const uint8_t *bits) {
    if (slot < 0 || slot >= CONFIG_MACROPAD_IR_SLOTS) {
        return -EINVAL;
    }
    char key[16];
    snprintf(key, sizeof(key), "ir/logo/%d", slot);
    if (!bits) {
        present[slot] = false;
        return settings_delete(key);
    }
    memcpy(logos[slot], bits, IR_LOGO_BYTES);
    present[slot] = true;
    return settings_save_one(key, logos[slot], IR_LOGO_BYTES);
}

static int logo_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (!name || name[0] < '0' || name[0] > '9' || name[1]) {
        return -ENOENT;
    }
    int slot = name[0] - '0';
    if (slot >= CONFIG_MACROPAD_IR_SLOTS || len != IR_LOGO_BYTES) {
        return 0; /* from a different build: ignore it */
    }
    if (read_cb(cb_arg, logos[slot], IR_LOGO_BYTES) == IR_LOGO_BYTES) {
        present[slot] = true;
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(macropad_ir_logo, "ir/logo", NULL, logo_settings_set, NULL, NULL);

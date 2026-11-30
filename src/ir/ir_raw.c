/*
 * Raw IR codes in code sets: recordings with no protocol the firmware can
 * encode (most air conditioners in Flipper-IRDB). Each slot has a pool of
 * CONFIG_MACROPAD_IR_RAW_POOL bytes, kept in settings under ir/raw/<n>.
 *
 * A raw code is stored packed: its distinct durations in a table (up to 16,
 * microseconds, uint16), then one 4-bit table index per mark/space (high
 * nibble first). The app does the packing (it groups durations that are
 * within a few percent), so a 300-value air-conditioner frame takes about
 * 180 bytes. A function's code has proto IR_PROTO_STORED_RAW when it is raw.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "ir.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

static struct ir_raw_set raws[CONFIG_MACROPAD_IR_SLOTS];
static uint16_t expanded[IR_RAW_MAX];

#define HEADER_SIZE offsetof(struct ir_raw_set, pool)

void ir_raw_clear(struct ir_raw_set *set) { memset(set, 0, HEADER_SIZE); }

uint8_t *ir_raw_add(struct ir_raw_set *set, uint8_t fn, uint8_t khz, const uint16_t *table, uint8_t ntab,
                    uint16_t count) {
    if (fn >= IR_FN_COUNT || ntab == 0 || ntab > IR_RAW_TABLE_MAX || count == 0 || count > IR_RAW_MAX) {
        return NULL;
    }
    size_t need = ntab * sizeof(uint16_t) + (count + 1) / 2;
    if (set->used + need > sizeof(set->pool)) {
        return NULL;
    }
    struct ir_raw_ref *ref = &set->refs[fn];
    ref->off = set->used;
    ref->count = count;
    ref->khz = khz;
    ref->ntab = ntab;
    memcpy(&set->pool[ref->off], table, ntab * sizeof(uint16_t));
    set->used += need;
    return &set->pool[ref->off + ntab * sizeof(uint16_t)];
}

size_t ir_raw_data_size(const struct ir_raw_set *set, uint8_t fn) {
    return fn < IR_FN_COUNT ? (set->refs[fn].count + 1) / 2 : 0;
}

int ir_raw_send(int slot, uint8_t fn) {
    if (slot < 0 || slot >= CONFIG_MACROPAD_IR_SLOTS || fn >= IR_FN_COUNT) {
        return -EINVAL;
    }
    const struct ir_raw_set *set = &raws[slot];
    const struct ir_raw_ref *ref = &set->refs[fn];
    if (!ref->count || !ref->ntab ||
        ref->off + ref->ntab * sizeof(uint16_t) + (ref->count + 1) / 2 > set->used) {
        return -ENOENT;
    }
    uint16_t table[IR_RAW_TABLE_MAX];
    memcpy(table, &set->pool[ref->off], ref->ntab * sizeof(uint16_t));
    const uint8_t *nibbles = &set->pool[ref->off + ref->ntab * sizeof(uint16_t)];
    for (int i = 0; i < ref->count; i++) {
        uint8_t index = (i % 2 == 0) ? nibbles[i / 2] >> 4 : nibbles[i / 2] & 0x0f;
        expanded[i] = table[index < ref->ntab ? index : 0];
    }
    return ir_tx_send_raw(ref->khz, expanded, ref->count);
}

int ir_raw_put(int slot, const struct ir_raw_set *set) {
    if (slot < 0 || slot >= CONFIG_MACROPAD_IR_SLOTS) {
        return -EINVAL;
    }
    char key[16];
    snprintf(key, sizeof(key), "ir/raw/%d", slot);
    memcpy(&raws[slot], set, HEADER_SIZE + set->used);
    if (!set->used) {
        return settings_delete(key);
    }
    /* Only the part of the pool in use is saved. */
    return settings_save_one(key, &raws[slot], HEADER_SIZE + set->used);
}

static int raw_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (!name || name[0] < '0' || name[0] > '9' || name[1]) {
        return -ENOENT;
    }
    int slot = name[0] - '0';
    if (slot >= CONFIG_MACROPAD_IR_SLOTS || len < HEADER_SIZE || len > sizeof(raws[slot])) {
        return 0;
    }
    if (read_cb(cb_arg, &raws[slot], len) != len || HEADER_SIZE + raws[slot].used != len) {
        ir_raw_clear(&raws[slot]); /* from a different build */
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(macropad_ir_raw, "ir/raw", NULL, raw_settings_set, NULL, NULL);

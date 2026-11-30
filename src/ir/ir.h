/*
 * Infrared transmitter: code sets of logical functions, sent through the nRF
 * PWM so the 36-40 kHz carrier and the protocol timing come from hardware.
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/sys/util.h>

#include <dt-bindings/zmk/ir.h>

#define IR_SET_NAME_LEN 24
/* Each function in a set can carry the name it had in the loaded remote file (Flipper's "Vol_up", "Netflix", ...),
 * so the phone app can label keys with it. Empty = use the standard function name. */
#define IR_FN_NAME_LEN 12

struct ir_code {
    uint8_t proto;
    uint32_t addr;
    uint32_t cmd;
} __packed;

struct ir_set {
    char name[IR_SET_NAME_LEN];
    struct ir_code codes[IR_FN_COUNT];
    char fn_names[IR_FN_COUNT][IR_FN_NAME_LEN];
} __packed;

/* ir_tx.c: queue one frame (or the protocol's usual burst of frames). A repeat
 * keeps the RC5/RC6 toggle bit, so the device treats it as the same press. */
int ir_tx_send(const struct ir_code *code, bool repeat);
/* Send mark/space durations in microseconds (mark first) on a kHz carrier. The
 * timings are copied, so the caller's buffer can be reused at once. */
#define IR_RAW_MAX 1024
int ir_tx_send_raw(uint32_t khz, const uint16_t *us, size_t count);

/* ir_codes.c */
int ir_active_slot(void);
void ir_select_slot(int slot);
/* Use this slot regardless of the active one until called with -1. */
void ir_lock_slot(int slot);
/* Keep IR_SLOT_NEXT off this slot (-1 = none), e.g. the one another mode pins. */
void ir_reserve_slot(int slot);
/* The slot after the active one, skipping the reserved one. */
int ir_next_slot(void);
const struct ir_set *ir_set_get(int slot);
/* The slot the keys send from right now: the locked one if any, else the active one. */
int ir_used_slot(void);
int ir_set_put(int slot, const struct ir_set *set);
/* Back to the built-in set (slot 0 Samsung TV, slot 1 Shinco AC; others empty), forgetting the saved one. */
int ir_reset_slot(int slot);
void ir_function_pressed(uint8_t function);
void ir_function_released(uint8_t function);

/* ir_logo.c: one 1-bit picture per slot (the nice!view's 160 x 68, MSB = left,
 * 1 = black), uploaded by the app and kept in settings. NULL = none. */
#define IR_LOGO_W 160
#define IR_LOGO_H 68
#define IR_LOGO_BYTES (IR_LOGO_W / 8 * IR_LOGO_H)
const uint8_t *ir_logo_get(int slot);

/* ir_raw.c: raw codes, packed per slot (see there). A function whose code has this proto is raw. */
#define IR_PROTO_STORED_RAW 0x40
#define IR_RAW_TABLE_MAX 16

struct ir_raw_ref {
    uint16_t off; /* in pool: ntab uint16 durations, then (count + 1) / 2 bytes of 4-bit indices */
    uint16_t count;
    uint8_t khz;
    uint8_t ntab;
} __packed;

struct ir_raw_set {
    struct ir_raw_ref refs[IR_FN_COUNT];
    uint16_t used;
    uint8_t pool[CONFIG_MACROPAD_IR_RAW_POOL];
} __packed;

void ir_raw_clear(struct ir_raw_set *set);
/* Reserves room for one raw code; returns where its (count + 1) / 2 index bytes go, or NULL if full. */
uint8_t *ir_raw_add(struct ir_raw_set *set, uint8_t fn, uint8_t khz, const uint16_t *table, uint8_t ntab,
                    uint16_t count);
size_t ir_raw_data_size(const struct ir_raw_set *set, uint8_t fn);
int ir_raw_put(int slot, const struct ir_raw_set *set);
int ir_raw_send(int slot, uint8_t fn);

/* ir_ble.c: run one text command from APP-PROTOCOL.md; its reply lines go into out. */
size_t ir_text_command(char *cmd, char *out, size_t cap);
int ir_logo_put(int slot, const uint8_t *bits);

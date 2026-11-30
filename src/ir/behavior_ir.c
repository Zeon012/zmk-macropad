/*
 * &ir FUNCTION: sends FUNCTION from the active code set (IR_POWER, IR_VOL_UP,
 * ... in dt-bindings/zmk/ir.h), or switches sets with IR_SLOT_NEXT / IR_SLOT_n.
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_behavior_ir

#include <zephyr/device.h>
#include <drivers/behavior.h>

#include <zmk/behavior.h>

#include "ir.h"

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int ir_pressed(struct zmk_behavior_binding *binding,
                      struct zmk_behavior_binding_event event) {
    uint32_t p = binding->param1;
    if (p == IR_SLOT_NEXT) {
        ir_select_slot((ir_active_slot() + 1) % CONFIG_MACROPAD_IR_SLOTS);
    } else if (p >= IR_SLOT_0 && p < IR_SLOT_0 + CONFIG_MACROPAD_IR_SLOTS) {
        ir_select_slot(p - IR_SLOT_0);
    } else {
        ir_function_pressed(p);
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

static int ir_released(struct zmk_behavior_binding *binding,
                       struct zmk_behavior_binding_event event) {
    if (binding->param1 < IR_FN_COUNT) {
        ir_function_released(binding->param1);
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)

/* Every function by name, so ZMK Studio tools show "Volume up" rather than a number. The phone app replaces these
 * with the loaded remote's own button names (ir_set.fn_names). */
static const struct behavior_parameter_value_metadata param_values[] = {
    {.display_name = "Power", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_POWER},
    {.display_name = "Volume up", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_VOL_UP},
    {.display_name = "Volume down", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_VOL_DN},
    {.display_name = "Mute", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_MUTE},
    {.display_name = "Channel up", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_CH_UP},
    {.display_name = "Channel down", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_CH_DN},
    {.display_name = "0", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N0},
    {.display_name = "1", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N1},
    {.display_name = "2", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N2},
    {.display_name = "3", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N3},
    {.display_name = "4", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N4},
    {.display_name = "5", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N5},
    {.display_name = "6", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N6},
    {.display_name = "7", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N7},
    {.display_name = "8", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N8},
    {.display_name = "9", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_N9},
    {.display_name = "Up", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_UP},
    {.display_name = "Down", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_DOWN},
    {.display_name = "Left", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_LEFT},
    {.display_name = "Right", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_RIGHT},
    {.display_name = "OK", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_OK},
    {.display_name = "Menu", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_MENU},
    {.display_name = "Back", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_BACK},
    {.display_name = "Home", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_HOME},
    {.display_name = "Exit", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_EXIT},
    {.display_name = "Info", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_INFO},
    {.display_name = "Input", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_INPUT},
    {.display_name = "Guide", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_GUIDE},
    {.display_name = "Play", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_PLAY},
    {.display_name = "Pause", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_PAUSE},
    {.display_name = "Stop", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_STOP},
    {.display_name = "Fast forward", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_FF},
    {.display_name = "Rewind", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_REW},
    {.display_name = "Next", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_NEXT},
    {.display_name = "Previous", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_PREV},
    {.display_name = "Record", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_REC},
    {.display_name = "Red", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_RED},
    {.display_name = "Green", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_GREEN},
    {.display_name = "Yellow", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_YELLOW},
    {.display_name = "Blue", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_BLUE},
    {.display_name = "Subtitles", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_SUBTITLE},
    {.display_name = "Audio", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_AUDIO},
    {.display_name = "Eject", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_EJECT},
    {.display_name = "Sleep", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_SLEEP},
    {.display_name = "Temperature up", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_TEMP_UP},
    {.display_name = "Temperature down", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_TEMP_DN},
    {.display_name = "Mode", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_MODE},
    {.display_name = "Fan", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_FAN},
    {.display_name = "Next code set", .type = BEHAVIOR_PARAMETER_VALUE_TYPE_VALUE, .value = IR_SLOT_NEXT},
    {
        .display_name = "Code set",
        .type = BEHAVIOR_PARAMETER_VALUE_TYPE_RANGE,
        .range = {.min = IR_SLOT_0, .max = IR_SLOT_0 + CONFIG_MACROPAD_IR_SLOTS - 1},
    },
};

static const struct behavior_parameter_metadata_set param_metadata_set[] = {{
    .param1_values = param_values,
    .param1_values_len = ARRAY_SIZE(param_values),
}};

static const struct behavior_parameter_metadata metadata = {
    .sets_len = ARRAY_SIZE(param_metadata_set),
    .sets = param_metadata_set,
};

#endif

static const struct behavior_driver_api ir_driver_api = {
    .binding_pressed = ir_pressed,
    .binding_released = ir_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .parameter_metadata = &metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
                        CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &ir_driver_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */

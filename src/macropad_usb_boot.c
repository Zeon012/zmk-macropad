/*
 * "1200 baud touch": opening the ZMK Studio USB serial port at 1200 baud restarts the board into its bootloader,
 * like Arduino boards. Lets a flashing script update the firmware without a key held at power-up.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/device.h>
#include <zephyr/drivers/uart/cdc_acm.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#if IS_ENABLED(CONFIG_RETENTION_BOOT_MODE)
#include <zephyr/retention/bootmode.h>
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define TOUCH_BAUD 1200

static void reboot_handler(struct k_work *work) {
#if IS_ENABLED(CONFIG_RETENTION_BOOT_MODE)
    bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
    sys_reboot(SYS_REBOOT_WARM);
#else
    sys_reboot(0x57); /* Adafruit nRF52 bootloader: GPREGRET magic for DFU */
#endif
}
static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_handler);

static void rate_changed(const struct device *dev, uint32_t rate) {
    if (rate == TOUCH_BAUD) {
        LOG_INF("1200 baud touch: restarting into the bootloader");
        /* not from the USB callback itself; give the host a moment to finish the request */
        k_work_reschedule(&reboot_work, K_MSEC(100));
    }
}

#if !DT_HAS_CHOSEN(zmk_studio_rpc_uart)
#error "MACROPAD_USB_1200_BOOT needs the Studio USB port: build with the studio-rpc-usb-uart snippet"
#endif

static int usb_boot_init(void) {
    const struct device *dev = DEVICE_DT_GET(DT_CHOSEN(zmk_studio_rpc_uart));
    if (!device_is_ready(dev)) {
        return -ENODEV;
    }
    return cdc_acm_dte_rate_callback_set(dev, rate_changed);
}

SYS_INIT(usb_boot_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

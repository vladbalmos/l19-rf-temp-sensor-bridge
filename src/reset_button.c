/*
 * Factory-reset button (reset-button-gpios in app.overlay, GP13, active high
 * with an external 10k pull-down and a 100 nF debounce capacitor).
 *
 * Holding the button for RESET_BUTTON_HOLD_MS erases every stored setting
 * and cold-reboots, so the device comes back up in setup (AP) mode.
 *
 * A small thread samples the pin every RESET_BUTTON_POLL_MS; any released
 * sample restarts the count, which also filters contact bounce. The button
 * must be seen released once after boot before a hold counts, so a stuck
 * button or a pin wired to 3V3 cannot erase the settings on every boot.
 */

#include <stdbool.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#include "settings_erase.h"

LOG_MODULE_REGISTER(reset_button);

#define RESET_BUTTON_HOLD_MS 5000
#define RESET_BUTTON_POLL_MS 20
/* Lets the last log lines reach the console before the reset. */
#define RESET_BUTTON_LOG_FLUSH_MS 200

#define RESET_BUTTON_STACKSIZE 2048
#define RESET_BUTTON_PRIORITY 7

static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), reset_button_gpios);

static void factory_reset(void)
{
    size_t deleted;
    int ret;

    LOG_WRN("Reset button held for %d s: erasing settings", RESET_BUTTON_HOLD_MS / 1000);

    ret = settings_erase_all(NULL, NULL, &deleted);
    if (ret != 0)
    {
        /* Reboot anyway: whatever was deleted is gone, and a retry is one more hold away. */
        LOG_ERR("Erase failed after %u setting(s) (%d), rebooting anyway", (unsigned)deleted, ret);
    }
    else
    {
        LOG_WRN("Erased %u setting(s), rebooting", (unsigned)deleted);
    }

    k_msleep(RESET_BUTTON_LOG_FLUSH_MS);
    sys_reboot(SYS_REBOOT_COLD);
}

static void reset_button_thread(void *p1, void *p2, void *p3)
{
    bool armed = false;
    int64_t pressed_at = 0;
    bool was_pressed = false;
    int ret;

    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    if (!gpio_is_ready_dt(&button))
    {
        LOG_ERR("Reset button GPIO not ready");
        return;
    }

    ret = gpio_pin_configure_dt(&button, GPIO_INPUT);
    if (ret < 0)
    {
        LOG_ERR("Failed to configure reset button (%d)", ret);
        return;
    }

    while (1)
    {
        k_msleep(RESET_BUTTON_POLL_MS);

        ret = gpio_pin_get_dt(&button);
        if (ret < 0)
        {
            continue;
        }

        if (ret == 0)
        {
            if (was_pressed && armed)
            {
                LOG_INF("Reset button released, nothing erased");
            }
            armed = true;
            was_pressed = false;
            continue;
        }

        if (!armed)
        {
            continue;
        }

        if (!was_pressed)
        {
            was_pressed = true;
            pressed_at = k_uptime_get();
            LOG_INF("Reset button pressed, hold %d s to erase all settings", RESET_BUTTON_HOLD_MS / 1000);
            continue;
        }

        if (k_uptime_get() - pressed_at >= RESET_BUTTON_HOLD_MS)
        {
            factory_reset();
        }
    }
}

K_THREAD_DEFINE(reset_button_id, RESET_BUTTON_STACKSIZE, reset_button_thread, NULL, NULL, NULL,
                RESET_BUTTON_PRIORITY, 0, 0);

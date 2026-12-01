#include "status_led.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

LOG_MODULE_REGISTER(status_led);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), status_led_gpios);

/*
 * A blink pattern is a list of step durations in ms. Even steps have the LED
 * on, odd steps off; after the last step it starts over. The count must be
 * even so every repeat starts with the LED on.
 */
struct pattern
{
    const uint16_t *steps;
    size_t count;
};

static const uint16_t connecting_steps[] = {
    STATUS_LED_CONNECTING_TOGGLE_MS,
    STATUS_LED_CONNECTING_TOGGLE_MS,
};

/* Double blink: on, short gap, on, long pause. */
static const uint16_t ap_steps[] = {
    STATUS_LED_AP_BLINK_MS,
    STATUS_LED_AP_GAP_MS,
    STATUS_LED_AP_BLINK_MS,
    STATUS_LED_AP_PAUSE_MS,
};

static const struct pattern connecting_pattern = {connecting_steps, ARRAY_SIZE(connecting_steps)};
static const struct pattern ap_pattern = {ap_steps, ARRAY_SIZE(ap_steps)};

BUILD_ASSERT(ARRAY_SIZE(connecting_steps) % 2 == 0, "pattern needs an even number of steps");
BUILD_ASSERT(ARRAY_SIZE(ap_steps) % 2 == 0, "pattern needs an even number of steps");

/*
 * The LED is on while either the pattern is in an "on" step or a flash is
 * running. Both timers' callbacks run in ISR context, so all state is
 * guarded by one spinlock.
 */
static struct k_spinlock lock;
static enum status_led_mode mode = STATUS_LED_CONNECTING;
static const struct pattern *pattern; /* NULL: LED steady off */
static size_t step;
static bool pattern_on;
static bool flash_on;
static bool ready;
static bool enabled = true; /* false: output forced off, patterns keep running */

static void pattern_expiry(struct k_timer *timer);
static void flash_expiry(struct k_timer *timer);

static K_TIMER_DEFINE(pattern_timer, pattern_expiry, NULL);
static K_TIMER_DEFINE(flash_timer, flash_expiry, NULL);

/* Caller holds lock. */
static void update_output(void)
{
    if (ready)
    {
        (void)gpio_pin_set_dt(&led, enabled && (pattern_on || flash_on));
    }
}

/* Caller holds lock. Shows the current step and arms the timer for its end. */
static void enter_step(void)
{
    pattern_on = (step % 2) == 0;
    update_output();
    k_timer_start(&pattern_timer, K_MSEC(pattern->steps[step]), K_NO_WAIT);
}

/* Caller holds lock. Restarts the pattern from its first "on" step, so a mode change shows at once. */
static void apply_mode(void)
{
    switch (mode)
    {
    case STATUS_LED_CONNECTING:
        pattern = &connecting_pattern;
        break;
    case STATUS_LED_AP:
        pattern = &ap_pattern;
        break;
    case STATUS_LED_CONNECTED:
    default:
        pattern = NULL;
        k_timer_stop(&pattern_timer);
        pattern_on = false;
        update_output();
        return;
    }

    step = 0;
    enter_step();
}

static void pattern_expiry(struct k_timer *timer)
{
    K_SPINLOCK(&lock)
    {
        /* A mode change to "off" may race with an expiry already on its way. */
        if (pattern != NULL)
        {
            step = (step + 1) % pattern->count;
            enter_step();
        }
    }
}

static void flash_expiry(struct k_timer *timer)
{
    K_SPINLOCK(&lock)
    {
        flash_on = false;
        update_output();
    }
}

void status_led_set_mode(enum status_led_mode new_mode)
{
    K_SPINLOCK(&lock)
    {
        if (new_mode != mode)
        {
            mode = new_mode;
            apply_mode();
        }
    }
}

void status_led_flash(void)
{
    K_SPINLOCK(&lock)
    {
        flash_on = true;
        update_output();
        /* Restarting extends a flash that is already running. */
        k_timer_start(&flash_timer, K_MSEC(STATUS_LED_FLASH_MS), K_NO_WAIT);
    }
}

void status_led_set_enabled(bool on)
{
    K_SPINLOCK(&lock)
    {
        enabled = on;
        update_output();
    }
}

bool status_led_is_enabled(void)
{
    /* A single bool read needs no lock. */
    return enabled;
}

static int status_led_init(void)
{
    int ret;

    if (!gpio_is_ready_dt(&led))
    {
        LOG_ERR("Status LED GPIO not ready");
        return 0;
    }

    ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
    if (ret < 0)
    {
        LOG_ERR("Failed to configure status LED (%d)", ret);
        return 0;
    }

    K_SPINLOCK(&lock)
    {
        ready = true;
        apply_mode();
    }

    return 0;
}

/* Blinks "connecting" from boot until the network code reports otherwise. */
SYS_INIT(status_led_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

/* ───────────────────────────── shell ───────────────────────────── */

static int cmd_off(const struct shell *sh, size_t argc, char **argv)
{
    status_led_set_enabled(false);
    shell_print(sh, "Status LED disabled until reboot (re-enable: led on)");
    return 0;
}

static int cmd_on(const struct shell *sh, size_t argc, char **argv)
{
    status_led_set_enabled(true);
    shell_print(sh, "Status LED enabled");
    return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
    shell_print(sh, "Status LED %s", status_led_is_enabled() ? "enabled" : "disabled");
    return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
    sub_led,
    SHELL_CMD_ARG(off, NULL, "Turn the status LED off until reboot", cmd_off, 1, 0),
    SHELL_CMD_ARG(on, NULL, "Turn the status LED back on", cmd_on, 1, 0),
    SHELL_CMD_ARG(status, NULL, "Show whether the status LED is enabled", cmd_status, 1, 0),
    SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(led, &sub_led, "Status LED (GP14)", NULL);

#include "indicator_led.h"

#include <stdbool.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(indicator_led);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), indicator_led_gpios);

/*
 * The LED is on while either the blink pattern is in its "on" half or a
 * flash is running. Both timers' callbacks run in ISR context, so all state
 * is guarded by one spinlock.
 */
static struct k_spinlock lock;
static enum indicator_led_mode mode = INDICATOR_LED_CONNECTING;
static bool pattern_on;
static bool flash_on;
static bool ready;

static void pattern_expiry(struct k_timer *timer);
static void flash_expiry(struct k_timer *timer);

static K_TIMER_DEFINE(pattern_timer, pattern_expiry, NULL);
static K_TIMER_DEFINE(flash_timer, flash_expiry, NULL);

/* Caller holds lock. */
static void update_output(void)
{
    if (ready)
    {
        (void)gpio_pin_set_dt(&led, pattern_on || flash_on);
    }
}

/* Caller holds lock. Restarts the pattern with the LED on, so a mode change shows at once. */
static void apply_mode(void)
{
    k_timeout_t period;

    switch (mode)
    {
    case INDICATOR_LED_CONNECTING:
        period = K_MSEC(INDICATOR_LED_CONNECTING_TOGGLE_MS);
        break;
    case INDICATOR_LED_AP:
        period = K_MSEC(INDICATOR_LED_AP_TOGGLE_MS);
        break;
    case INDICATOR_LED_CONNECTED:
    default:
        k_timer_stop(&pattern_timer);
        pattern_on = false;
        update_output();
        return;
    }

    pattern_on = true;
    update_output();
    k_timer_start(&pattern_timer, period, period);
}

static void pattern_expiry(struct k_timer *timer)
{
    K_SPINLOCK(&lock)
    {
        pattern_on = !pattern_on;
        update_output();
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

void indicator_led_set_mode(enum indicator_led_mode new_mode)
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

void indicator_led_flash(void)
{
    K_SPINLOCK(&lock)
    {
        flash_on = true;
        update_output();
        /* Restarting extends a flash that is already running. */
        k_timer_start(&flash_timer, K_MSEC(INDICATOR_LED_FLASH_MS), K_NO_WAIT);
    }
}

static int indicator_led_init(void)
{
    int ret;

    if (!gpio_is_ready_dt(&led))
    {
        LOG_ERR("Indicator LED GPIO not ready");
        return 0;
    }

    ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
    if (ret < 0)
    {
        LOG_ERR("Failed to configure indicator LED (%d)", ret);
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
SYS_INIT(indicator_led_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

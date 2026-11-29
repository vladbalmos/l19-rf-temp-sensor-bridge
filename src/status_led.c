#include "status_led.h"

#include <zephyr/drivers/gpio.h>

void status_led_blink(const struct gpio_dt_spec *led)
{
    int ret;
    if (!gpio_is_ready_dt(led))
    {
        return;
    }

    ret = gpio_pin_configure_dt(led, GPIO_OUTPUT_ACTIVE);
    if (ret < 0)
    {
        return;
    }

    while (1)
    {
        ret = gpio_pin_toggle_dt(led);
        if (ret < 0)
        {
            return;
        }
        k_msleep(STATUS_LED_SLEEP_TIME_MS);
    }
}

void status_led_thread_start(void)
{
    status_led_blink(&status_led);
}
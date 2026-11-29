#ifndef STATUS_LED_H_
#define STATUS_LED_H_

#include <zephyr/drivers/gpio.h>

#define STATUS_LED_SLEEP_TIME_MS 500

static const struct gpio_dt_spec status_led = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), led_gpios);

void status_led_blink(const struct gpio_dt_spec *led);
void status_led_thread_start(void);

#endif
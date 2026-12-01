#ifndef INDICATOR_LED_H_
#define INDICATOR_LED_H_

/*
 * External indicator LED (indicator-led-gpios in app.overlay, GP14).
 *
 *   INDICATOR_LED_CONNECTING  toggles every 1 s    joining a network / starting the AP
 *   INDICATOR_LED_AP          toggles every 500 ms  setup access point running
 *   INDICATOR_LED_CONNECTED   off                   station mode, network ready
 *
 * indicator_led_flash() turns the LED on for 100 ms on top of any mode.
 * All functions are safe to call from any thread or from an ISR.
 */
enum indicator_led_mode
{
    INDICATOR_LED_CONNECTING,
    INDICATOR_LED_AP,
    INDICATOR_LED_CONNECTED,
};

#define INDICATOR_LED_CONNECTING_TOGGLE_MS 1000
#define INDICATOR_LED_AP_TOGGLE_MS 500
#define INDICATOR_LED_FLASH_MS 100

void indicator_led_set_mode(enum indicator_led_mode mode);
void indicator_led_flash(void);

#endif

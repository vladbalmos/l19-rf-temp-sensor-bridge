#ifndef STATUS_LED_H_
#define STATUS_LED_H_

#include <stdbool.h>

/*
 * External status LED (status-led-gpios in app.overlay, GP14).
 *
 *   STATUS_LED_CONNECTING  toggles every 500 ms     joining a network / starting the AP
 *   STATUS_LED_AP          double blink, 1 s pause  setup access point running
 *   STATUS_LED_CONNECTED   off                      station mode, network ready
 *
 * AP double blink: on BLINK, off GAP, on BLINK, off PAUSE, repeat.
 *
 * status_led_flash() turns the LED on for 100 ms on top of any mode.
 * status_led_set_enabled(false) forces the LED off (modes and flashes are
 * still tracked, so re-enabling shows the current state). Not persisted:
 * the LED is enabled again after a reboot.
 * All functions are safe to call from any thread or from an ISR.
 */
enum status_led_mode
{
    STATUS_LED_CONNECTING,
    STATUS_LED_AP,
    STATUS_LED_CONNECTED,
};

#define STATUS_LED_CONNECTING_TOGGLE_MS 500
#define STATUS_LED_AP_BLINK_MS 100
#define STATUS_LED_AP_GAP_MS 100
#define STATUS_LED_AP_PAUSE_MS 1000
#define STATUS_LED_FLASH_MS 100

void status_led_set_mode(enum status_led_mode mode);
void status_led_flash(void);
void status_led_set_enabled(bool on);
bool status_led_is_enabled(void);

#endif

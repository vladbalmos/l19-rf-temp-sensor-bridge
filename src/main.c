/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include "status_led.h"
#include "net.h"
#include "kv_pair.h"
#include "wifi_settings.h"
#include "mqtt_settings.h"
#include "cc1101.h"
#include "rf_rx.h"
#include "mqtt_publisher.h"

LOG_MODULE_REGISTER(l19_rf_temp_sensor);

#define STATUS_LED_THREAD_STACKSIZE 1024
#define NET_THREAD_STACKSIZE 4096
#define PRIORITY 7

K_THREAD_DEFINE(status_led_thread_id, STATUS_LED_THREAD_STACKSIZE, status_led_thread_start, NULL, NULL, NULL, PRIORITY, 0, 0);
K_THREAD_DEFINE(net_id, NET_THREAD_STACKSIZE, net_start, NULL, NULL, NULL, PRIORITY, 0, 0);

/* Read one string setting and log it. Values are stored without a NUL terminator. */
static void log_setting(const char *key)
{
    char value[KV_VALUE_MAX_LEN];
    ssize_t len = settings_load_one(key, value, sizeof(value) - 1);

    if (len < 0)
    {
        LOG_ERR("Failed to read setting '%s' (%d)", key, (int)len);
        return;
    }

    if (len == 0)
    {
        LOG_INF("%s: <not set>", key);
        return;
    }

    /* settings_load_one returns the stored length even when it did not fit. */
    if ((size_t)len >= sizeof(value))
    {
        LOG_ERR("Setting '%s' is too long (%d bytes)", key, (int)len);
        return;
    }

    value[len] = '\0';
    LOG_INF("%s: %s", key, value);
}

int main(void)
{
    int ret = settings_subsys_init();

    if (ret != 0)
    {
        LOG_ERR("Failed to initialize settings (%d)", ret);
    }
    else
    {
        log_setting(WIFI_SETTINGS_KEY_SSID);
        log_setting(WIFI_SETTINGS_KEY_PSK);
        log_setting(MQTT_SETTINGS_KEY_HOST);
        log_setting(MQTT_SETTINGS_KEY_PORT);
    }

    /* Not fatal: the cc1101 shell commands stay available for debugging. */
    ret = cc1101_init();
    if (ret != 0)
    {
        LOG_ERR("CC1101 init failed (%d), try 'cc1101 selftest'", ret);
    }
    else
    {
        rf_rx_set_reading_cb(mqtt_publisher_submit);
        /* Logs its own errors; 'rx start' retries from the shell. */
        rf_rx_start();
    }

    while (1)
    {
        // printk("From main\n");
        k_msleep(5000);
    }
}

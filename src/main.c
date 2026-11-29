/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "status_led.h"
#include "net.h"

LOG_MODULE_REGISTER(l19_rf_temp_sensor);

#define STACKSIZE 1024
#define PRIORITY 7

K_THREAD_DEFINE(status_led_thread_id, STACKSIZE, status_led_thread_start, NULL, NULL, NULL, PRIORITY, 0, 0);
K_THREAD_DEFINE(net_id, 10240, net_start, NULL, NULL, NULL, PRIORITY, 0, 0);

int main(void)
{
    while (1)
    {
        // printk("From main\n");
        k_msleep(5000);
    }
}

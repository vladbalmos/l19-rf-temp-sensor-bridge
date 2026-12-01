#include "net_common.h"
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#define NET_EVENT_WIFI_UP BIT(0)

K_EVENT_DEFINE(net_state);

void net_wait_for_wifi(void)
{
    (void)k_event_wait(&net_state, NET_EVENT_WIFI_UP, false, K_FOREVER);
}

int net_wifi_is_up(void)
{
    return k_event_test(&net_state, NET_EVENT_WIFI_UP) != 0U;
}

void net_notify_wifi_is_up(void)
{
    k_event_post(&net_state, NET_EVENT_WIFI_UP);
}

void net_notify_wifi_is_down(void)
{
    k_event_clear(&net_state, NET_EVENT_WIFI_UP);
}

static atomic_t ap_mode;

bool net_is_ap_mode(void)
{
    return atomic_get(&ap_mode) != 0;
}

void net_set_ap_mode(bool enabled)
{
    atomic_set(&ap_mode, enabled ? 1 : 0);
}

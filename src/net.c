#include "net.h"
#include "wifi_info.h"
#include "wifi.h"
#include "tcp_server.h"
#include "net_common.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/wifi_mgmt.h>

#define NET_EVENT_WIFI_MASK (NET_EVENT_WIFI_CONNECT_RESULT | NET_EVENT_WIFI_DISCONNECT_RESULT)

LOG_MODULE_REGISTER(net);

K_SEM_DEFINE(wait_for_disconnect, 0, 1);

static struct net_mgmt_event_callback cb;

static void net_wifi_event_handler(struct net_mgmt_event_callback *cb, uint64_t mgmt_event, struct net_if *iface)
{
    const struct wifi_status *status = (const struct wifi_status *)cb->info;
    switch (mgmt_event)
    {
    case NET_EVENT_WIFI_CONNECT_RESULT:
    {
        if (status->status)
        {
            LOG_ERR("Failed to connect to %s. Error: %d", WIFI_SSID, status->status);
            k_sem_give(&wait_for_disconnect);
        }
        else
        {
            LOG_INF("Connected to %s", WIFI_SSID);
            k_sem_reset(&wait_for_disconnect);
            net_notify_wifi_is_up();
        }
        break;
    }
    case NET_EVENT_WIFI_DISCONNECT_RESULT:
    {
        LOG_INF("Disconnected from %s (reason %d)", WIFI_SSID, status->status);
        k_sem_give(&wait_for_disconnect);
        break;
    }
    default:
        break;
    }
}

void net_start(void)
{

    net_mgmt_init_event_callback(&cb, net_wifi_event_handler, NET_EVENT_WIFI_MASK);
    net_mgmt_add_event_callback(&cb);

    while (1)
    {
        wifi_connect();
        k_sem_take(&wait_for_disconnect, K_FOREVER);
    }
}

K_THREAD_DEFINE(tcp_server_d, 4096, tcp_server_start, NULL, NULL, NULL, 7, 0, 0);
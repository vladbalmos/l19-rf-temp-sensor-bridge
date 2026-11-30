#include "net.h"
#include "wifi_info.h"
#include "wifi.h"
#include "tcp_server.h"
#include "net_common.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/wifi_mgmt.h>

#define NET_EVENT_WIFI_MASK (NET_EVENT_WIFI_CONNECT_RESULT | NET_EVENT_WIFI_DISCONNECT_RESULT)
#define NET_EVENT_L4_MASK (NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED)
#define NET_CONNECT_RETRY_SLEEP_MS 1000

LOG_MODULE_REGISTER(net);

K_SEM_DEFINE(wait_for_disconnect, 0, 1);

static struct net_mgmt_event_callback wifi_cb;
static struct net_mgmt_event_callback l4_cb;

/*
 * True between a successful connect result and the next disconnect.
 * Only touched from net_wifi_event_handler, so it needs no locking.
 */
static bool wifi_connected;

/*
 * Wi-Fi link events: only drive the reconnect loop in net_start().
 * The semaphore is given exactly once per connection attempt: on a failed
 * connect result, or on the disconnect that ends a successful connection.
 */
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
            wifi_connected = false;
            k_sem_give(&wait_for_disconnect);
        }
        else
        {
            LOG_INF("Connected to %s", WIFI_SSID);
            wifi_connected = true;
            k_sem_reset(&wait_for_disconnect);
        }
        break;
    }
    case NET_EVENT_WIFI_DISCONNECT_RESULT:
    {
        /*
         * Some drivers also report a disconnect after a failed connect. That
         * attempt was already ended by its connect result; giving again would
         * make net_start() start a new attempt while the next one is running.
         */
        if (!wifi_connected)
        {
            LOG_DBG("Ignoring disconnect while not connected (reason %d)", status->status);
            break;
        }

        LOG_INF("Disconnected from %s (reason %d)", WIFI_SSID, status->status);
        wifi_connected = false;
        k_sem_give(&wait_for_disconnect);
        break;
    }
    default:
        break;
    }
}

/*
 * Connection manager events: L4_CONNECTED means the interface is up and has
 * an IP address (e.g. DHCP finished); L4_DISCONNECTED means it lost either.
 */
static void net_l4_event_handler(struct net_mgmt_event_callback *cb, uint64_t mgmt_event, struct net_if *iface)
{
    switch (mgmt_event)
    {
    case NET_EVENT_L4_CONNECTED:
    {
        /* Logged so you know where to telnet to (port 23). */
        char addr_str[NET_INET_ADDRSTRLEN] = "unknown";
        struct net_in_addr *addr = net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED);

        if (addr != NULL)
        {
            net_addr_ntop(NET_AF_INET, addr, addr_str, sizeof(addr_str));
        }

        LOG_INF("Network ready, IP address %s", addr_str);
        net_notify_wifi_is_up();
        break;
    }
    case NET_EVENT_L4_DISCONNECTED:
        LOG_INF("Network lost");
        net_notify_wifi_is_down();
        break;
    default:
        break;
    }
}

void net_start(void)
{
    net_mgmt_init_event_callback(&wifi_cb, net_wifi_event_handler, NET_EVENT_WIFI_MASK);
    net_mgmt_add_event_callback(&wifi_cb);

    net_mgmt_init_event_callback(&l4_cb, net_l4_event_handler, NET_EVENT_L4_MASK);
    net_mgmt_add_event_callback(&l4_cb);

    while (1)
    {
        /* A rejected request produces no Wi-Fi event, so don't wait on the semaphore. */
        if (wifi_connect() != 0)
        {
            k_msleep(NET_CONNECT_RETRY_SLEEP_MS);
            continue;
        }

        k_sem_take(&wait_for_disconnect, K_FOREVER);
        k_msleep(NET_CONNECT_RETRY_SLEEP_MS);
    }
}

K_THREAD_DEFINE(tcp_server_d, 4096, tcp_server_start, NULL, NULL, NULL, 7, 0, 0);
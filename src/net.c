#include "net.h"
#include "wifi.h"
#include "tcp_server.h"
#include "net_common.h"
#include "indicator_led.h"

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/wifi_mgmt.h>
#include <zephyr/settings/settings.h>

#define NET_EVENT_WIFI_MASK (NET_EVENT_WIFI_CONNECT_RESULT | NET_EVENT_WIFI_DISCONNECT_RESULT)
#define NET_EVENT_L4_MASK (NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED)
#define NET_CONNECT_RETRY_SLEEP_MS 1000
#define NET_AP_RETRY_SLEEP_MS 5000

LOG_MODULE_REGISTER(net);

K_SEM_DEFINE(wait_for_disconnect, 0, 1);

static struct net_mgmt_event_callback wifi_cb;
static struct net_mgmt_event_callback l4_cb;

/*
 * True between a successful connect result and the next disconnect.
 * Only touched from net_wifi_event_handler, so it needs no locking.
 */
static bool wifi_connected;

/* Station credentials, loaded once at boot. Read-only afterwards. */
static struct wifi_credentials creds;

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
            LOG_ERR("Failed to connect to %s. Error: %d", creds.ssid, status->status);
            wifi_connected = false;
            indicator_led_set_mode(INDICATOR_LED_CONNECTING);
            k_sem_give(&wait_for_disconnect);
        }
        else
        {
            LOG_INF("Connected to %s", creds.ssid);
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

        LOG_INF("Disconnected from %s (reason %d)", creds.ssid, status->status);
        wifi_connected = false;
        indicator_led_set_mode(INDICATOR_LED_CONNECTING);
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
        /* AP mode sets its own LED pattern once the access point is up. */
        if (!net_is_ap_mode())
        {
            indicator_led_set_mode(INDICATOR_LED_CONNECTED);
        }
        net_notify_wifi_is_up();
        break;
    }
    case NET_EVENT_L4_DISCONNECTED:
        LOG_INF("Network lost");
        if (!net_is_ap_mode())
        {
            indicator_led_set_mode(INDICATOR_LED_CONNECTING);
        }
        net_notify_wifi_is_down();
        break;
    default:
        break;
    }
}

/* Keep connecting to the stored network; reconnect after every failure or disconnect. */
static void run_station(void)
{
    indicator_led_set_mode(INDICATOR_LED_CONNECTING);

    while (1)
    {
        /* A rejected request produces no Wi-Fi event, so don't wait on the semaphore. */
        if (wifi_connect(&creds) != 0)
        {
            k_msleep(NET_CONNECT_RETRY_SLEEP_MS);
            continue;
        }

        k_sem_take(&wait_for_disconnect, K_FOREVER);
        k_msleep(NET_CONNECT_RETRY_SLEEP_MS);
    }
}

/*
 * No network to join: run our own access point so the device can be set up
 * through the TCP server. The access point stays up until reboot; the
 * connection manager reports it as "network ready" once it has its address.
 */
static void run_ap(void)
{
    indicator_led_set_mode(INDICATOR_LED_CONNECTING);

    while (wifi_start_ap() != 0)
    {
        k_msleep(NET_AP_RETRY_SLEEP_MS);
    }

    indicator_led_set_mode(INDICATOR_LED_AP);
}

void net_start(void)
{
    int ret;

    net_mgmt_init_event_callback(&wifi_cb, net_wifi_event_handler, NET_EVENT_WIFI_MASK);
    net_mgmt_add_event_callback(&wifi_cb);

    net_mgmt_init_event_callback(&l4_cb, net_l4_event_handler, NET_EVENT_L4_MASK);
    net_mgmt_add_event_callback(&l4_cb);

    /* main also initializes settings, but this thread can start first. No-op when done. */
    ret = settings_subsys_init();
    if (ret != 0)
    {
        LOG_ERR("Failed to initialize settings (%d)", ret);
    }

    /* Must be decided before the network comes up: other threads check it then. */
    ret = wifi_load_credentials(&creds);
    if (ret == 0)
    {
        net_set_ap_mode(false);
        run_station();
    }
    else
    {
        if (ret == -ENOENT)
        {
            LOG_INF("No Wi-Fi network configured, starting AP mode");
        }
        else
        {
            LOG_ERR("Can't use stored Wi-Fi settings (%d), starting AP mode", ret);
        }
        net_set_ap_mode(true);
        run_ap();
    }
}

K_THREAD_DEFINE(tcp_server_d, 4096, tcp_server_start, NULL, NULL, NULL, 7, 0, 0);

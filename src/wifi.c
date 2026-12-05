#include "wifi.h"
#include "wifi_settings.h"

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <zephyr/net/dhcpv4_server.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>

LOG_MODULE_REGISTER(wifi);

/*
 * Read one string setting into buf and NUL-terminate it. Values are stored
 * without a terminator. Returns the length (0 when not set) or a negative error.
 */
static ssize_t load_string(const char *key, char *buf, size_t size)
{
    ssize_t len = settings_load_one(key, buf, size - 1);

    if (len == -ENOENT)
    {
        len = 0;
    }
    if (len < 0)
    {
        LOG_ERR("Failed to read setting '%s' (%d)", key, (int)len);
        return len;
    }
    /* settings_load_one returns the stored length even when it did not fit. */
    if ((size_t)len >= size)
    {
        LOG_ERR("Setting '%s' is too long for Wi-Fi (%d bytes, max %d)", key, (int)len, (int)(size - 1));
        return -EMSGSIZE;
    }

    buf[len] = '\0';
    return len;
}

int wifi_load_credentials(struct wifi_credentials *creds)
{
    ssize_t ssid_len;
    ssize_t psk_len;

    ssid_len = load_string(WIFI_SETTINGS_KEY_SSID, creds->ssid, sizeof(creds->ssid));
    if (ssid_len < 0)
    {
        return (int)ssid_len;
    }
    if (ssid_len == 0)
    {
        return -ENOENT;
    }

    psk_len = load_string(WIFI_SETTINGS_KEY_PSK, creds->psk, sizeof(creds->psk));
    if (psk_len < 0)
    {
        return (int)psk_len;
    }

    return 0;
}

int wifi_connect(const struct wifi_credentials *creds)
{
    struct net_if *iface = net_if_get_default();
    struct wifi_connect_req_params cnx_params = {0};
    int connection_result;

    cnx_params.ssid = (const uint8_t *)creds->ssid;
    cnx_params.ssid_length = strlen(creds->ssid);
    cnx_params.psk = (const uint8_t *)creds->psk;
    cnx_params.psk_length = strlen(creds->psk);

    cnx_params.security = cnx_params.psk_length > 0 ? WIFI_SECURITY_TYPE_PSK : WIFI_SECURITY_TYPE_NONE;
    cnx_params.band = WIFI_FREQ_BAND_2_4_GHZ;
    cnx_params.channel = WIFI_CHANNEL_ANY;
    cnx_params.mfp = WIFI_MFP_OPTIONAL;
    cnx_params.bandwidth = WIFI_FREQ_BANDWIDTH_20MHZ;

    LOG_INF("Attempting to connect to network %s", creds->ssid);
    connection_result = net_mgmt(NET_REQUEST_WIFI_CONNECT,
                                 iface,
                                 &cnx_params,
                                 sizeof(struct wifi_connect_req_params));

    if (connection_result == 0)
    {
        LOG_INF("Connection request sent.");
    }
    else
    {
        LOG_ERR("Connection request failed with error: %d", connection_result);
    }

    return connection_result;
}

int wifi_disconnect(void)
{
    int ret = net_mgmt(NET_REQUEST_WIFI_DISCONNECT, net_if_get_default(), NULL, 0);

    if (ret != 0)
    {
        LOG_ERR("Disconnect request failed with error: %d", ret);
    }

    return ret;
}

bool wifi_link_is_up(void)
{
    struct wifi_iface_status status = {0};

    if (net_mgmt(NET_REQUEST_WIFI_IFACE_STATUS, net_if_get_default(), &status, sizeof(status)) != 0)
    {
        return false;
    }

    return status.state == WIFI_STATE_COMPLETED;
}

/* Safe to call again after a failure: steps that already succeeded are skipped. */
int wifi_start_ap(void)
{
    static bool addr_set;
    struct net_if *iface = net_if_get_default();
    struct wifi_connect_req_params ap_params = {0};
    struct net_in_addr addr;
    struct net_in_addr netmask;
    struct net_in_addr pool_start;
    int ret;

    if (!addr_set)
    {
        if (net_addr_pton(NET_AF_INET, WIFI_AP_ADDR, &addr) != 0 ||
            net_addr_pton(NET_AF_INET, WIFI_AP_NETMASK, &netmask) != 0)
        {
            LOG_ERR("Bad AP address or netmask");
            return -EINVAL;
        }

        /* No DHCP client runs in AP mode, so this stays the only address. */
        if (net_if_ipv4_addr_add(iface, &addr, NET_ADDR_MANUAL, 0) == NULL)
        {
            LOG_ERR("Failed to set AP address %s", WIFI_AP_ADDR);
            return -ENOMEM;
        }
        net_if_ipv4_set_netmask_by_addr(iface, &addr, &netmask);
        addr_set = true;
    }

    ap_params.ssid = (const uint8_t *)WIFI_AP_SSID;
    ap_params.ssid_length = strlen(WIFI_AP_SSID);
    ap_params.psk = (const uint8_t *)WIFI_AP_PSK;
    ap_params.psk_length = strlen(WIFI_AP_PSK);
    ap_params.security = WIFI_SECURITY_TYPE_PSK;
    ap_params.band = WIFI_FREQ_BAND_2_4_GHZ;
    ap_params.channel = WIFI_AP_CHANNEL;
    ap_params.bandwidth = WIFI_FREQ_BANDWIDTH_20MHZ;

    LOG_INF("Starting access point %s", WIFI_AP_SSID);
    ret = net_mgmt(NET_REQUEST_WIFI_AP_ENABLE, iface, &ap_params, sizeof(ap_params));
    if (ret != 0)
    {
        LOG_ERR("Failed to start access point (%d)", ret);
        return ret;
    }

    (void)net_addr_pton(NET_AF_INET, WIFI_AP_POOL_START, &pool_start);
    ret = net_dhcpv4_server_start(iface, &pool_start);
    if (ret != 0 && ret != -EALREADY)
    {
        /* Not fatal: a client can still use a static address in 192.168.4.0/24. */
        LOG_ERR("Failed to start DHCP server (%d)", ret);
    }

    LOG_INF("Access point %s up, address %s", WIFI_AP_SSID, WIFI_AP_ADDR);
    return 0;
}

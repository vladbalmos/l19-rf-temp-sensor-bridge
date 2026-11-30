#include "wifi.h"
#include "wifi_info.h"

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>

LOG_MODULE_REGISTER(wifi);

void wifi_start_ap(void)
{
}

int wifi_connect(void)
{
    struct net_if *iface = net_if_get_default();
    struct wifi_connect_req_params cnx_params = {0};
    int connection_result;

    cnx_params.ssid = WIFI_SSID;
    cnx_params.ssid_length = strlen(cnx_params.ssid);
    cnx_params.psk = WIFI_PSK;
    cnx_params.psk_length = strlen(cnx_params.psk);

    cnx_params.security = WIFI_SECURITY_TYPE_PSK;
    cnx_params.band = WIFI_FREQ_BAND_2_4_GHZ;
    cnx_params.channel = WIFI_CHANNEL_ANY;
    cnx_params.mfp = WIFI_MFP_OPTIONAL;
    cnx_params.bandwidth = WIFI_FREQ_BANDWIDTH_20MHZ;

    LOG_INF("Attempting to connect to network %s", WIFI_SSID);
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
#include "wifi.h"

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>

LOG_MODULE_REGISTER(wifi);

void wifi_connect(const char *ssid, const char *psk)
{
    struct net_if *iface = net_if_get_default();
    struct wifi_connect_req_params cnx_params = {0};

    cnx_params.ssid         = ssid;
    cnx_params.ssid_length  = strlen(cnx_params.ssid);
    cnx_params.psk          = psk;
    cnx_params.psk_length   = strlen(cnx_params.psk);

    cnx_params.security     = WIFI_SECURITY_TYPE_PSK;
    cnx_params.band         = WIFI_FREQ_BAND_2_4_GHZ;
    cnx_params.channel      = WIFI_CHANNEL_ANY;
    cnx_params.mfp          = WIFI_MFP_OPTIONAL;
    cnx_params.bandwidth    = WIFI_FREQ_BANDWIDTH_20MHZ;

    int connection_result = 1;

    while (connection_result != 0)
    {
        LOG_INF("Attempting to connect to network %s", ssid);

        connection_result = net_mgmt(NET_REQUEST_WIFI_CONNECT,
                                     iface,
                                     &cnx_params,
                                     sizeof(struct wifi_connect_req_params));

        if (connection_result != 0)
        {
            LOG_ERR("Connection request failed with error: %d\n", connection_result);
            k_sleep(K_MSEC(1000));
        }
    }

    LOG_INF("Connection succeeded.");
}

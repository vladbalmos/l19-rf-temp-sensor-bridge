#ifndef WIFI_H_
#define WIFI_H_

#include <stdbool.h>
#include <stddef.h>

#include <zephyr/net/wifi.h>

/*
 * Access point started when no SSID is stored, so the device can be set up
 * over the TCP server. Clients get an address by DHCP from WIFI_AP_POOL_START.
 */
#define WIFI_AP_SSID "l19_rf_receiver"
#define WIFI_AP_PSK "receiver01"
#define WIFI_AP_CHANNEL 6
#define WIFI_AP_ADDR "192.168.4.1"
#define WIFI_AP_NETMASK "255.255.255.0"
#define WIFI_AP_POOL_START "192.168.4.10"

/* Station credentials from settings. NUL-terminated; an empty psk means an open network. */
struct wifi_credentials
{
    char ssid[WIFI_SSID_MAX_LEN + 1];
    char psk[WIFI_PSK_MAX_LEN + 1];
};

/*
 * Load the stored station credentials. Returns 0 if an SSID is stored,
 * -ENOENT if none is, or another negative error if the settings can't be
 * read or hold a value too long for Wi-Fi.
 */
int wifi_load_credentials(struct wifi_credentials *creds);

/* Returns 0 if the connect request was accepted; the outcome arrives as a Wi-Fi event. */
int wifi_connect(const struct wifi_credentials *creds);

/*
 * Leave the current network. Returns 0 if the request was accepted; the
 * driver then reports a disconnect result event.
 */
int wifi_disconnect(void);

/*
 * True while the station is associated and its keys are set. Asks the
 * driver, so it also sees a link the driver lost without reporting it
 * (beacon loss when the access point goes away).
 */
bool wifi_link_is_up(void);

/* Give the interface its static address, start the access point and the DHCP server. */
int wifi_start_ap(void);

#endif

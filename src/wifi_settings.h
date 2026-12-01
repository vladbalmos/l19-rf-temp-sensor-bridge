#ifndef WIFI_SETTINGS_H_
#define WIFI_SETTINGS_H_

/*
 * Settings keys for the Wi-Fi credentials. The TCP server writes them, the
 * net thread reads them at boot. No SSID stored means AP mode (see wifi.h).
 */
#define WIFI_SETTINGS_KEY_SSID "ssid"
#define WIFI_SETTINGS_KEY_PSK "psk"

#endif

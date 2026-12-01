#ifndef NET_COMMON_H_
#define NET_COMMON_H_

#include <stdbool.h>

/*
 * "Wi-Fi up" means the interface has an address and servers can listen:
 * connected to a network in station mode, or the access point is running
 * in AP mode. Use net_is_ap_mode() to tell the two apart; the mode is
 * set once at boot, before the first "up".
 */
void net_wait_for_wifi(void);
int net_wifi_is_up(void);
void net_notify_wifi_is_up(void);
void net_notify_wifi_is_down(void);

/* True when no SSID was stored at boot and the device runs its own access point. */
bool net_is_ap_mode(void);
void net_set_ap_mode(bool enabled);
#endif

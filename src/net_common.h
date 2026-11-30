#ifndef NET_COMMON_H_
#define NET_COMMON_H_

void net_wait_for_wifi(void);
int net_wifi_is_up(void);
void net_notify_wifi_is_up(void);
void net_notify_wifi_is_down(void);
#endif
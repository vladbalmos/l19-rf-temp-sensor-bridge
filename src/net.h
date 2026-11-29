#ifndef NET_H_
#define NET_H_

#include <zephyr/logging/log.h>
#include <zephyr/net/wifi_mgmt.h>

static void net_wifi_event_handler(struct net_mgmt_event_callback *cb, uint64_t mgmt_event, struct net_if *iface);
void net_start(void);

#endif
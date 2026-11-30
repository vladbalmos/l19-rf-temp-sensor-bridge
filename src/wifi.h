#ifndef WIFI_H_
#define WIFI_H_

void wifi_start_ap(void);
/* Returns 0 if the connect request was accepted; the outcome arrives as a Wi-Fi event. */
int wifi_connect(void);

#endif
#ifndef MQTT_PUBLISHER_H_
#define MQTT_PUBLISHER_H_

#include "rf_rx.h"

/*
 * Publishes sensor readings to the MQTT broker stored in settings
 * (mqtt_host, mqtt_port; port defaults to 1883). No authentication.
 *
 * Topics, <gw> being this device's MAC address in lowercase hex:
 *
 *   l19rf/<gw>/status          "online" / "offline", retained. "offline" is
 *                              the Last Will, sent by the broker when the
 *                              connection drops.
 *   l19rf/<gw>/info            {"ip":"192.168.1.50","mac":"aa:bb:cc:dd:ee:ff"}, retained,
 *                              sent on every connect.
 *   l19rf/<gw>/gt-wt02/<ch>    one JSON object per reading, retained:
 *
 *   {"channel":1,"id":163,"temperature":21.5,"humidity":45,"humidity_status":"ok",
 *    "battery":"ok","button":false,"rssi":-72,"copies":4,"ip":"192.168.1.50"}
 *
 *   humidity         % or null when the sensor shows LL / HH
 *   humidity_status  "ok", "low" (LL, below 20 %) or "high" (HH, above 90 %)
 *   id               random sensor ID, changes when the batteries are replaced;
 *                    tells apart two sensors on the same channel (e.g. a neighbour's)
 *   button           sent because the sensor's TX button was pressed
 *   rssi             dBm of the strongest copy, or null if not measured
 *   copies           copies of the frame received (signal quality)
 *   ip               this receiver's IP address
 *
 * Home Assistant (MQTT discovery, retained configs under homeassistant/):
 *
 *   "L19 RF receiver" device      IP address (diagnostic)
 *   "GT-WT02 channel N" devices   Temperature, Humidity, Battery (low = on),
 *                                 Signal strength and Sensor ID (diagnostic)
 *
 * A channel's device is announced before its first reading of each
 * connection, so only channels that have a sensor show up. Entities are
 * unavailable while the receiver is offline, and a channel's go unavailable
 * when it has not been heard for HA_EXPIRE_AFTER_S. Humidity is unknown
 * while the sensor shows LL / HH. Two sensors on the same channel share one
 * device; the Sensor ID entity shows which one sent the last reading.
 *
 * The thread starts by itself and waits for the network. In AP mode (no
 * Wi-Fi network configured) it publishes nothing.
 */

/* Queue a reading for publishing. Never blocks; fits rf_rx_set_reading_cb(). */
void mqtt_publisher_submit(const struct rf_rx_reading *reading);

/* Drop the connection and reconnect with the broker currently in settings. */
void mqtt_publisher_reconnect(void);

#endif

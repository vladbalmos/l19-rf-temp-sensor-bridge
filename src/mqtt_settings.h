#ifndef MQTT_SETTINGS_H_
#define MQTT_SETTINGS_H_

/*
 * Settings keys for the MQTT broker. The TCP server writes them, main reads
 * them at startup. Both are stored as strings without a NUL terminator; the
 * port is the decimal text (e.g. "1883"), which getaddrinfo accepts as the
 * service argument.
 */
#define MQTT_SETTINGS_KEY_HOST "mqtt_host"
#define MQTT_SETTINGS_KEY_PORT "mqtt_port"

#endif

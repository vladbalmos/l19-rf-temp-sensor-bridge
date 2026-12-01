#include "tcp_server.h"
#include "net_common.h"
#include "kv_pair.h"
#include "wifi_settings.h"
#include "mqtt_settings.h"
#include "mqtt_publisher.h"

#include <stdbool.h>
#include <string.h>
#include <zephyr/net/socket.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_REGISTER(tcp_server);

#define TCP_SERVER_RETRY_SLEEP_MS 1000
#define PORT 3000

#define CLIENT_RECV_TIMEOUT_S 2
#define CLIENT_DATA_BUFF_LEN 1024
#define TCP_MSG_ERROR_KV_TOO_LARGE "KEY VALUE PAIR IS TOO BIG\n"
#define TCP_MSG_ERROR_KV_DUPLICATE "DUPLICATE KV PAIR\n"
#define TCP_MSG_ERROR_KV_COUNT_EXCEEDED "KV PAIR COUNT EXCEEDED\n"
#define TCP_MSG_ERROR_KV_MALFORMED "MALFORMED KV PAIR\n"
#define TCP_MSG_ERROR_MISSING_CREDENTIALS "MISSING SSID OR PSK\n"
#define TCP_MSG_ERROR_INVALID_MQTT "INVALID MQTT HOST OR PORT\n"
#define TCP_MSG_ERROR_SAVE_FAILED "FAILED TO SAVE SETTINGS\n"
#define TCP_MSG_OK "OK\n"
#define MAX_KV_PAIRS 4

static uint8_t client_buf[CLIENT_DATA_BUFF_LEN];
static struct kv_pair config_kv_pair[MAX_KV_PAIRS];

/*
 * Send the whole buffer, looping over partial sends.
 * Stops at the first error.
 */
static void safe_send(int *client_sock, const char *msg, size_t len)
{
    size_t total_sent = 0;

    while (total_sent < len)
    {
        ssize_t sent = zsock_send(*client_sock, msg + total_sent, len - total_sent, 0);

        if (sent <= 0)
        {
            LOG_ERR("Send failed after %zu/%zu bytes (%d)", total_sent, len, sent < 0 ? -errno : 0);
            return;
        }

        total_sent += (size_t)sent;
    }
}

/* Send a NUL-terminated message. */
static void send_msg(int *client_sock, const char *msg)
{
    safe_send(client_sock, msg, strlen(msg));
}

/*
 * Persist the Wi-Fi credentials. The two keys are written one after the
 * other, so a power loss in between can leave the new SSID with the old PSK.
 */
static int save_wifi_settings(const struct kv_pair *ssid, const struct kv_pair *psk)
{
    int ret = 0;

    ret = settings_save_one(WIFI_SETTINGS_KEY_SSID, ssid->value, ssid->value_len);
    if (ret != 0)
    {
        LOG_ERR("Failed to save '%s' (%d)", WIFI_SETTINGS_KEY_SSID, ret);
        return ret;
    }

    /* An empty PSK (open network) is stored with length 0, which deletes the key. */
    ret = settings_save_one(WIFI_SETTINGS_KEY_PSK, psk->value, psk->value_len);
    if (ret != 0)
    {
        LOG_ERR("Failed to save '%s' (%d)", WIFI_SETTINGS_KEY_PSK, ret);
        return ret;
    }

    return 0;
}

/* True if the value is a decimal port number 1..65535 with no sign, spaces or leading zeros. */
static bool is_valid_port(const struct kv_pair *port)
{
    uint32_t number = 0;

    if (port->value_len == 0 || port->value_len > 5 || port->value[0] == '0')
    {
        return false;
    }

    for (size_t i = 0; i < port->value_len; i++)
    {
        if (port->value[i] < '0' || port->value[i] > '9')
        {
            return false;
        }

        number = number * 10 + (uint32_t)(port->value[i] - '0');
    }

    return number <= UINT16_MAX;
}

/*
 * The MQTT keys are optional, but come as a pair: both present (non-empty
 * host, valid port) or both absent, in which case the stored values are kept.
 */
static bool is_valid_mqtt_request(const struct kv_pair *host, const struct kv_pair *port)
{
    if (host == NULL && port == NULL)
    {
        return true;
    }

    /* An empty host would delete the stored key instead of setting it. */
    return host != NULL && port != NULL && host->value_len > 0 && is_valid_port(port);
}

/* Persist the MQTT broker. Like the Wi-Fi keys, the two writes are not atomic. */
static int save_mqtt_settings(const struct kv_pair *host, const struct kv_pair *port)
{
    int ret = 0;

    ret = settings_save_one(MQTT_SETTINGS_KEY_HOST, host->value, host->value_len);
    if (ret != 0)
    {
        LOG_ERR("Failed to save '%s' (%d)", MQTT_SETTINGS_KEY_HOST, ret);
        return ret;
    }

    ret = settings_save_one(MQTT_SETTINGS_KEY_PORT, port->value, port->value_len);
    if (ret != 0)
    {
        LOG_ERR("Failed to save '%s' (%d)", MQTT_SETTINGS_KEY_PORT, ret);
        return ret;
    }

    return 0;
}

static void process_client(int *client_sock)
{
    const struct kv_pair *ssid = NULL;
    const struct kv_pair *psk = NULL;
    const struct kv_pair *mqtt_host = NULL;
    const struct kv_pair *mqtt_port = NULL;
    ssize_t received = 0;
    uint16_t message_len = 0;
    size_t kv_pairs_count = 0;
    int kv_parse_result = 0;

    received = zsock_recv(*client_sock, &message_len, sizeof(message_len), ZSOCK_MSG_WAITALL);
    if (received != sizeof(message_len))
    {
        LOG_ERR("Unable to read payload size: %zd", received);
        return;
    }
    message_len = net_ntohs(message_len);

    /* No reply: the caller closes the socket. */
    if (message_len > (CLIENT_DATA_BUFF_LEN - 1))
    {
        LOG_ERR("Payload size too big: %d. Max: %d", message_len, CLIENT_DATA_BUFF_LEN - 1);
        return;
    }

    /* Block until exactly message_len bytes arrive; bytes after them are left unread. */
    if (message_len > 0)
    {
        received = zsock_recv(*client_sock, client_buf, message_len, ZSOCK_MSG_WAITALL);
        if (received != message_len)
        {
            LOG_ERR("Incomplete payload: got %zd of %d bytes (%d)", received, message_len,
                    received < 0 ? -errno : 0);
            return;
        }
    }
    client_buf[message_len] = '\0';

    kv_pair_init(config_kv_pair, MAX_KV_PAIRS);
    kv_parse_result = kv_parse(config_kv_pair, &kv_pairs_count, (size_t)MAX_KV_PAIRS, client_buf, message_len);

    if (kv_parse_result < 0)
    {
        const char *msg = NULL;

        switch (kv_parse_result)
        {
        case -EMSGSIZE:
            msg = TCP_MSG_ERROR_KV_TOO_LARGE;
            break;
        case -EEXIST:
            msg = TCP_MSG_ERROR_KV_DUPLICATE;
            break;
        case -ENOBUFS:
            msg = TCP_MSG_ERROR_KV_COUNT_EXCEEDED;
            break;
        default:
            /* -EINVAL, and any error kv_parse adds later. */
            msg = TCP_MSG_ERROR_KV_MALFORMED;
            break;
        }

        LOG_ERR("Failed to parse key value pairs (%d)", kv_parse_result);
        send_msg(client_sock, msg);
        return;
    }

    for (size_t i = 0; i < kv_pairs_count; i++)
    {
        LOG_INF("%s: %s", (const char *)config_kv_pair[i].key, (const char *)config_kv_pair[i].value);
    }

    /* Any keys other than these are ignored. */
    ssid = kv_find(config_kv_pair, kv_pairs_count, WIFI_SETTINGS_KEY_SSID);
    psk = kv_find(config_kv_pair, kv_pairs_count, WIFI_SETTINGS_KEY_PSK);
    mqtt_host = kv_find(config_kv_pair, kv_pairs_count, MQTT_SETTINGS_KEY_HOST);
    mqtt_port = kv_find(config_kv_pair, kv_pairs_count, MQTT_SETTINGS_KEY_PORT);

    /* An empty SSID counts as missing: saving it would delete the stored one. */
    if (ssid == NULL || ssid->value_len == 0 || psk == NULL)
    {
        LOG_ERR("Request is missing '%s' or '%s'", WIFI_SETTINGS_KEY_SSID, WIFI_SETTINGS_KEY_PSK);
        send_msg(client_sock, TCP_MSG_ERROR_MISSING_CREDENTIALS);
        return;
    }

    /* Validate everything before saving anything, so a bad request changes nothing. */
    if (!is_valid_mqtt_request(mqtt_host, mqtt_port))
    {
        LOG_ERR("Request needs both '%s' and '%s' (port 1-65535), or neither",
                MQTT_SETTINGS_KEY_HOST, MQTT_SETTINGS_KEY_PORT);
        send_msg(client_sock, TCP_MSG_ERROR_INVALID_MQTT);
        return;
    }

    if (save_wifi_settings(ssid, psk) != 0)
    {
        send_msg(client_sock, TCP_MSG_ERROR_SAVE_FAILED);
        return;
    }

    LOG_INF("Saved Wi-Fi settings for network %s", (const char *)ssid->value);

    if (mqtt_host != NULL)
    {
        if (save_mqtt_settings(mqtt_host, mqtt_port) != 0)
        {
            send_msg(client_sock, TCP_MSG_ERROR_SAVE_FAILED);
            return;
        }

        LOG_INF("Saved MQTT broker %s:%s", (const char *)mqtt_host->value, (const char *)mqtt_port->value);
        mqtt_publisher_reconnect();
    }

    if (net_is_ap_mode())
    {
        /* The Wi-Fi mode is only chosen at boot. */
        LOG_INF("Reboot to leave AP mode and join %s", (const char *)ssid->value);
    }
    send_msg(client_sock, TCP_MSG_OK);
}

static void handle_clients(int *sock)
{
    struct net_sockaddr client_addr;
    net_socklen_t client_addr_len = 0;
    struct net_sockaddr_in *sin = NULL;
    struct zsock_timeval tv = {
        .tv_sec = CLIENT_RECV_TIMEOUT_S,
        .tv_usec = 0};
    char addr_str[NET_INET_ADDRSTRLEN] = {0};
    int client = 0;

    while (1)
    {
        client_addr_len = sizeof(client_addr);
        client = zsock_accept(*sock, &client_addr, &client_addr_len);

        if (client < 0)
        {
            LOG_ERR("TCP accept error (%d)", -errno);
            return;
        }

        if (zsock_setsockopt(client, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &tv, sizeof(tv)) < 0)
        {
            LOG_ERR("Failed to set receive timeout on client: %d", -errno);
            zsock_close(client);
            continue;
        }

        sin = net_sin(&client_addr);
        zsock_inet_ntop(NET_AF_INET, &sin->sin_addr, addr_str, sizeof(addr_str));
        LOG_INF("Client %s connected", addr_str);

        process_client(&client);

        zsock_close(client);
    }
}

void tcp_server_start(void)
{
    struct net_sockaddr_in addr = {
        .sin_family = NET_AF_INET,
        .sin_port = net_htons(PORT),
        .sin_addr.s_addr = net_htonl(NET_INADDR_ANY),
    };
    int server_socket;
    int result = 0;

    /*
     * main also initializes settings, but this thread can start first.
     * The call is a no-op once settings are initialized. If it fails,
     * saving reports an error to the client.
     */
    result = settings_subsys_init();
    if (result != 0)
    {
        LOG_ERR("Failed to initialize settings (%d)", result);
    }

    while (1)
    {
        LOG_INF("Waiting for wifi");
        net_wait_for_wifi();

        LOG_INF("Starting TCP server");
        server_socket = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);

        if (server_socket < 0)
        {
            LOG_ERR("Failed to create socket: %d", -errno);
            k_msleep(TCP_SERVER_RETRY_SLEEP_MS);
            continue;
        }

        result = zsock_bind(server_socket, (struct net_sockaddr *)&addr, sizeof(addr));
        if (result < 0)
        {
            LOG_ERR("Failed to bind socket: %d", -errno);
            zsock_close(server_socket);
            k_msleep(TCP_SERVER_RETRY_SLEEP_MS);
            continue;
        }

        result = zsock_listen(server_socket, 1);
        if (result < 0)
        {
            LOG_ERR("Failed to listen: %d", -errno);
            zsock_close(server_socket);
            k_msleep(TCP_SERVER_RETRY_SLEEP_MS);
            continue;
        }

        LOG_INF("Waiting for clients");
        handle_clients(&server_socket);
        zsock_close(server_socket);
        k_msleep(TCP_SERVER_RETRY_SLEEP_MS);
    }
}
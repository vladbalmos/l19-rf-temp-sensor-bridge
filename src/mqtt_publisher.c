/*
 * MQTT publisher for sensor readings. See mqtt_publisher.h for the topics
 * and payload.
 *
 *   rf_rx thread --submit--> reading_queue --> publisher thread --> broker
 *
 * The publisher thread owns the MQTT client: it waits for the network,
 * reads the broker from settings, connects, then publishes queued readings
 * and keeps the connection alive. Any error drops the connection and it
 * starts over after a growing delay (RETRY_MIN_MS up to RETRY_MAX_MS).
 *
 * The broker is read from settings on every connection attempt, and the
 * TCP config server calls mqtt_publisher_reconnect() after saving a new one.
 *
 * Shell: mqtt status | reconnect
 */

#include "mqtt_publisher.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/mqtt.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include "kv_pair.h"
#include "mqtt_settings.h"
#include "net_common.h"

LOG_MODULE_REGISTER(mqtt_publisher, LOG_LEVEL_INF);

/*
 * TEMPORARY: broker used while no mqtt_host is stored. Remove this define
 * to publish only when a host has been configured.
 */
#define MQTT_FALLBACK_HOST "192.168.1.25"
#define MQTT_DEFAULT_PORT "1883"

#define TOPIC_ROOT "l19rf"

#define THREAD_STACK_SIZE 3072
#define THREAD_PRIORITY 7

#define READING_QUEUE_LEN 8
/* Readings that waited longer than this for a connection are dropped as stale. */
#define READING_MAX_AGE_MS (10 * 60 * 1000)

#define CONNACK_TIMEOUT_MS 5000
/* Longest wait for a reading before servicing the socket and keep-alive. */
#define LOOP_INTERVAL_MS 200
#define RETRY_MIN_MS 2000
#define RETRY_MAX_MS 60000
/* How often to look for a broker again when none is configured. */
#define NO_BROKER_RECHECK_MS 30000

/* 6-byte MAC address as hex. */
#define GATEWAY_ID_LEN 12

enum pub_state
{
    PUB_WAITING_NETWORK,
    PUB_NO_BROKER,
    PUB_CONNECTING,
    PUB_CONNECTED,
    PUB_RETRY_WAIT,
};

struct queued_reading
{
    struct rf_rx_reading reading;
    int64_t received_ms;
};

K_MSGQ_DEFINE(reading_queue, sizeof(struct queued_reading), READING_QUEUE_LEN, 4);

/* Cuts short the publisher's waits and makes it reconnect. */
static K_SEM_DEFINE(wake_sem, 0, 1);
static atomic_t reconnect_requested;

static atomic_t published_count;
static atomic_t dropped_count;

/* Shared with the shell. */
static K_MUTEX_DEFINE(status_lock);
static enum pub_state state = PUB_WAITING_NETWORK;
static char host[KV_VALUE_MAX_LEN];
static char port[KV_VALUE_MAX_LEN];
static int last_error;

/* Publisher thread only. */
static struct mqtt_client client;
static struct net_sockaddr_storage broker_addr;
static uint8_t rx_buf[128];
static uint8_t tx_buf[384];
static char payload[256];
static char topic[64];
static char gateway_id[GATEWAY_ID_LEN + 1];
static char client_id[sizeof("l19rf-") + GATEWAY_ID_LEN];
static char status_topic[sizeof(TOPIC_ROOT "//status") + GATEWAY_ID_LEN];
static struct mqtt_topic will_topic;
static struct mqtt_utf8 will_message;
/* Set by the event handler, which only runs inside mqtt_* calls on this thread. */
static bool connected;
static bool session_ended;

static const char *state_str(enum pub_state s)
{
    switch (s)
    {
    case PUB_WAITING_NETWORK:
        return "waiting for network";
    case PUB_NO_BROKER:
        return "no broker configured";
    case PUB_CONNECTING:
        return "connecting";
    case PUB_CONNECTED:
        return "connected";
    case PUB_RETRY_WAIT:
        return "waiting to retry";
    default:
        return "?";
    }
}

static void set_state(enum pub_state new_state, int error)
{
    k_mutex_lock(&status_lock, K_FOREVER);
    state = new_state;
    if (error != 0)
    {
        last_error = error;
    }
    k_mutex_unlock(&status_lock);
}

/* ───────────────────────────── settings ───────────────────────────── */

/* Load a string setting into buf as a NUL-terminated string. False if missing, empty or too long. */
static bool load_setting(const char *key, char *buf, size_t size)
{
    ssize_t len = settings_load_one(key, buf, size - 1);

    if (len < 0 && len != -ENOENT)
    {
        LOG_ERR("Failed to read setting '%s' (%d)", key, (int)len);
    }
    if (len <= 0)
    {
        return false;
    }
    /* settings_load_one returns the stored length even when it did not fit. */
    if ((size_t)len >= size)
    {
        LOG_ERR("Setting '%s' is too long (%d bytes)", key, (int)len);
        return false;
    }

    buf[len] = '\0';
    return true;
}

/* Read the broker into host / port. False if there is none to use. */
static bool load_broker(void)
{
    char new_host[KV_VALUE_MAX_LEN];
    char new_port[KV_VALUE_MAX_LEN];

    if (!load_setting(MQTT_SETTINGS_KEY_HOST, new_host, sizeof(new_host)))
    {
#ifdef MQTT_FALLBACK_HOST
        strcpy(new_host, MQTT_FALLBACK_HOST);
#else
        return false;
#endif
    }

    if (!load_setting(MQTT_SETTINGS_KEY_PORT, new_port, sizeof(new_port)))
    {
        strcpy(new_port, MQTT_DEFAULT_PORT);
    }

    k_mutex_lock(&status_lock, K_FOREVER);
    strcpy(host, new_host);
    strcpy(port, new_port);
    k_mutex_unlock(&status_lock);
    return true;
}

/* ───────────────────────────── helpers ───────────────────────────── */

/* Client ID and status topic from the MAC address, so every receiver gets its own. */
static void make_ids(void)
{
    struct net_linkaddr *mac = net_if_get_link_addr(net_if_get_default());
    size_t n = (mac != NULL) ? MIN(mac->len, GATEWAY_ID_LEN / 2) : 0;

    if (n == 0)
    {
        strcpy(gateway_id, "unknown");
    }
    for (size_t i = 0; i < n; i++)
    {
        snprintk(&gateway_id[2 * i], 3, "%02x", mac->addr[i]);
    }

    snprintk(client_id, sizeof(client_id), "l19rf-%s", gateway_id);
    snprintk(status_topic, sizeof(status_topic), TOPIC_ROOT "/%s/status", gateway_id);
}

/* This receiver's IPv4 address as a JSON value: a quoted string, or null. */
static void format_ip_json(char *buf, size_t size)
{
    char addr_str[NET_INET_ADDRSTRLEN];
    struct net_in_addr *addr = net_if_ipv4_get_global_addr(net_if_get_default(), NET_ADDR_PREFERRED);

    if (addr == NULL || net_addr_ntop(NET_AF_INET, addr, addr_str, sizeof(addr_str)) == NULL)
    {
        snprintk(buf, size, "null");
        return;
    }
    snprintk(buf, size, "\"%s\"", addr_str);
}

static int format_reading(const struct rf_rx_reading *reading, char *buf, size_t size)
{
    const struct gt_wt02_reading *s = &reading->sensor;
    char humidity[8];
    const char *humidity_status = "ok";
    char rssi[8];
    char ip[NET_INET_ADDRSTRLEN + 2];

    /* LL / HH only say the humidity is out of the sensor's range. */
    if (s->humidity == GT_WT02_HUMIDITY_LOW || s->humidity == GT_WT02_HUMIDITY_HIGH)
    {
        snprintk(humidity, sizeof(humidity), "null");
        humidity_status = (s->humidity == GT_WT02_HUMIDITY_LOW) ? "low" : "high";
    }
    else
    {
        snprintk(humidity, sizeof(humidity), "%u", s->humidity);
    }

    if (reading->rssi_dbm == RF_RX_RSSI_NONE)
    {
        snprintk(rssi, sizeof(rssi), "null");
    }
    else
    {
        snprintk(rssi, sizeof(rssi), "%d", reading->rssi_dbm);
    }

    format_ip_json(ip, sizeof(ip));

    return snprintk(buf, size,
                    "{\"channel\":%u,\"id\":%u,\"temperature\":%s%d.%d,\"humidity\":%s,"
                    "\"humidity_status\":\"%s\",\"battery\":\"%s\",\"button\":%s,"
                    "\"rssi\":%s,\"copies\":%u,\"ip\":%s}",
                    s->channel, s->id, s->temp_dc < 0 ? "-" : "", abs(s->temp_dc) / 10, abs(s->temp_dc) % 10,
                    humidity, humidity_status, s->battery_low ? "low" : "ok", s->button ? "true" : "false", rssi,
                    reading->copies, ip);
}

/* ───────────────────────────── MQTT ───────────────────────────── */

static void mqtt_evt_handler(struct mqtt_client *c, const struct mqtt_evt *evt)
{
    ARG_UNUSED(c);

    switch (evt->type)
    {
    case MQTT_EVT_CONNACK:
        if (evt->result != 0)
        {
            LOG_ERR("Broker refused the connection (return code %d)", evt->result);
            session_ended = true;
            break;
        }
        connected = true;
        break;
    case MQTT_EVT_DISCONNECT:
        connected = false;
        session_ended = true;
        break;
    default:
        break;
    }
}

static int resolve_broker(const char *broker_host, const char *broker_port)
{
    struct zsock_addrinfo hints = {
        .ai_family = NET_AF_INET,
        .ai_socktype = NET_SOCK_STREAM,
    };
    struct zsock_addrinfo *res = NULL;
    int ret = zsock_getaddrinfo(broker_host, broker_port, &hints, &res);

    if (ret != 0 || res == NULL)
    {
        LOG_ERR("Cannot resolve MQTT broker %s:%s (%d)", broker_host, broker_port, ret);
        return -EHOSTUNREACH;
    }

    memset(&broker_addr, 0, sizeof(broker_addr));
    memcpy(&broker_addr, res->ai_addr, MIN((size_t)res->ai_addrlen, sizeof(broker_addr)));
    zsock_freeaddrinfo(res);
    return 0;
}

static int publish(const char *topic_name, const char *data, size_t len, bool retain)
{
    struct mqtt_publish_param param = {0};

    param.message.topic.topic.utf8 = (const uint8_t *)topic_name;
    param.message.topic.topic.size = strlen(topic_name);
    param.message.topic.qos = MQTT_QOS_0_AT_MOST_ONCE;
    param.message.payload.data = (uint8_t *)data;
    param.message.payload.len = len;
    param.retain_flag = retain ? 1 : 0;

    return mqtt_publish(&client, &param);
}

/* Open the connection and wait for the broker to accept it. */
static int broker_connect(void)
{
    int64_t deadline;
    int ret;

    mqtt_client_init(&client);
    client.broker = &broker_addr;
    client.evt_cb = mqtt_evt_handler;
    client.client_id.utf8 = (const uint8_t *)client_id;
    client.client_id.size = strlen(client_id);
    client.protocol_version = MQTT_VERSION_3_1_1;
    client.clean_session = 1;
    client.rx_buf = rx_buf;
    client.rx_buf_size = sizeof(rx_buf);
    client.tx_buf = tx_buf;
    client.tx_buf_size = sizeof(tx_buf);
    client.transport.type = MQTT_TRANSPORT_NON_SECURE;

    /* The broker publishes "offline" for us if the connection drops. */
    will_topic.topic.utf8 = (const uint8_t *)status_topic;
    will_topic.topic.size = strlen(status_topic);
    will_topic.qos = MQTT_QOS_1_AT_LEAST_ONCE;
    will_message.utf8 = (const uint8_t *)"offline";
    will_message.size = strlen("offline");
    client.will_topic = &will_topic;
    client.will_message = &will_message;
    client.will_retain = 1;

    connected = false;
    session_ended = false;

    ret = mqtt_connect(&client);
    if (ret != 0)
    {
        LOG_ERR("Cannot connect to MQTT broker (%d)", ret);
        return ret;
    }

    deadline = k_uptime_get() + CONNACK_TIMEOUT_MS;
    while (!connected && !session_ended)
    {
        int64_t left = deadline - k_uptime_get();
        struct zsock_pollfd fds = {
            .fd = client.transport.tcp.sock,
            .events = ZSOCK_POLLIN,
        };

        if (left <= 0)
        {
            LOG_ERR("MQTT broker did not answer the connect request");
            ret = -ETIMEDOUT;
            break;
        }

        ret = zsock_poll(&fds, 1, (int)left);
        if (ret < 0)
        {
            ret = -errno;
            break;
        }
        if (ret > 0)
        {
            ret = mqtt_input(&client);
            if (ret != 0)
            {
                break;
            }
        }
    }

    if (!connected)
    {
        mqtt_abort(&client);
        return ret != 0 ? ret : -ECONNREFUSED;
    }
    return 0;
}

static int publish_reading(const struct queued_reading *item)
{
    int64_t age_ms = k_uptime_get() - item->received_ms;
    uint8_t channel = item->reading.sensor.channel;
    int len;
    int ret;

    if (age_ms > READING_MAX_AGE_MS)
    {
        LOG_WRN("Dropping channel %u reading, %d s old", channel, (int)(age_ms / 1000));
        atomic_inc(&dropped_count);
        return 0;
    }

    len = format_reading(&item->reading, payload, sizeof(payload));
    if (len < 0 || (size_t)len >= sizeof(payload))
    {
        LOG_ERR("Payload too long (%d)", len);
        atomic_inc(&dropped_count);
        return 0;
    }

    snprintk(topic, sizeof(topic), TOPIC_ROOT "/%s/gt-wt02/%u", gateway_id, channel);
    ret = publish(topic, payload, (size_t)len, true);
    if (ret != 0)
    {
        LOG_ERR("Publish to %s failed (%d)", topic, ret);
        atomic_inc(&dropped_count);
        return ret;
    }

    atomic_inc(&published_count);
    LOG_INF("Published %s", topic);
    LOG_DBG("%s", payload);
    return 0;
}

/* Publish readings and keep the connection alive. Returns why it stopped. */
static int run_session(void)
{
    int ret = publish(status_topic, "online", strlen("online"), true);

    if (ret != 0)
    {
        return ret;
    }

    for (;;)
    {
        struct queued_reading item;
        struct zsock_pollfd fds = {
            .fd = client.transport.tcp.sock,
            .events = ZSOCK_POLLIN,
        };

        if (!net_wifi_is_up())
        {
            return -ENETDOWN;
        }
        if (atomic_cas(&reconnect_requested, 1, 0))
        {
            LOG_INF("Reconnect requested");
            return 0;
        }

        if (k_msgq_get(&reading_queue, &item, K_MSEC(LOOP_INTERVAL_MS)) == 0)
        {
            ret = publish_reading(&item);
            if (ret != 0)
            {
                return ret;
            }
        }

        ret = zsock_poll(&fds, 1, 0);
        if (ret < 0)
        {
            return -errno;
        }
        if (ret > 0)
        {
            /* Also returns the error when the broker closed the connection. */
            ret = mqtt_input(&client);
            if (ret != 0)
            {
                return ret;
            }
        }
        if (!connected)
        {
            return -ENOTCONN;
        }

        ret = mqtt_live(&client);
        if (ret != 0 && ret != -EAGAIN)
        {
            return ret;
        }

        /* One ping is outstanding normally; a second means the first got no answer. */
        if (client.unacked_ping > 1)
        {
            LOG_ERR("MQTT broker stopped answering pings");
            return -ETIMEDOUT;
        }
    }
}

/* Sleep, but wake up early for a reconnect request. */
static void wait_ms(uint32_t ms)
{
    (void)k_sem_take(&wake_sem, K_MSEC(ms));
}

static void mqtt_publisher_thread(void *p1, void *p2, void *p3)
{
    uint32_t retry_ms = RETRY_MIN_MS;
    char broker_host[KV_VALUE_MAX_LEN];
    char broker_port[KV_VALUE_MAX_LEN];
    int ret;

    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    /* main also initializes settings, but this thread can start first. No-op when done. */
    ret = settings_subsys_init();
    if (ret != 0)
    {
        LOG_ERR("Failed to initialize settings (%d)", ret);
    }

    for (;;)
    {
        set_state(PUB_WAITING_NETWORK, 0);
        net_wait_for_wifi();
        atomic_clear(&reconnect_requested);

        if (!load_broker())
        {
            set_state(PUB_NO_BROKER, 0);
            /* Nowhere to send them. */
            k_msgq_purge(&reading_queue);
            wait_ms(NO_BROKER_RECHECK_MS);
            continue;
        }

        k_mutex_lock(&status_lock, K_FOREVER);
        strcpy(broker_host, host);
        strcpy(broker_port, port);
        k_mutex_unlock(&status_lock);

        set_state(PUB_CONNECTING, 0);
        make_ids();
        ret = resolve_broker(broker_host, broker_port);
        if (ret == 0)
        {
            ret = broker_connect();
        }

        if (ret == 0)
        {
            set_state(PUB_CONNECTED, 0);
            LOG_INF("Connected to MQTT broker %s:%s as %s", broker_host, broker_port, client_id);
            retry_ms = RETRY_MIN_MS;

            ret = run_session();
            mqtt_abort(&client);
            if (ret == 0)
            {
                /* Asked to reconnect: no need to wait. */
                continue;
            }
            LOG_WRN("MQTT connection lost (%d)", ret);
        }

        set_state(PUB_RETRY_WAIT, ret);
        wait_ms(retry_ms);
        retry_ms = MIN(retry_ms * 2, RETRY_MAX_MS);
    }
}

K_THREAD_DEFINE(mqtt_publisher_tid, THREAD_STACK_SIZE, mqtt_publisher_thread, NULL, NULL, NULL, THREAD_PRIORITY, 0,
                0);

/* ───────────────────────────── API ───────────────────────────── */

void mqtt_publisher_submit(const struct rf_rx_reading *reading)
{
    struct queued_reading item = {
        .reading = *reading,
        .received_ms = k_uptime_get(),
    };

    /* Full: drop the oldest, the newest reading matters more. */
    while (k_msgq_put(&reading_queue, &item, K_NO_WAIT) != 0)
    {
        struct queued_reading oldest;

        if (k_msgq_get(&reading_queue, &oldest, K_NO_WAIT) == 0)
        {
            atomic_inc(&dropped_count);
        }
    }
}

void mqtt_publisher_reconnect(void)
{
    atomic_set(&reconnect_requested, 1);
    k_sem_give(&wake_sem);
}

/* ───────────────────────────── shell ───────────────────────────── */

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
    enum pub_state s;
    char h[KV_VALUE_MAX_LEN];
    char p[KV_VALUE_MAX_LEN];
    int err;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    k_mutex_lock(&status_lock, K_FOREVER);
    s = state;
    strcpy(h, host);
    strcpy(p, port);
    err = last_error;
    k_mutex_unlock(&status_lock);

    shell_print(sh, "State       %s", state_str(s));
    shell_print(sh, "Broker      %s:%s", h[0] != '\0' ? h : "-", p[0] != '\0' ? p : "-");
    shell_print(sh, "Last error  %d", err);
    shell_print(sh, "Published   %d", (int)atomic_get(&published_count));
    shell_print(sh, "Dropped     %d", (int)atomic_get(&dropped_count));
    shell_print(sh, "Queued      %u", k_msgq_num_used_get(&reading_queue));
    return 0;
}

static int cmd_reconnect(const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    mqtt_publisher_reconnect();
    shell_print(sh, "Reconnecting with the broker from settings");
    return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_mqtt,
                               SHELL_CMD_ARG(status, NULL, "Show connection state and counters", cmd_status, 1, 0),
                               SHELL_CMD_ARG(reconnect, NULL, "Reload the broker from settings and reconnect",
                                             cmd_reconnect, 1, 0),
                               SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(mqtt, &sub_mqtt, "MQTT publisher", NULL);

/*
 * 433 MHz sensor receiver.
 *
 *   CC1101 (OOK, async serial) --GDO2--> edge ISR --rows--> thread --> latest reading
 *
 * The ISR measures how long each high/low level lasted and feeds the
 * GT-WT02 pulse demodulator. Rows with a plausible length go through a
 * message queue to a thread, which checks the checksum, drops the repeated
 * copies of a transmission and logs new readings.
 *
 * Shell: rx start | stop | last | stats | raw
 */

#include "rf_rx.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include "cc1101.h"

LOG_MODULE_REGISTER(rf_rx, LOG_LEVEL_INF);

#define ROW_QUEUE_LEN 8
#define RX_THREAD_STACK_SIZE 1536
#define RX_THREAD_PRIORITY 6

/* A transmission repeats the frame several times; treat copies within this window as one. */
#define REPEAT_WINDOW_MS 3000

/* The ISR keeps the last RAW_LEN levels. A row this long or longer freezes a copy for 'rx raw'. */
#define RAW_LEN 128
#define RAW_MIN_BITS 20
#define RAW_HIGH BIT(31)

struct row
{
    uint64_t bits;
    uint8_t nbits;
};

K_MSGQ_DEFINE(row_queue, sizeof(struct row), ROW_QUEUE_LEN, 8);
static K_MUTEX_DEFINE(control_lock);

/* ISR state. Only touched by the ISR while the interrupt is enabled. */
static struct gpio_callback gdo2_cb;
static struct gt_wt02_ppm ppm;
static uint32_t last_edge_cycles;
static int last_level;
static uint32_t raw_ring[RAW_LEN];
static uint32_t raw_head;
static volatile uint32_t edge_count;
static volatile uint32_t queue_drops;

/* Raw capture of the last long row, shared between ISR and shell. */
static struct k_spinlock raw_lock;
static uint32_t raw_capture[RAW_LEN];
static uint8_t raw_capture_bits;
static bool raw_capture_valid;

/* Decoded data, shared between the thread and readers. */
static struct k_spinlock data_lock;
static bool running;
static bool have_latest;
static struct gt_wt02_reading latest;
static uint64_t latest_frame;
static int64_t latest_time;
static struct
{
    uint32_t rows;
    uint32_t decoded;
    uint32_t repeats;
    uint32_t bad_checksum;
    uint32_t bad_range;
} stats;

/* ───────────────────────────── ISR ───────────────────────────── */

static void gdo2_edge(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
    uint32_t now = k_cycle_get_32();
    int level = cc1101_gdo2_get();
    uint32_t us = k_cyc_to_us_floor32(now - last_edge_cycles);
    struct row row;

    ARG_UNUSED(port);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);

    last_edge_cycles = now;
    edge_count++;

    if (level < 0 || level == last_level)
    {
        /* An edge was missed, so this duration belongs to no known level. */
        gt_wt02_ppm_reset(&ppm);
        last_level = level;
        return;
    }
    last_level = level;

    /* The level that just ended is the opposite of the current one. */
    raw_ring[raw_head++ % RAW_LEN] = (level ? 0 : RAW_HIGH) | MIN(us, RAW_HIGH - 1);

    if (!gt_wt02_ppm_feed(&ppm, !level, us, &row.bits, &row.nbits))
    {
        return;
    }

    if (row.nbits >= RAW_MIN_BITS)
    {
        K_SPINLOCK(&raw_lock)
        {
            for (int i = 0; i < RAW_LEN; i++)
            {
                raw_capture[i] = raw_ring[(raw_head + i) % RAW_LEN];
            }
            raw_capture_bits = row.nbits;
            raw_capture_valid = true;
        }
    }

    if (row.nbits == GT_WT02_FRAME_BITS || row.nbits == GT_WT02_FRAME_BITS_LONG)
    {
        if (k_msgq_put(&row_queue, &row, K_NO_WAIT) != 0)
        {
            queue_drops++;
        }
    }
}

/* ───────────────────────────── decoding thread ───────────────────────────── */

static void format_temp(char *buf, size_t len, int16_t temp_dc)
{
    snprintk(buf, len, "%s%d.%d C", temp_dc < 0 ? "-" : "", abs(temp_dc) / 10, abs(temp_dc) % 10);
}

static void format_humidity(char *buf, size_t len, uint8_t humidity)
{
    if (humidity == GT_WT02_HUMIDITY_LOW)
    {
        snprintk(buf, len, "LL (below 20%%)");
    }
    else if (humidity == GT_WT02_HUMIDITY_HIGH)
    {
        snprintk(buf, len, "HH (above 90%%)");
    }
    else
    {
        snprintk(buf, len, "%u%%", humidity);
    }
}

static void handle_row(const struct row *row)
{
    struct gt_wt02_reading reading;
    enum gt_wt02_result result = gt_wt02_decode(row->bits, row->nbits, &reading);
    uint64_t frame = gt_wt02_frame(row->bits);
    int64_t now = k_uptime_get();
    bool is_new = false;

    K_SPINLOCK(&data_lock)
    {
        stats.rows++;
        if (result == GT_WT02_ERR_CHECKSUM)
        {
            stats.bad_checksum++;
        }
        else if (result == GT_WT02_ERR_RANGE)
        {
            stats.bad_range++;
        }
        else if (result == GT_WT02_OK)
        {
            stats.decoded++;
            if (have_latest && frame == latest_frame && now - latest_time < REPEAT_WINDOW_MS)
            {
                stats.repeats++;
            }
            else
            {
                latest = reading;
                latest_frame = frame;
                have_latest = true;
                is_new = true;
            }
            latest_time = now;
        }
    }

    if (is_new)
    {
        char temp[16];
        char humidity[24];

        format_temp(temp, sizeof(temp), reading.temp_dc);
        format_humidity(humidity, sizeof(humidity), reading.humidity);
        LOG_INF("GT-WT02 id 0x%02x ch %u: %s, %s, battery %s%s", reading.id, reading.channel, temp, humidity,
                reading.battery_low ? "LOW" : "ok", reading.button ? " (button)" : "");
    }
    else if (result != GT_WT02_OK)
    {
        LOG_DBG("%u-bit row rejected: %s", row->nbits, gt_wt02_result_str(result));
    }
}

static void rf_rx_thread(void *p1, void *p2, void *p3)
{
    struct row row;

    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    for (;;)
    {
        k_msgq_get(&row_queue, &row, K_FOREVER);
        handle_row(&row);
    }
}

K_THREAD_DEFINE(rf_rx_tid, RX_THREAD_STACK_SIZE, rf_rx_thread, NULL, NULL, NULL, RX_THREAD_PRIORITY, 0, 0);

/* ───────────────────────────── control ───────────────────────────── */

int rf_rx_start(void)
{
    int ret;

    k_mutex_lock(&control_lock, K_FOREVER);

    /* Reconfiguring the chip toggles GDO2; keep the ISR out of it. */
    cc1101_gdo2_irq_disable(&gdo2_cb);
    running = false;

    ret = cc1101_configure_ook_rx();
    if (ret == 0)
    {
        ret = cc1101_start_rx();
    }
    if (ret == 0)
    {
        gt_wt02_ppm_reset(&ppm);
        last_level = cc1101_gdo2_get();
        last_edge_cycles = k_cycle_get_32();
        ret = cc1101_gdo2_irq_enable(&gdo2_cb, gdo2_edge);
    }

    if (ret == 0)
    {
        running = true;
        LOG_INF("Listening for GT-WT02 sensors on 433.92 MHz");
    }
    else
    {
        LOG_ERR("Failed to start receiver (%d)", ret);
    }

    k_mutex_unlock(&control_lock);
    return ret;
}

int rf_rx_stop(void)
{
    int ret;
    int idle_ret;

    k_mutex_lock(&control_lock, K_FOREVER);
    ret = cc1101_gdo2_irq_disable(&gdo2_cb);
    running = false;
    idle_ret = cc1101_strobe(CC1101_SIDLE, NULL);
    k_mutex_unlock(&control_lock);

    return ret != 0 ? ret : idle_ret;
}

int rf_rx_get_latest(struct gt_wt02_reading *reading, int64_t *age_ms)
{
    int ret = -ENODATA;

    K_SPINLOCK(&data_lock)
    {
        if (have_latest)
        {
            *reading = latest;
            if (age_ms != NULL)
            {
                *age_ms = k_uptime_get() - latest_time;
            }
            ret = 0;
        }
    }
    return ret;
}

/* ───────────────────────────── shell ───────────────────────────── */

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
    int ret = rf_rx_start();

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if (ret != 0)
    {
        shell_error(sh, "Start failed (%d)", ret);
        return ret;
    }
    shell_print(sh, "Receiving. New readings are logged; press the sensor's TX button to send one now.");
    return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
    int ret = rf_rx_stop();

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if (ret != 0)
    {
        shell_error(sh, "Stop failed (%d)", ret);
        return ret;
    }
    shell_print(sh, "Receiver stopped, CC1101 in IDLE");
    return 0;
}

static int cmd_last(const struct shell *sh, size_t argc, char **argv)
{
    struct gt_wt02_reading reading;
    int64_t age_ms;
    char temp[16];
    char humidity[24];

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if (rf_rx_get_latest(&reading, &age_ms) != 0)
    {
        shell_print(sh, "Nothing received yet");
        return 0;
    }

    format_temp(temp, sizeof(temp), reading.temp_dc);
    format_humidity(humidity, sizeof(humidity), reading.humidity);
    shell_print(sh, "ID          0x%02x", reading.id);
    shell_print(sh, "Channel     %u", reading.channel);
    shell_print(sh, "Temperature %s", temp);
    shell_print(sh, "Humidity    %s", humidity);
    shell_print(sh, "Battery     %s", reading.battery_low ? "LOW" : "ok");
    shell_print(sh, "Button      %s", reading.button ? "pressed" : "no");
    shell_print(sh, "Received    %d s ago", (int)(age_ms / 1000));
    return 0;
}

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
    static uint32_t prev_edges;
    static int64_t prev_time;
    uint32_t edges = edge_count;
    int64_t now = k_uptime_get();
    uint8_t marc = 0xFF;
    bool is_running = false;
    uint32_t rows = 0;
    uint32_t decoded = 0;
    uint32_t repeats = 0;
    uint32_t bad_checksum = 0;
    uint32_t bad_range = 0;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    K_SPINLOCK(&data_lock)
    {
        is_running = running;
        rows = stats.rows;
        decoded = stats.decoded;
        repeats = stats.repeats;
        bad_checksum = stats.bad_checksum;
        bad_range = stats.bad_range;
    }

    shell_print(sh, "Receiver      %s", is_running ? "running" : "stopped");
    if (cc1101_read_status_reg(CC1101_MARCSTATE, &marc) == 0)
    {
        shell_print(sh, "MARCSTATE     %s", cc1101_marcstate_name(marc));
    }
    if (prev_time != 0 && now > prev_time)
    {
        shell_print(sh, "GDO2 edges/s  %u (since last 'rx stats')",
                    (unsigned int)((uint64_t)(edges - prev_edges) * 1000 / (uint64_t)(now - prev_time)));
    }
    shell_print(sh, "GDO2 edges    %u", edges);
    shell_print(sh, "Rows 37/39b   %u", rows);
    shell_print(sh, "  decoded     %u (%u were repeats)", decoded, repeats);
    shell_print(sh, "  bad checksum %u", bad_checksum);
    shell_print(sh, "  out of range %u", bad_range);
    shell_print(sh, "Queue drops   %u", queue_drops);

    prev_edges = edges;
    prev_time = now;
    return 0;
}

static int cmd_raw(const struct shell *sh, size_t argc, char **argv)
{
    uint32_t capture[RAW_LEN];
    uint8_t bits = 0;
    bool valid = false;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    K_SPINLOCK(&raw_lock)
    {
        valid = raw_capture_valid;
        bits = raw_capture_bits;
        memcpy(capture, raw_capture, sizeof(capture));
    }

    if (!valid)
    {
        shell_print(sh, "No row of %d+ bits seen yet. Press the sensor's TX button.", RAW_MIN_BITS);
        return 0;
    }

    shell_print(sh, "Last %d levels up to the end of a %u-bit row (H = carrier, L = gap, us):", RAW_LEN, bits);
    for (int i = 0; i < RAW_LEN; i += 8)
    {
        char line[96];
        int pos = 0;

        for (int j = i; j < i + 8 && j < RAW_LEN; j++)
        {
            pos += snprintk(&line[pos], sizeof(line) - pos, "%c%6u ", (capture[j] & RAW_HIGH) ? 'H' : 'L',
                            (unsigned int)(capture[j] & ~RAW_HIGH));
        }
        shell_print(sh, "%s", line);
    }
    return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
    sub_rx,
    SHELL_CMD_ARG(start, NULL, "Configure the CC1101 for OOK and start decoding", cmd_start, 1, 0),
    SHELL_CMD_ARG(stop, NULL, "Stop decoding and put the CC1101 in IDLE", cmd_stop, 1, 0),
    SHELL_CMD_ARG(last, NULL, "Show the latest GT-WT02 reading", cmd_last, 1, 0),
    SHELL_CMD_ARG(stats, NULL, "Show edge rate and decoder counters", cmd_stats, 1, 0),
    SHELL_CMD_ARG(raw, NULL, "Show pulse timings of the last long row", cmd_raw, 1, 0),
    SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(rx, &sub_rx, "433 MHz sensor receiver (GT-WT02)", NULL);

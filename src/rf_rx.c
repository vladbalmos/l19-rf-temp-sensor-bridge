/*
 * 433 MHz sensor receiver.
 *
 *   CC1101 (OOK, async serial) --GDO2--> edge ISR --rows--> thread --> latest reading
 *                                            |                 ^
 *                                       pulse started          | peak RSSI
 *                                            v                 |
 *                                       RSSI thread --SPI read-+
 *
 * The ISR measures how long each high/low level lasted and feeds the
 * GT-WT02 pulse demodulator. Rows with a plausible length go through a
 * message queue to a thread, which checks the checksum, drops the repeated
 * copies of a transmission and logs new readings. Once a transmission is
 * over, its reading goes to the callback set with rf_rx_set_reading_cb().
 *
 * Signal strength: the CC1101's RSSI register is live, so it shows the
 * sensor only while a pulse is on the air and the noise floor in the gaps.
 * SPI cannot be used from the ISR, so when a pulse starts in a row that
 * already looks like a frame, the ISR wakes a high-priority thread that
 * reads RSSI while the pulse is still on. The strongest sample travels with
 * the row to the decoding thread.
 *
 * Shell: rx start | stop | last | stats | raw
 */

#include "rf_rx.h"
#include "status_led.h"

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

/*
 * Rows this long or longer go to the decoding thread even when they are not
 * 37/39 bits, so it can log them. Noise almost never makes this many valid
 * bits in a row, so a long row of the wrong length means a sensor whose
 * frame the demodulator split or merged.
 */
#define DIAG_MIN_BITS RAW_MIN_BITS
#define RAW_HIGH BIT(31)

/*
 * RSSI sampling. Pulses only trigger a sample once the row has this many
 * bits, so noise (which rarely makes even a few valid bits) costs nothing.
 */
#define RSSI_MIN_BITS 8
/*
 * Wait this long after the pulse starts before reading, so the RSSI has
 * settled on the carrier. Pulses are about 500 us; check 'rx raw' for the
 * real width before raising it.
 */
#define RSSI_SETTLE_US 100
#define RSSI_THREAD_STACK_SIZE 1024
/* Cooperative, so it runs as soon as the ISR wakes it, ahead of all preemptible threads. */
#define RSSI_THREAD_PRIORITY K_PRIO_COOP(4)

struct row
{
    uint64_t bits;
    uint8_t nbits;
    int16_t rssi_dbm; /* strongest sample during the row's pulses, or RF_RX_RSSI_NONE */
};

K_MSGQ_DEFINE(row_queue, sizeof(struct row), ROW_QUEUE_LEN, 8);
static K_MUTEX_DEFINE(control_lock);

/* Wakes the RSSI thread. Max count 1: pulses arriving while it is busy are skipped. */
static K_SEM_DEFINE(rssi_sem, 0, 1);
/* Strongest RSSI of the row in progress. Written by the RSSI thread, taken by the ISR at row end. */
static atomic_t row_rssi_peak = ATOMIC_INIT(RF_RX_RSSI_NONE);
static volatile uint32_t rssi_samples;
static volatile uint32_t rssi_late;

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
/* latest has not been handed to reading_cb yet. Only the decoding thread touches it. */
static bool latest_pending;
static rf_rx_reading_cb_t volatile reading_cb;
static struct rf_rx_reading latest;
static uint64_t latest_frame;
static int64_t latest_time;
static struct
{
    uint32_t rows;
    uint32_t decoded;
    uint32_t repeats;
    uint32_t bad_checksum;
    uint32_t bad_range;
    uint32_t other_len; /* rows of DIAG_MIN_BITS+ bits that are not 37/39 */
} stats;

/* Last rejected row, so a sensor's repeated copies of it are logged once. Decoding thread only. */
static uint64_t last_reject_bits;
static uint8_t last_reject_nbits;
static int64_t last_reject_time;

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
        atomic_set(&row_rssi_peak, RF_RX_RSSI_NONE);
        last_level = level;
        return;
    }
    last_level = level;

    /* The level that just ended is the opposite of the current one. */
    raw_ring[raw_head++ % RAW_LEN] = (level ? 0 : RAW_HIGH) | MIN(us, RAW_HIGH - 1);

    if (!gt_wt02_ppm_feed(&ppm, !level, us, &row.bits, &row.nbits))
    {
        /* A pulse just started inside what looks like a frame: measure it. */
        if (level == 1 && ppm.nbits >= RSSI_MIN_BITS)
        {
            k_sem_give(&rssi_sem);
        }
        return;
    }

    /* The row ended: it takes the peak, and the next row starts without one. */
    row.rssi_dbm = (int16_t)atomic_set(&row_rssi_peak, RF_RX_RSSI_NONE);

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

    if (row.nbits >= DIAG_MIN_BITS)
    {
        if (k_msgq_put(&row_queue, &row, K_NO_WAIT) != 0)
        {
            queue_drops++;
        }
    }
}

/* ───────────────────────────── RSSI thread ───────────────────────────── */

static void rssi_thread(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    for (;;)
    {
        atomic_val_t peak;
        int dbm;

        k_sem_take(&rssi_sem, K_FOREVER);
        k_busy_wait(RSSI_SETTLE_US);

        /*
         * Keep the sample only if the pulse was on both before and after
         * the read. Otherwise it may contain the gap's noise floor.
         */
        if (cc1101_gdo2_get() != 1 || cc1101_read_rssi_dbm(&dbm) != 0 || cc1101_gdo2_get() != 1)
        {
            rssi_late++;
            continue;
        }
        rssi_samples++;

        do
        {
            peak = atomic_get(&row_rssi_peak);
            if (dbm <= peak)
            {
                break;
            }
        } while (!atomic_cas(&row_rssi_peak, peak, dbm));
    }
}

K_THREAD_DEFINE(rssi_tid, RSSI_THREAD_STACK_SIZE, rssi_thread, NULL, NULL, NULL, RSSI_THREAD_PRIORITY, 0, 0);

/* ───────────────────────────── decoding thread ───────────────────────────── */

static void format_rssi(char *buf, size_t len, int16_t rssi_dbm)
{
    if (rssi_dbm == RF_RX_RSSI_NONE)
    {
        snprintk(buf, len, "not measured");
    }
    else
    {
        snprintk(buf, len, "%d dBm", rssi_dbm);
    }
}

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

static void emit_reading(const struct rf_rx_reading *reading)
{
    rf_rx_reading_cb_t cb = reading_cb;

    if (cb != NULL)
    {
        cb(reading);
    }
}

/*
 * Diagnostics: say why a long row did not decode, with the fields it would
 * have had, so a sensor that never shows up can be told apart from noise.
 * Debug level: set the module to LOG_LEVEL_DBG above to see these.
 */
static void log_rejected(const struct row *row, enum gt_wt02_result result, int64_t now)
{
    struct gt_wt02_reading f;
    uint64_t frame = gt_wt02_frame(row->bits);
    char temp[16];
    char rssi[16];
    bool repeat = row->bits == last_reject_bits && row->nbits == last_reject_nbits &&
                  now - last_reject_time < REPEAT_WINDOW_MS;

    last_reject_bits = row->bits;
    last_reject_nbits = row->nbits;
    last_reject_time = now;
    if (repeat)
    {
        LOG_DBG("Same row rejected again");
        return;
    }

    format_rssi(rssi, sizeof(rssi), row->rssi_dbm);

    if (result == GT_WT02_ERR_LENGTH)
    {
        LOG_DBG("Ignored %u-bit row %08x%08x (not 37/39 bits), RSSI %s", row->nbits, (uint32_t)(row->bits >> 32),
                (uint32_t)row->bits, rssi);
        return;
    }

    gt_wt02_unpack(frame, &f);
    format_temp(temp, sizeof(temp), f.temp_dc);
    LOG_DBG("Rejected %u-bit row %02x%08x: %s. Fields: id 0x%02x ch %u %s %u%% bat %s%s, checksum %02x (calc %02x), "
            "RSSI %s",
            row->nbits, (uint32_t)(frame >> 32), (uint32_t)frame, gt_wt02_result_str(result), f.id, f.channel, temp,
            f.humidity, f.battery_low ? "LOW" : "ok", f.button ? " (button)" : "", (unsigned int)(frame & 0x3F),
            gt_wt02_checksum(frame), rssi);
}

static void handle_row(const struct row *row)
{
    struct gt_wt02_reading reading;
    enum gt_wt02_result result = gt_wt02_decode(row->bits, row->nbits, &reading);
    uint64_t frame = gt_wt02_frame(row->bits);
    int64_t now = k_uptime_get();
    bool is_new = false;
    /* A different frame ends the previous transmission early. */
    struct rf_rx_reading finished;
    bool have_finished = false;

    K_SPINLOCK(&data_lock)
    {
        if (result == GT_WT02_ERR_LENGTH)
        {
            stats.other_len++;
        }
        else
        {
            stats.rows++;
        }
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
                if (latest.copies < UINT8_MAX)
                {
                    latest.copies++;
                }
                /* RF_RX_RSSI_NONE is INT16_MIN, so any measured value wins. */
                latest.rssi_dbm = MAX(latest.rssi_dbm, row->rssi_dbm);
            }
            else
            {
                if (latest_pending)
                {
                    finished = latest;
                    have_finished = true;
                }
                latest.sensor = reading;
                latest.rssi_dbm = row->rssi_dbm;
                latest.copies = 1;
                latest_frame = frame;
                have_latest = true;
                latest_pending = true;
                is_new = true;
            }
            latest_time = now;
        }
    }

    if (have_finished)
    {
        emit_reading(&finished);
    }

    if (is_new)
    {
        char temp[16];
        char humidity[24];
        char rssi[16];

        /* Once per transmission; the sensor's repeated copies don't flash again. */
        status_led_flash();

        format_temp(temp, sizeof(temp), reading.temp_dc);
        format_humidity(humidity, sizeof(humidity), reading.humidity);
        format_rssi(rssi, sizeof(rssi), row->rssi_dbm);
        LOG_INF("GT-WT02 id 0x%02x ch %u: %s, %s, battery %s%s, RSSI %s", reading.id, reading.channel, temp,
                humidity, reading.battery_low ? "LOW" : "ok", reading.button ? " (button)" : "", rssi);
    }
    else if (result != GT_WT02_OK)
    {
        log_rejected(row, result, now);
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
        k_timeout_t timeout = K_FOREVER;
        bool pending = false;
        int64_t last_copy = 0;

        K_SPINLOCK(&data_lock)
        {
            pending = latest_pending;
            last_copy = latest_time;
        }

        /* The transmission is over once no copy arrived for the repeat window. */
        if (pending)
        {
            int64_t left = last_copy + REPEAT_WINDOW_MS - k_uptime_get();

            if (left <= 0)
            {
                struct rf_rx_reading finished;

                K_SPINLOCK(&data_lock)
                {
                    finished = latest;
                    latest_pending = false;
                }
                emit_reading(&finished);
                continue;
            }
            timeout = K_MSEC(left);
        }

        if (k_msgq_get(&row_queue, &row, timeout) == 0)
        {
            handle_row(&row);
        }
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
        atomic_set(&row_rssi_peak, RF_RX_RSSI_NONE);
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

void rf_rx_set_reading_cb(rf_rx_reading_cb_t cb)
{
    reading_cb = cb;
}

int rf_rx_get_latest(struct rf_rx_reading *reading, int64_t *age_ms)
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
    struct rf_rx_reading reading;
    int64_t age_ms;
    char temp[16];
    char humidity[24];
    char rssi[16];

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if (rf_rx_get_latest(&reading, &age_ms) != 0)
    {
        shell_print(sh, "Nothing received yet");
        return 0;
    }

    format_temp(temp, sizeof(temp), reading.sensor.temp_dc);
    format_humidity(humidity, sizeof(humidity), reading.sensor.humidity);
    format_rssi(rssi, sizeof(rssi), reading.rssi_dbm);
    shell_print(sh, "ID          0x%02x", reading.sensor.id);
    shell_print(sh, "Channel     %u", reading.sensor.channel);
    shell_print(sh, "Temperature %s", temp);
    shell_print(sh, "Humidity    %s", humidity);
    shell_print(sh, "Battery     %s", reading.sensor.battery_low ? "LOW" : "ok");
    shell_print(sh, "Button      %s", reading.sensor.button ? "pressed" : "no");
    shell_print(sh, "RSSI        %s (strongest of %u copies)", rssi, reading.copies);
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
    uint32_t other_len = 0;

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
        other_len = stats.other_len;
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
    shell_print(sh, "Rows %d+b other %u (wrong length)", DIAG_MIN_BITS, other_len);
    shell_print(sh, "Queue drops   %u", queue_drops);
    /* Many 'pulse ended' samples mean RSSI_SETTLE_US is too long for the sensor's pulses. */
    shell_print(sh, "RSSI samples  %u (%u skipped: pulse ended before the read)", rssi_samples, rssi_late);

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

/*
 * Shell commands for poking at the CC1101 and checking that it works:
 *
 *   cc1101 selftest      run every hardware check and print a summary
 *   cc1101 info          chip ID, state, frequency, GDO levels
 *   cc1101 rssi [s]      enter RX and print the signal level for s seconds
 *   cc1101 sleep         power the chip down (for measuring sleep current)
 *   cc1101 reset | dump | freq [hz] | read <addr> | write <addr> <val> | strobe <cmd>
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_string_conv.h>

#include "cc1101.h"

#define SELFTEST_GDO0_WINDOW_US 2000
#define SELFTEST_GDO0_TOLERANCE_PCT 15
#define SELFTEST_RSSI_SAMPLES 20

static const char *const status_state_names[] = {
    "IDLE", "RX", "TX", "FSTXON", "CALIBRATE", "SETTLING", "RXFIFO_OVERFLOW", "TXFIFO_UNDERFLOW",
};

static int parse_u8(const struct shell *sh, const char *str, uint8_t *out)
{
    int err = 0;
    unsigned long value = shell_strtoul(str, 0, &err);

    if (err != 0 || value > 0xFF)
    {
        shell_error(sh, "Invalid byte value: %s", str);
        return -EINVAL;
    }
    *out = (uint8_t)value;
    return 0;
}

static int print_error(const struct shell *sh, const char *what, int ret)
{
    shell_error(sh, "%s failed (%d)", what, ret);
    return ret;
}

/* ───────────────────────────── selftest ───────────────────────────── */

struct selftest
{
    const struct shell *sh;
    int passed;
    int failed;
};

static bool check(struct selftest *t, bool ok, const char *name, const char *fmt, ...)
{
    char detail[96];
    va_list args;

    va_start(args, fmt);
    vsnprintf(detail, sizeof(detail), fmt, args);
    va_end(args);

    if (ok)
    {
        t->passed++;
        shell_print(t->sh, "  [PASS] %-22s %s", name, detail);
    }
    else
    {
        t->failed++;
        shell_error(t->sh, "  [FAIL] %-22s %s", name, detail);
    }
    return ok;
}

static bool selftest_reset(struct selftest *t)
{
    int ret = cc1101_reset();

    return check(t, ret == 0, "reset / chip ready",
                 ret == 0 ? "CHIP_RDYn low, crystal oscillator running"
                          : "no ready status (%d): check VCC, CSN, MISO, crystal",
                 ret);
}

static bool selftest_chip_id(struct selftest *t)
{
    uint8_t partnum = 0xFF;
    uint8_t version = 0xFF;
    int ret = cc1101_read_status_reg(CC1101_PARTNUM, &partnum);

    if (ret == 0)
    {
        ret = cc1101_read_status_reg(CC1101_VERSION, &version);
    }
    if (ret != 0)
    {
        return check(t, false, "chip ID", "SPI error %d", ret);
    }
    if (version == 0x00)
    {
        return check(t, false, "chip ID", "everything reads 0x00: MISO stuck low or not connected");
    }
    if (version == 0xFF)
    {
        return check(t, false, "chip ID", "everything reads 0xFF: MISO stuck high or chip not driving it");
    }
    return check(t, partnum == CC1101_PARTNUM_EXPECTED, "chip ID",
                 "PARTNUM 0x%02x, VERSION 0x%02x (genuine 0x14, clones often 0x04)", partnum, version);
}

static bool selftest_registers(struct selftest *t)
{
    static const uint8_t regs[] = {CC1101_SYNC1, CC1101_SYNC0, CC1101_PKTLEN, CC1101_ADDR, CC1101_CHANNR};
    static const uint8_t patterns[] = {0x00, 0xFF, 0x55, 0xAA};
    static const uint8_t burst_out[] = {0x12, 0x34, 0x56};
    uint8_t burst_in[sizeof(burst_out)] = {0};
    int ret;

    for (size_t p = 0; p < ARRAY_SIZE(patterns); p++)
    {
        for (size_t r = 0; r < ARRAY_SIZE(regs); r++)
        {
            uint8_t readback = 0;

            ret = cc1101_write_reg(regs[r], patterns[p]);
            if (ret == 0)
            {
                ret = cc1101_read_reg(regs[r], &readback);
            }
            if (ret != 0 || readback != patterns[p])
            {
                return check(t, false, "register write/read", "reg 0x%02x wrote 0x%02x read 0x%02x (err %d)",
                             regs[r], patterns[p], readback, ret);
            }
        }
    }
    check(t, true, "register write/read", "%u registers x %u patterns", (unsigned)ARRAY_SIZE(regs),
          (unsigned)ARRAY_SIZE(patterns));

    ret = cc1101_write_burst(CC1101_SYNC1, burst_out, sizeof(burst_out));
    if (ret == 0)
    {
        ret = cc1101_read_burst(CC1101_SYNC1, burst_in, sizeof(burst_in));
    }
    return check(t, ret == 0 && memcmp(burst_in, burst_out, sizeof(burst_out)) == 0, "burst write/read",
                 "read %02x %02x %02x, expected 12 34 56", burst_in[0], burst_in[1], burst_in[2]);
}

/* Force a GDO pin low and high through IOCFGx and check the Pico sees it. */
static bool selftest_gdo_wire(struct selftest *t, const char *name, uint8_t iocfg_reg, int (*get)(void))
{
    int low;
    int high;

    cc1101_write_reg(iocfg_reg, CC1101_GDO_HW_0);
    k_busy_wait(20);
    low = get();
    cc1101_write_reg(iocfg_reg, CC1101_GDO_HW_0 | CC1101_GDO_INV);
    k_busy_wait(20);
    high = get();

    return check(t, low == 0 && high == 1, name, "forced low reads %d, forced high reads %d", low, high);
}

static bool selftest_crystal(struct selftest *t)
{
    const uint32_t expected = CC1101_XOSC_HZ / 192;
    const uint32_t tolerance = expected * SELFTEST_GDO0_TOLERANCE_PCT / 100;
    uint32_t hz = 0;
    int ret;

    cc1101_write_reg(CC1101_IOCFG0, CC1101_GDO_CLK_XOSC_192);
    k_busy_wait(20);
    ret = cc1101_measure_gdo0_hz(SELFTEST_GDO0_WINDOW_US, &hz);

    return check(t, ret == 0 && hz + tolerance >= expected && hz <= expected + tolerance, "crystal (GDO0 clock)",
                 "%u Hz on GDO0 = %u.%u MHz crystal (expect ~26 MHz)", hz, hz * 192 / 1000000,
                 (hz * 192 / 100000) % 10);
}

static bool selftest_rf(struct selftest *t)
{
    uint8_t marc = 0xFF;
    int ret = cc1101_set_frequency(CC1101_DEFAULT_FREQ_HZ);

    if (ret == 0)
    {
        ret = cc1101_strobe(CC1101_SCAL, NULL);
    }
    if (ret == 0)
    {
        ret = cc1101_wait_marcstate(CC1101_MARC_IDLE, 10, &marc);
    }
    if (!check(t, ret == 0, "synthesizer calibration", "MARCSTATE %s after SCAL", cc1101_marcstate_name(marc)))
    {
        return false;
    }

    ret = cc1101_write_reg(CC1101_IOCFG2, CC1101_GDO_PLL_LOCK);
    if (ret == 0)
    {
        ret = cc1101_strobe(CC1101_SRX, NULL);
    }
    if (ret == 0)
    {
        ret = cc1101_wait_marcstate(CC1101_MARC_RX, 10, &marc);
    }
    if (!check(t, ret == 0, "enter RX", "MARCSTATE %s after SRX", cc1101_marcstate_name(marc)))
    {
        return false;
    }

    k_busy_wait(200);
    return check(t, cc1101_gdo2_get() == 1, "PLL lock (GDO2)", "lock detector %s at 433.92 MHz",
                 cc1101_gdo2_get() == 1 ? "high" : "LOW");
}

static void selftest_rssi(struct selftest *t)
{
    int min = 0;
    int max = 0;
    int sum = 0;
    int count = 0;

    for (int i = 0; i < SELFTEST_RSSI_SAMPLES; i++)
    {
        int dbm;

        k_msleep(5);
        if (cc1101_read_rssi_dbm(&dbm) != 0)
        {
            continue;
        }
        if (count == 0 || dbm < min)
        {
            min = dbm;
        }
        if (count == 0 || dbm > max)
        {
            max = dbm;
        }
        sum += dbm;
        count++;
    }

    if (count == 0)
    {
        check(t, false, "RSSI", "could not read RSSI");
        return;
    }
    shell_print(t->sh, "  [INFO] %-22s avg %d dBm, min %d, max %d (quiet room: roughly -105 to -85)", "RSSI noise floor",
                sum / count, min, max);
}

static int cmd_selftest(const struct shell *sh, size_t argc, char **argv)
{
    struct selftest t = {.sh = sh};

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    shell_print(sh, "CC1101 self-test");

    if (!selftest_reset(&t) || !selftest_chip_id(&t))
    {
        shell_error(sh, "SPI link not working, skipping remaining tests");
        goto out;
    }

    if (selftest_registers(&t))
    {
        /* Back to reset values: GDO2 = CHIP_RDYn, GDO0 = CLK_XOSC/192. */
        cc1101_reset();
        check(&t, cc1101_gdo2_get() == 0, "GDO2 CHIP_RDYn", "reads %d in IDLE (expect 0)", cc1101_gdo2_get());
        selftest_gdo_wire(&t, "GDO2 wire", CC1101_IOCFG2, cc1101_gdo2_get);
        selftest_gdo_wire(&t, "GDO0 wire", CC1101_IOCFG0, cc1101_gdo0_get);
        selftest_crystal(&t);
        if (selftest_rf(&t))
        {
            selftest_rssi(&t);
        }
    }

out:
    cc1101_strobe(CC1101_SIDLE, NULL);
    cc1101_reset();
    cc1101_set_frequency(CC1101_DEFAULT_FREQ_HZ);

    if (t.failed == 0)
    {
        shell_print(sh, "Result: all %d checks passed. Next: 'cc1101 rssi' and press a 433 MHz remote nearby.",
                    t.passed);
    }
    else
    {
        shell_error(sh, "Result: %d passed, %d FAILED", t.passed, t.failed);
    }
    return t.failed == 0 ? 0 : -EIO;
}

/* ───────────────────────────── other commands ───────────────────────────── */

static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t status;
    uint8_t partnum;
    uint8_t version;
    uint8_t marc;
    uint32_t freq;
    int ret;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    ret = cc1101_wait_ready();
    if (ret != 0)
    {
        return print_error(sh, "Waiting for chip ready", ret);
    }

    ret = cc1101_strobe(CC1101_SNOP, &status);
    if (ret == 0)
    {
        ret = cc1101_read_status_reg(CC1101_PARTNUM, &partnum);
    }
    if (ret == 0)
    {
        ret = cc1101_read_status_reg(CC1101_VERSION, &version);
    }
    if (ret == 0)
    {
        ret = cc1101_read_status_reg(CC1101_MARCSTATE, &marc);
    }
    if (ret == 0)
    {
        ret = cc1101_get_frequency(&freq);
    }
    if (ret != 0)
    {
        return print_error(sh, "Reading chip info", ret);
    }

    shell_print(sh, "PARTNUM   0x%02x", partnum);
    shell_print(sh, "VERSION   0x%02x", version);
    shell_print(sh, "Status    0x%02x (%s, FIFO %u)", status,
                status_state_names[(status & CC1101_STATUS_STATE_MASK) >> CC1101_STATUS_STATE_SHIFT],
                status & CC1101_STATUS_FIFO_MASK);
    shell_print(sh, "MARCSTATE %s", cc1101_marcstate_name(marc));
    shell_print(sh, "Frequency %u.%03u MHz", freq / 1000000, (freq / 1000) % 1000);
    shell_print(sh, "GDO0 %d, GDO2 %d", cc1101_gdo0_get(), cc1101_gdo2_get());
    return 0;
}

static int cmd_reset(const struct shell *sh, size_t argc, char **argv)
{
    int ret = cc1101_reset();

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if (ret == 0)
    {
        ret = cc1101_set_frequency(CC1101_DEFAULT_FREQ_HZ);
    }
    if (ret != 0)
    {
        return print_error(sh, "Reset", ret);
    }
    shell_print(sh, "Reset done, frequency set to 433.920 MHz");
    return 0;
}

static int cmd_dump(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t regs[CC1101_CONFIG_REG_COUNT];
    int ret = cc1101_read_burst(0x00, regs, sizeof(regs));

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    if (ret != 0)
    {
        return print_error(sh, "Reading registers", ret);
    }
    shell_hexdump(sh, regs, sizeof(regs));
    return 0;
}

static int cmd_read(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t addr;
    uint8_t val;
    int ret;

    ARG_UNUSED(argc);

    if (parse_u8(sh, argv[1], &addr) != 0)
    {
        return -EINVAL;
    }

    if (addr < CC1101_CONFIG_REG_COUNT)
    {
        ret = cc1101_read_reg(addr, &val);
    }
    else if (addr >= CC1101_PARTNUM && addr <= CC1101_RCCTRL0_STATUS)
    {
        ret = cc1101_read_status_reg(addr, &val);
    }
    else
    {
        shell_error(sh, "Address must be 0x00-0x2e (config) or 0x30-0x3d (status)");
        return -EINVAL;
    }

    if (ret != 0)
    {
        return print_error(sh, "Read", ret);
    }
    shell_print(sh, "0x%02x = 0x%02x", addr, val);
    return 0;
}

static int cmd_write(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t addr;
    uint8_t val;
    int ret;

    ARG_UNUSED(argc);

    if (parse_u8(sh, argv[1], &addr) != 0 || parse_u8(sh, argv[2], &val) != 0)
    {
        return -EINVAL;
    }
    if (addr >= CC1101_CONFIG_REG_COUNT)
    {
        shell_error(sh, "Only config registers 0x00-0x2e are writable");
        return -EINVAL;
    }

    ret = cc1101_write_reg(addr, val);
    if (ret != 0)
    {
        return print_error(sh, "Write", ret);
    }
    return 0;
}

static int cmd_strobe(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t cmd;
    uint8_t status;
    int ret;

    ARG_UNUSED(argc);

    if (parse_u8(sh, argv[1], &cmd) != 0)
    {
        return -EINVAL;
    }
    if (cmd < CC1101_SRES || cmd > CC1101_SNOP)
    {
        shell_error(sh, "Strobe must be 0x30-0x3d");
        return -EINVAL;
    }

    ret = cc1101_strobe(cmd, &status);
    if (ret != 0)
    {
        return print_error(sh, "Strobe", ret);
    }
    shell_print(sh, "Status 0x%02x", status);
    return 0;
}

static int cmd_freq(const struct shell *sh, size_t argc, char **argv)
{
    uint32_t hz;
    int ret;

    if (argc > 1)
    {
        int err = 0;
        unsigned long value = shell_strtoul(argv[1], 0, &err);

        /* The 433 MHz module only works in the 387-464 MHz band. */
        if (err != 0 || value < 387000000UL || value > 464000000UL)
        {
            shell_error(sh, "Frequency must be 387000000-464000000 Hz");
            return -EINVAL;
        }
        ret = cc1101_set_frequency((uint32_t)value);
        if (ret != 0)
        {
            return print_error(sh, "Setting frequency", ret);
        }
    }

    ret = cc1101_get_frequency(&hz);
    if (ret != 0)
    {
        return print_error(sh, "Reading frequency", ret);
    }
    shell_print(sh, "Frequency %u.%03u MHz", hz / 1000000, (hz / 1000) % 1000);
    return 0;
}

static int cmd_rssi(const struct shell *sh, size_t argc, char **argv)
{
    int seconds = 10;
    int peak = -200;
    int ret;

    if (argc > 1)
    {
        int err = 0;

        seconds = (int)shell_strtoul(argv[1], 0, &err);
        if (err != 0 || seconds < 1 || seconds > 600)
        {
            shell_error(sh, "Duration must be 1-600 seconds");
            return -EINVAL;
        }
    }

    ret = cc1101_start_rx();
    if (ret != 0)
    {
        return print_error(sh, "Entering RX", ret);
    }

    shell_print(sh, "Listening for %d s, press a 433 MHz remote near the antenna", seconds);
    for (int i = 0; i < seconds * 10; i++)
    {
        char bar[41];
        int dbm;
        int len;

        k_msleep(100);
        if (cc1101_read_rssi_dbm(&dbm) != 0)
        {
            continue;
        }
        if (dbm > peak)
        {
            peak = dbm;
        }

        /* One '#' per 2 dB above -120 dBm. */
        len = CLAMP((dbm + 120) / 2, 0, (int)sizeof(bar) - 1);
        memset(bar, '#', len);
        bar[len] = '\0';
        shell_print(sh, "%4d dBm |%s", dbm, bar);
    }

    cc1101_strobe(CC1101_SIDLE, NULL);
    shell_print(sh, "Peak %d dBm", peak);
    return 0;
}

static int cmd_sleep(const struct shell *sh, size_t argc, char **argv)
{
    int ret;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    ret = cc1101_strobe(CC1101_SIDLE, NULL);
    if (ret == 0)
    {
        ret = cc1101_wait_marcstate(CC1101_MARC_IDLE, 10, NULL);
    }
    if (ret == 0)
    {
        /* SLEEP starts when CSN goes high at the end of this transfer. */
        ret = cc1101_strobe(CC1101_SPWD, NULL);
    }
    if (ret != 0)
    {
        return print_error(sh, "Entering SLEEP", ret);
    }

    shell_print(sh, "CC1101 is in SLEEP. A healthy chip draws about 0.2-1 uA now.");
    shell_print(sh, "Any cc1101 command wakes it; run 'cc1101 reset' afterwards (TEST and PATABLE registers are lost).");
    return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
    sub_cc1101,
    SHELL_CMD_ARG(selftest, NULL, "Run all hardware checks", cmd_selftest, 1, 0),
    SHELL_CMD_ARG(info, NULL, "Show chip ID, state, frequency and GDO levels", cmd_info, 1, 0),
    SHELL_CMD_ARG(rssi, NULL, "Enter RX and print RSSI: rssi [seconds]", cmd_rssi, 1, 1),
    SHELL_CMD_ARG(sleep, NULL, "Enter SLEEP for current measurement", cmd_sleep, 1, 0),
    SHELL_CMD_ARG(reset, NULL, "Reset the chip and set 433.92 MHz", cmd_reset, 1, 0),
    SHELL_CMD_ARG(dump, NULL, "Dump config registers 0x00-0x2e", cmd_dump, 1, 0),
    SHELL_CMD_ARG(freq, NULL, "Get or set the frequency: freq [hz]", cmd_freq, 1, 1),
    SHELL_CMD_ARG(read, NULL, "Read a register: read <addr>", cmd_read, 2, 0),
    SHELL_CMD_ARG(write, NULL, "Write a config register: write <addr> <value>", cmd_write, 3, 0),
    SHELL_CMD_ARG(strobe, NULL, "Send a command strobe: strobe <0x30-0x3d>", cmd_strobe, 2, 0),
    SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(cc1101, &sub_cc1101, "CC1101 transceiver commands", NULL);

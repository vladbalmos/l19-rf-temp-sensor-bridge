#include "cc1101.h"

#include <errno.h>
#include <string.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(cc1101, LOG_LEVEL_INF);

#define CC1101_NODE DT_NODELABEL(cc1101)

/* CC1101 FIFOs are 64 bytes, plus one header byte. */
#define CC1101_MAX_TRANSFER (64 + 1)

#define CC1101_READY_POLL_US 50
#define CC1101_READY_TIMEOUT_US 10000

static const struct spi_dt_spec cc1101_spi =
    SPI_DT_SPEC_GET(CC1101_NODE, SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_CONTROLLER);
static const struct gpio_dt_spec cc1101_gdo0 = GPIO_DT_SPEC_GET(CC1101_NODE, gdo0_gpios);
static const struct gpio_dt_spec cc1101_gdo2 = GPIO_DT_SPEC_GET(CC1101_NODE, gdo2_gpios);

static int cc1101_transfer(const uint8_t *tx, uint8_t *rx, size_t len)
{
    const struct spi_buf tx_buf = {.buf = (void *)tx, .len = len};
    const struct spi_buf_set tx_set = {.buffers = &tx_buf, .count = 1};
    const struct spi_buf rx_buf = {.buf = rx, .len = len};
    const struct spi_buf_set rx_set = {.buffers = &rx_buf, .count = 1};

    return spi_transceive_dt(&cc1101_spi, &tx_set, &rx_set);
}

int cc1101_strobe(uint8_t strobe, uint8_t *status)
{
    uint8_t tx = strobe;
    uint8_t rx = 0;
    int ret = cc1101_transfer(&tx, &rx, 1);

    if (ret == 0 && status != NULL)
    {
        *status = rx;
    }
    return ret;
}

int cc1101_read_reg(uint8_t addr, uint8_t *val)
{
    uint8_t tx[2] = {addr | CC1101_READ, 0};
    uint8_t rx[2] = {0};
    int ret = cc1101_transfer(tx, rx, sizeof(tx));

    if (ret == 0)
    {
        *val = rx[1];
    }
    return ret;
}

int cc1101_write_reg(uint8_t addr, uint8_t val)
{
    uint8_t tx[2] = {addr, val};
    uint8_t rx[2];

    return cc1101_transfer(tx, rx, sizeof(tx));
}

int cc1101_read_burst(uint8_t addr, uint8_t *buf, size_t len)
{
    uint8_t tx[CC1101_MAX_TRANSFER] = {0};
    uint8_t rx[CC1101_MAX_TRANSFER];
    int ret;

    if (len == 0 || len > CC1101_MAX_TRANSFER - 1)
    {
        return -EINVAL;
    }

    tx[0] = addr | CC1101_READ | CC1101_BURST;
    ret = cc1101_transfer(tx, rx, len + 1);
    if (ret == 0)
    {
        memcpy(buf, &rx[1], len);
    }
    return ret;
}

int cc1101_write_burst(uint8_t addr, const uint8_t *buf, size_t len)
{
    uint8_t tx[CC1101_MAX_TRANSFER];
    uint8_t rx[CC1101_MAX_TRANSFER];

    if (len == 0 || len > CC1101_MAX_TRANSFER - 1)
    {
        return -EINVAL;
    }

    tx[0] = addr | CC1101_BURST;
    memcpy(&tx[1], buf, len);
    return cc1101_transfer(tx, rx, len + 1);
}

int cc1101_read_status_reg(uint8_t addr, uint8_t *val)
{
    uint8_t prev;
    uint8_t cur;
    int ret = cc1101_read_reg(addr | CC1101_BURST, &prev);

    for (int i = 0; ret == 0 && i < 8; i++)
    {
        ret = cc1101_read_reg(addr | CC1101_BURST, &cur);
        if (ret == 0 && cur == prev)
        {
            *val = cur;
            return 0;
        }
        prev = cur;
    }

    return ret != 0 ? ret : -EIO;
}

int cc1101_wait_ready(void)
{
    uint8_t status = 0xFF;

    /* The SNOP header byte also wakes the chip from SLEEP (CSN goes low). */
    for (int waited = 0; waited < CC1101_READY_TIMEOUT_US; waited += CC1101_READY_POLL_US)
    {
        int ret = cc1101_strobe(CC1101_SNOP, &status);

        if (ret != 0)
        {
            return ret;
        }
        if ((status & CC1101_STATUS_CHIP_RDYN) == 0)
        {
            return 0;
        }
        k_busy_wait(CC1101_READY_POLL_US);
    }

    return -ETIMEDOUT;
}

int cc1101_reset(void)
{
    int ret = cc1101_wait_ready();

    if (ret != 0)
    {
        return ret;
    }

    ret = cc1101_strobe(CC1101_SRES, NULL);
    if (ret != 0)
    {
        return ret;
    }

    return cc1101_wait_ready();
}

int cc1101_wait_marcstate(uint8_t state, int timeout_ms, uint8_t *last)
{
    int64_t deadline = k_uptime_get() + timeout_ms;
    uint8_t marc = 0xFF;

    do
    {
        int ret = cc1101_read_status_reg(CC1101_MARCSTATE, &marc);

        if (ret != 0)
        {
            return ret;
        }
        marc &= CC1101_MARCSTATE_MASK;
        if (last != NULL)
        {
            *last = marc;
        }
        if (marc == state)
        {
            return 0;
        }
        k_busy_wait(100);
    } while (k_uptime_get() < deadline);

    return -ETIMEDOUT;
}

int cc1101_set_frequency(uint32_t hz)
{
    uint32_t word = (uint32_t)(((uint64_t)hz << 16) / CC1101_XOSC_HZ);
    uint8_t regs[3] = {(word >> 16) & 0xFF, (word >> 8) & 0xFF, word & 0xFF};

    return cc1101_write_burst(CC1101_FREQ2, regs, sizeof(regs));
}

int cc1101_get_frequency(uint32_t *hz)
{
    uint8_t regs[3];
    int ret = cc1101_read_burst(CC1101_FREQ2, regs, sizeof(regs));

    if (ret == 0)
    {
        uint32_t word = ((uint32_t)regs[0] << 16) | ((uint32_t)regs[1] << 8) | regs[2];

        *hz = (uint32_t)(((uint64_t)word * CC1101_XOSC_HZ) >> 16);
    }
    return ret;
}

int cc1101_start_rx(void)
{
    int ret = cc1101_strobe(CC1101_SIDLE, NULL);

    if (ret == 0)
    {
        ret = cc1101_wait_marcstate(CC1101_MARC_IDLE, 10, NULL);
    }
    /* Auto-calibration is off after reset (MCSM0.FS_AUTOCAL = 0). */
    if (ret == 0)
    {
        ret = cc1101_strobe(CC1101_SCAL, NULL);
    }
    if (ret == 0)
    {
        ret = cc1101_wait_marcstate(CC1101_MARC_IDLE, 10, NULL);
    }
    if (ret == 0)
    {
        ret = cc1101_strobe(CC1101_SRX, NULL);
    }
    if (ret == 0)
    {
        ret = cc1101_wait_marcstate(CC1101_MARC_RX, 10, NULL);
    }
    return ret;
}

int cc1101_rssi_to_dbm(uint8_t raw)
{
    int value = (raw >= 128) ? (int)raw - 256 : (int)raw;

    /* Datasheet section 17.3: RSSI_dBm = RSSI_dec / 2 - RSSI_offset (74). */
    return value / 2 - 74;
}

int cc1101_read_rssi_dbm(int *dbm)
{
    uint8_t raw;
    int ret = cc1101_read_status_reg(CC1101_RSSI, &raw);

    if (ret == 0)
    {
        *dbm = cc1101_rssi_to_dbm(raw);
    }
    return ret;
}

struct cc1101_reg_value
{
    uint8_t addr;
    uint8_t value;
};

/*
 * OOK receive in asynchronous serial mode. Registers not listed keep their
 * reset values. Base values follow SmartRF Studio's 433 MHz settings, with
 * the AGC set up for OOK as in TI design note DN022.
 */
static const struct cc1101_reg_value ook_rx_regs[] = {
    /* GDO2 outputs the demodulated data: high while a carrier is received. */
    {CC1101_IOCFG2, CC1101_GDO_SERIAL_DATA},
    /* Stop the 135 kHz clock on GDO0. It is only noise next to the receiver. */
    {CC1101_IOCFG0, CC1101_GDO_HW_0},
    /* PKT_FORMAT = 3 (asynchronous serial), no CRC, infinite length. */
    {CC1101_PKTCTRL0, 0x32},
    /* IF frequency 152 kHz. */
    {CC1101_FSCTRL1, 0x06},
    /*
     * Receive bandwidth 325 kHz (CHANBW_E = 1, CHANBW_M = 1). Wide on purpose:
     * cheap sensors use SAW resonators that can be 100 kHz or more off.
     * DRATE_E = 7 with MDMCFG3 = 0x83 is 4.8 kBaud, well above the sensor's
     * fastest feature (a ~0.5 ms pulse).
     */
    {CC1101_MDMCFG4, 0x57},
    {CC1101_MDMCFG3, 0x83},
    /* DC blocking filter on, MOD_FORMAT = 3 (ASK/OOK), no Manchester, no sync word. */
    {CC1101_MDMCFG2, 0x30},
    /* Calibrate automatically when going from IDLE to RX. */
    {CC1101_MCSM0, 0x18},
    /*
     * AGC: all gain settings allowed, target amplitude 33 dB, OOK decision
     * boundary 8 dB. Raising FILTER_LENGTH (AGCCTRL0 bits 1:0) to 12 or
     * 16 dB makes the output quieter between packets at some cost in range.
     */
    {CC1101_AGCCTRL2, 0x03},
    {CC1101_AGCCTRL1, 0x00},
    {CC1101_AGCCTRL0, 0x91},
    /* Synthesizer calibration and test settings from SmartRF Studio. */
    {CC1101_FSCAL3, 0xE9},
    {CC1101_FSCAL2, 0x2A},
    {CC1101_FSCAL1, 0x00},
    {CC1101_FSCAL0, 0x1F},
    {CC1101_TEST2, 0x81},
    {CC1101_TEST1, 0x35},
    {CC1101_TEST0, 0x09},
};

int cc1101_configure_ook_rx(void)
{
    int ret = cc1101_reset();

    for (size_t i = 0; ret == 0 && i < ARRAY_SIZE(ook_rx_regs); i++)
    {
        ret = cc1101_write_reg(ook_rx_regs[i].addr, ook_rx_regs[i].value);
    }
    if (ret == 0)
    {
        ret = cc1101_set_frequency(CC1101_DEFAULT_FREQ_HZ);
    }
    return ret;
}

int cc1101_gdo0_get(void)
{
    return gpio_pin_get_dt(&cc1101_gdo0);
}

int cc1101_gdo2_get(void)
{
    return gpio_pin_get_dt(&cc1101_gdo2);
}

int cc1101_gdo2_irq_enable(struct gpio_callback *cb, gpio_callback_handler_t handler)
{
    int ret;

    gpio_init_callback(cb, handler, BIT(cc1101_gdo2.pin));
    ret = gpio_add_callback_dt(&cc1101_gdo2, cb);
    if (ret == 0)
    {
        ret = gpio_pin_interrupt_configure_dt(&cc1101_gdo2, GPIO_INT_EDGE_BOTH);
    }
    return ret;
}

int cc1101_gdo2_irq_disable(struct gpio_callback *cb)
{
    int ret = gpio_pin_interrupt_configure_dt(&cc1101_gdo2, GPIO_INT_DISABLE);

    /* Removing a callback that was never added returns an error; ignore it. */
    gpio_remove_callback_dt(&cc1101_gdo2, cb);
    return ret;
}

int cc1101_measure_gdo0_hz(uint32_t window_us, uint32_t *hz)
{
    /*
     * Count in short slices with interrupts locked. The slices stay well
     * under one SysTick period so k_cycle_get_32() remains accurate.
     */
    const uint32_t slice_us = 80;
    const uint32_t cycles_per_sec = sys_clock_hw_cycles_per_sec();
    const uint32_t slice_cycles = (uint32_t)((uint64_t)slice_us * cycles_per_sec / USEC_PER_SEC);
    const gpio_port_pins_t mask = BIT(cc1101_gdo0.pin);
    uint64_t total_cycles = 0;
    uint32_t edges = 0;

    if (window_us < slice_us)
    {
        return -EINVAL;
    }

    for (uint32_t done = 0; done < window_us; done += slice_us)
    {
        gpio_port_value_t value;
        unsigned int key = irq_lock();
        uint32_t start = k_cycle_get_32();
        uint32_t elapsed;
        bool prev;

        gpio_port_get_raw(cc1101_gdo0.port, &value);
        prev = (value & mask) != 0;
        do
        {
            for (int i = 0; i < 16; i++)
            {
                bool cur;

                gpio_port_get_raw(cc1101_gdo0.port, &value);
                cur = (value & mask) != 0;
                if (cur && !prev)
                {
                    edges++;
                }
                prev = cur;
            }
            elapsed = k_cycle_get_32() - start;
        } while (elapsed < slice_cycles);
        irq_unlock(key);

        total_cycles += elapsed;
    }

    *hz = (uint32_t)((uint64_t)edges * cycles_per_sec / total_cycles);
    return 0;
}

const char *cc1101_marcstate_name(uint8_t state)
{
    static const char *const names[] = {
        "SLEEP", "IDLE", "XOFF", "VCOON_MC", "REGON_MC", "MANCAL",
        "VCOON", "REGON", "STARTCAL", "BWBOOST", "FS_LOCK", "IFADCON",
        "ENDCAL", "RX", "RX_END", "RX_RST", "TXRX_SWITCH", "RXFIFO_OVERFLOW",
        "FSTXON", "TX", "TX_END", "RXTX_SWITCH", "TXFIFO_UNDERFLOW",
    };

    state &= CC1101_MARCSTATE_MASK;
    return state < ARRAY_SIZE(names) ? names[state] : "UNKNOWN";
}

int cc1101_init(void)
{
    uint8_t partnum;
    uint8_t version;
    int ret;

    if (!spi_is_ready_dt(&cc1101_spi))
    {
        LOG_ERR("SPI bus not ready");
        return -ENODEV;
    }
    if (!gpio_is_ready_dt(&cc1101_gdo0) || !gpio_is_ready_dt(&cc1101_gdo2))
    {
        LOG_ERR("GDO GPIOs not ready");
        return -ENODEV;
    }

    /* No pulls: a pull fighting a driven GDO line would spoil sleep current. */
    ret = gpio_pin_configure_dt(&cc1101_gdo0, GPIO_INPUT);
    if (ret == 0)
    {
        ret = gpio_pin_configure_dt(&cc1101_gdo2, GPIO_INPUT);
    }
    if (ret != 0)
    {
        LOG_ERR("Failed to configure GDO pins (%d)", ret);
        return ret;
    }

    ret = cc1101_reset();
    if (ret != 0)
    {
        LOG_ERR("Reset failed, chip never reported ready (%d)", ret);
        return ret;
    }

    ret = cc1101_read_status_reg(CC1101_PARTNUM, &partnum);
    if (ret == 0)
    {
        ret = cc1101_read_status_reg(CC1101_VERSION, &version);
    }
    if (ret != 0)
    {
        LOG_ERR("Failed to read chip ID (%d)", ret);
        return ret;
    }

    /* 0x00 / 0xFF mean MISO is stuck low or high, not a real chip. */
    if (partnum != CC1101_PARTNUM_EXPECTED || version == 0x00 || version == 0xFF)
    {
        LOG_ERR("Unexpected chip ID: PARTNUM 0x%02x VERSION 0x%02x", partnum, version);
        return -ENODEV;
    }

    ret = cc1101_set_frequency(CC1101_DEFAULT_FREQ_HZ);
    if (ret != 0)
    {
        LOG_ERR("Failed to set frequency (%d)", ret);
        return ret;
    }

    LOG_INF("CC1101 found: PARTNUM 0x%02x VERSION 0x%02x", partnum, version);
    return 0;
}

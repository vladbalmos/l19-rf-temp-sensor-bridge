#ifndef CC1101_H_
#define CC1101_H_

#include <stddef.h>
#include <stdint.h>

#include "cc1101_regs.h"

/* The module's antenna and matching network are built for 433 MHz. */
#define CC1101_DEFAULT_FREQ_HZ 433920000UL

/* Reset the chip, check it answers and apply the default frequency. */
int cc1101_init(void);

/* SRES strobe, then wait until the chip reports ready again. */
int cc1101_reset(void);

/* Wait until CHIP_RDYn in the status byte is low (crystal running). */
int cc1101_wait_ready(void);

int cc1101_strobe(uint8_t strobe, uint8_t *status);
int cc1101_read_reg(uint8_t addr, uint8_t *val);
int cc1101_write_reg(uint8_t addr, uint8_t val);
int cc1101_read_burst(uint8_t addr, uint8_t *buf, size_t len);
int cc1101_write_burst(uint8_t addr, const uint8_t *buf, size_t len);

/*
 * Read a status register (PARTNUM, RSSI, MARCSTATE, ...). Reads until two
 * consecutive values match, as the CC1101 errata recommends.
 */
int cc1101_read_status_reg(uint8_t addr, uint8_t *val);

/* Poll MARCSTATE until it equals state. Returns -ETIMEDOUT otherwise. */
int cc1101_wait_marcstate(uint8_t state, int timeout_ms, uint8_t *last);

int cc1101_set_frequency(uint32_t hz);
int cc1101_get_frequency(uint32_t *hz);

/* Calibrate the synthesizer and enter RX. */
int cc1101_start_rx(void);

int cc1101_read_rssi_dbm(int *dbm);
int cc1101_rssi_to_dbm(uint8_t raw);

int cc1101_gdo0_get(void);
int cc1101_gdo2_get(void);

/* Count rising edges on GDO0 for window_us and return the frequency. */
int cc1101_measure_gdo0_hz(uint32_t window_us, uint32_t *hz);

const char *cc1101_marcstate_name(uint8_t state);

#endif

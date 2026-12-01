#ifndef RF_RX_H_
#define RF_RX_H_

#include <stdint.h>

#include "gt_wt02.h"

/*
 * 433 MHz sensor receiver: puts the CC1101 in OOK receive mode, times the
 * pulses on GDO2 in an interrupt and decodes GT-WT02 frames in a thread.
 *
 * The 'cc1101' shell commands (selftest, reset, rssi, sleep) reconfigure the
 * chip. Run 'rx start' after using them.
 */

/* rssi_dbm value when no RSSI sample landed inside a pulse of the frame. */
#define RF_RX_RSSI_NONE INT16_MIN

struct rf_rx_reading
{
    struct gt_wt02_reading sensor;
    /* Signal strength of the strongest copy, or RF_RX_RSSI_NONE. */
    int16_t rssi_dbm;
    /* Valid copies of this transmission received (the sensor repeats each frame). */
    uint8_t copies;
};

/*
 * Called once per transmission with its final reading: copies and rssi_dbm
 * cover every copy received. That is REPEAT_WINDOW_MS after the last copy,
 * or earlier when a different frame (another sensor) arrives first.
 * Runs on the receiver thread, so it must not block.
 */
typedef void (*rf_rx_reading_cb_t)(const struct rf_rx_reading *reading);

/* Set the callback for finished readings (NULL to remove it). */
void rf_rx_set_reading_cb(rf_rx_reading_cb_t cb);

/* Configure the CC1101 for OOK, enter RX and start decoding. */
int rf_rx_start(void);

/* Stop decoding and put the CC1101 in IDLE. */
int rf_rx_stop(void);

/*
 * Latest valid reading. Returns -ENODATA if nothing has been received yet.
 * age_ms (optional) is the time since the last copy was received.
 */
int rf_rx_get_latest(struct rf_rx_reading *reading, int64_t *age_ms);

#endif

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

/* Configure the CC1101 for OOK, enter RX and start decoding. */
int rf_rx_start(void);

/* Stop decoding and put the CC1101 in IDLE. */
int rf_rx_stop(void);

/*
 * Latest valid reading. Returns -ENODATA if nothing has been received yet.
 * age_ms (optional) is the time since it was received.
 */
int rf_rx_get_latest(struct gt_wt02_reading *reading, int64_t *age_ms);

#endif

#ifndef GT_WT02_H_
#define GT_WT02_H_

/*
 * Globaltronics GT-WT02 temperature/humidity sensor (sold by Aldi/Lidl),
 * 433.92 MHz OOK with pulse position (gap length) coding.
 *
 * Every bit is a short carrier pulse followed by a gap. The gap length
 * carries the value:
 *
 *   gap 2-3 ms   bit 0
 *   gap 4-6 ms   bit 1
 *   gap 9-10 ms  sync: ends a frame (row)
 *
 * (Older units use 3 / 6 / 10 ms, newer ones 2 / 4 / 9 ms.) One transmission
 * repeats the same 37-bit frame several times:
 *
 *   IIIIIIII BMCCTTTT TTTTTTTT HHHHHHHX XXXXX
 *
 *   I  random ID, changes when the batteries are replaced
 *   B  battery low
 *   M  sent because the TX button was pressed
 *   C  channel 0-2 (shown as 1-3)
 *   T  temperature, 12-bit two's complement, tenths of a degree C
 *   H  humidity in %. 10 means "LL" (below 20 %), 110 means "HH" (above 90 %).
 *      Not every unit uses HH: some send the real value above 90 % (an
 *      outdoor Lidl unit was seen sending 93).
 *   X  checksum: sum of the first 31 bits as nibbles, modulo 64
 *
 * Some Lidl AURIO units send two extra bits in front (39 bits).
 *
 * Protocol details from rtl_433's gt_wt_02.c decoder.
 *
 * This file has no Zephyr dependencies so it can be unit-tested on a PC.
 */

#include <stdbool.h>
#include <stdint.h>

#define GT_WT02_FRAME_BITS 37
#define GT_WT02_FRAME_BITS_LONG 39

#define GT_WT02_HUMIDITY_LOW 10
#define GT_WT02_HUMIDITY_HIGH 110
/* Real readings accepted, besides the LL/HH markers above. */
#define GT_WT02_HUMIDITY_MIN 20
#define GT_WT02_HUMIDITY_MAX 100

/*
 * Pulse and gap limits in microseconds. The 0/1 and 1/sync splits sit in
 * the middle of the space between the old and new timings (0 is at most
 * 3 ms, 1 at least 4 ms; 1 is at most 6 ms, sync at least 9 ms).
 */
#define GT_WT02_PULSE_MIN_US 200
#define GT_WT02_PULSE_MAX_US 1500
#define GT_WT02_GAP_MIN_US 1000
#define GT_WT02_GAP_ONE_US 3500  /* gaps from here up are a 1 */
#define GT_WT02_GAP_SYNC_US 7500 /* gaps from here up end the row */

struct gt_wt02_reading
{
    uint8_t id;
    uint8_t channel; /* 1-3 */
    bool battery_low;
    bool button;
    int16_t temp_dc;  /* tenths of a degree C */
    uint8_t humidity; /* %, or GT_WT02_HUMIDITY_LOW / _HIGH */
};

enum gt_wt02_result
{
    GT_WT02_OK = 0,
    GT_WT02_ERR_LENGTH,
    GT_WT02_ERR_ZERO,
    GT_WT02_ERR_CHECKSUM,
    GT_WT02_ERR_RANGE,
};

/*
 * Decode one row. bits holds the row's bits with the last received bit in
 * bit 0. Only nbits of 37 or 39 are accepted.
 */
enum gt_wt02_result gt_wt02_decode(uint64_t bits, uint8_t nbits, struct gt_wt02_reading *out);

/* The 37-bit frame inside a row (drops the two extra leading bits of a 39-bit row). */
static inline uint64_t gt_wt02_frame(uint64_t bits)
{
    return bits & ((1ULL << GT_WT02_FRAME_BITS) - 1);
}

/* Checksum computed over the frame's first 31 bits (compare with frame & 0x3F). */
uint8_t gt_wt02_checksum(uint64_t frame);

/*
 * Split a 37-bit frame into its fields without any checks, for logging rows
 * that gt_wt02_decode() rejected. channel comes out as 1-4.
 */
void gt_wt02_unpack(uint64_t frame, struct gt_wt02_reading *out);

const char *gt_wt02_result_str(enum gt_wt02_result result);

/*
 * Pulse position demodulator. Feed it the length of every high and low
 * level seen on the receiver's data output, in order. It returns true when
 * a row ends (sync gap, or a pulse/gap that does not fit the protocol) and
 * the row held at least one bit; the row is then in *row_bits / *row_nbits.
 * Most rows are noise and fail gt_wt02_decode().
 */
struct gt_wt02_ppm
{
    uint64_t bits;
    uint8_t nbits;
    bool have_pulse; /* the last level was a valid pulse, a gap is expected */
};

void gt_wt02_ppm_reset(struct gt_wt02_ppm *ppm);
bool gt_wt02_ppm_feed(struct gt_wt02_ppm *ppm, bool high, uint32_t duration_us, uint64_t *row_bits,
                      uint8_t *row_nbits);

#endif

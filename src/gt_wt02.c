#include "gt_wt02.h"

/* Rows longer than this cannot be a frame; stop counting so nbits cannot wrap. */
#define GT_WT02_ROW_MAX_BITS 64

static unsigned int sum_nibbles(uint32_t value)
{
    unsigned int sum = 0;

    for (int i = 0; i < 8; i++)
    {
        sum += value & 0xF;
        value >>= 4;
    }
    return sum;
}

uint8_t gt_wt02_checksum(uint64_t frame)
{
    /*
     * The checksum covers the first 31 bits, summed as eight nibbles. The
     * 31 bits do not fill eight nibbles, so they are shifted left by one
     * and the last nibble's low bit is 0.
     */
    return sum_nibbles((uint32_t)(frame >> 5) & ~1U) & 0x3F;
}

void gt_wt02_unpack(uint64_t frame, struct gt_wt02_reading *out)
{
    uint16_t temp_raw = (frame >> 13) & 0xFFF;

    out->id = (frame >> 29) & 0xFF;
    out->battery_low = (frame >> 28) & 1;
    out->button = (frame >> 27) & 1;
    out->channel = ((frame >> 25) & 0x3) + 1;
    out->temp_dc = (temp_raw & 0x800) ? (int16_t)(temp_raw - 0x1000) : (int16_t)temp_raw;
    out->humidity = (frame >> 6) & 0x7F;
}

enum gt_wt02_result gt_wt02_decode(uint64_t bits, uint8_t nbits, struct gt_wt02_reading *out)
{
    struct gt_wt02_reading r;
    uint64_t frame;

    if (nbits != GT_WT02_FRAME_BITS && nbits != GT_WT02_FRAME_BITS_LONG)
    {
        return GT_WT02_ERR_LENGTH;
    }

    frame = gt_wt02_frame(bits);
    if (frame == 0)
    {
        return GT_WT02_ERR_ZERO;
    }

    if (gt_wt02_checksum(frame) != (frame & 0x3F))
    {
        return GT_WT02_ERR_CHECKSUM;
    }

    gt_wt02_unpack(frame, &r);

    /*
     * A 6-bit checksum passes 1 in 64 random rows, so also reject values the
     * sensor cannot send. Same limits as rtl_433, except humidity: rtl_433
     * stops at 90 % (where the display shows HH), but some units send the
     * real value above that, so up to 100 % is accepted.
     */
    if (r.channel > 3 || r.temp_dc < -200 || r.temp_dc > 600 ||
        (r.humidity != GT_WT02_HUMIDITY_LOW && r.humidity != GT_WT02_HUMIDITY_HIGH &&
         (r.humidity < GT_WT02_HUMIDITY_MIN || r.humidity > GT_WT02_HUMIDITY_MAX)))
    {
        return GT_WT02_ERR_RANGE;
    }

    *out = r;
    return GT_WT02_OK;
}

const char *gt_wt02_result_str(enum gt_wt02_result result)
{
    switch (result)
    {
    case GT_WT02_OK:
        return "ok";
    case GT_WT02_ERR_LENGTH:
        return "wrong length";
    case GT_WT02_ERR_ZERO:
        return "all zeros";
    case GT_WT02_ERR_CHECKSUM:
        return "bad checksum";
    case GT_WT02_ERR_RANGE:
        return "value out of range";
    }
    return "unknown";
}

void gt_wt02_ppm_reset(struct gt_wt02_ppm *ppm)
{
    ppm->bits = 0;
    ppm->nbits = 0;
    ppm->have_pulse = false;
}

static bool end_row(struct gt_wt02_ppm *ppm, uint64_t *row_bits, uint8_t *row_nbits)
{
    bool have_row = ppm->nbits > 0;

    if (have_row)
    {
        *row_bits = ppm->bits;
        *row_nbits = ppm->nbits;
    }
    ppm->bits = 0;
    ppm->nbits = 0;
    return have_row;
}

bool gt_wt02_ppm_feed(struct gt_wt02_ppm *ppm, bool high, uint32_t duration_us, uint64_t *row_bits,
                      uint8_t *row_nbits)
{
    if (high)
    {
        if (duration_us >= GT_WT02_PULSE_MIN_US && duration_us <= GT_WT02_PULSE_MAX_US)
        {
            ppm->have_pulse = true;
            return false;
        }
        /* Not a pulse this sensor sends: whatever came before is over. */
        ppm->have_pulse = false;
        return end_row(ppm, row_bits, row_nbits);
    }

    if (!ppm->have_pulse)
    {
        /* Gap after a bad pulse. The row was already ended there. */
        return false;
    }
    ppm->have_pulse = false;

    if (duration_us >= GT_WT02_GAP_MIN_US && duration_us < GT_WT02_GAP_SYNC_US)
    {
        if (ppm->nbits < GT_WT02_ROW_MAX_BITS)
        {
            ppm->bits = (ppm->bits << 1) | (duration_us >= GT_WT02_GAP_ONE_US ? 1 : 0);
            ppm->nbits++;
        }
        return false;
    }

    /*
     * Sync gap (normal end of a frame), a long silence, or a gap too short
     * to be a bit (noise cutting in after the last frame).
     */
    return end_row(ppm, row_bits, row_nbits);
}

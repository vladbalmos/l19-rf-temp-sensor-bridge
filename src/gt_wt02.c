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

enum gt_wt02_result gt_wt02_decode(uint64_t bits, uint8_t nbits, struct gt_wt02_reading *out)
{
    uint64_t frame;
    uint32_t data;
    uint16_t temp_raw;
    uint8_t channel;
    uint8_t humidity;
    int16_t temp_dc;

    if (nbits != GT_WT02_FRAME_BITS && nbits != GT_WT02_FRAME_BITS_LONG)
    {
        return GT_WT02_ERR_LENGTH;
    }

    frame = gt_wt02_frame(bits);
    if (frame == 0)
    {
        return GT_WT02_ERR_ZERO;
    }

    /*
     * The checksum covers the first 31 bits, summed as eight nibbles. The
     * 31 bits do not fill eight nibbles, so they are shifted left by one
     * and the last nibble's low bit is 0.
     */
    data = (uint32_t)(frame >> 5) & ~1U;
    if ((sum_nibbles(data) & 0x3F) != (frame & 0x3F))
    {
        return GT_WT02_ERR_CHECKSUM;
    }

    channel = (frame >> 25) & 0x3;
    temp_raw = (frame >> 13) & 0xFFF;
    temp_dc = (temp_raw & 0x800) ? (int16_t)(temp_raw - 0x1000) : (int16_t)temp_raw;
    humidity = (frame >> 6) & 0x7F;

    /*
     * A 6-bit checksum passes 1 in 64 random rows, so also reject values the
     * sensor cannot send (same limits as rtl_433).
     */
    if (channel > 2 || temp_dc < -200 || temp_dc > 600 ||
        (humidity != GT_WT02_HUMIDITY_LOW && humidity != GT_WT02_HUMIDITY_HIGH && (humidity < 20 || humidity > 90)))
    {
        return GT_WT02_ERR_RANGE;
    }

    out->id = (frame >> 29) & 0xFF;
    out->battery_low = (frame >> 28) & 1;
    out->button = (frame >> 27) & 1;
    out->channel = channel + 1;
    out->temp_dc = temp_dc;
    out->humidity = humidity;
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

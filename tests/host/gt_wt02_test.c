/*
 * Host unit test for the GT-WT02 decoder (src/gt_wt02.c). Build and run on a PC,
 * for example from the project root in WSL:
 *
 *   gcc -std=c11 -Wall -Wextra -Werror -Isrc -o /tmp/gt_wt02_test tests/host/gt_wt02_test.c src/gt_wt02.c && /tmp/gt_wt02_test
 */

#include <stdio.h>
#include <stdlib.h>

#include "gt_wt02.h"

static int failures;

#define CHECK(cond, ...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            failures++;                                                                                                \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

/* rtl_433 examples, as 40 bits left aligned -> 37-bit frame. */
static const uint64_t frame1 = 0x3400ED4760ULL >> 3; /* id 0x34, ch1, bat ok, 23.7 C, 35 % */
static const uint64_t frame2 = 0x348F871590ULL >> 3; /* id 0x34, ch1, bat low, -12.1 C, LL */

static void test_decode(void)
{
    struct gt_wt02_reading r;

    CHECK(gt_wt02_decode(frame1, 37, &r) == GT_WT02_OK, "frame1 decode");
    CHECK(r.id == 0x34 && r.channel == 1 && !r.battery_low && !r.button && r.temp_dc == 237 && r.humidity == 35,
          "frame1 fields id %x ch %d bat %d btn %d t %d h %d", r.id, r.channel, r.battery_low, r.button, r.temp_dc,
          r.humidity);

    CHECK(gt_wt02_decode(frame2, 37, &r) == GT_WT02_OK, "frame2 decode");
    CHECK(r.id == 0x34 && r.channel == 1 && r.battery_low && !r.button && r.temp_dc == -121 &&
              r.humidity == GT_WT02_HUMIDITY_LOW,
          "frame2 fields id %x ch %d bat %d btn %d t %d h %d", r.id, r.channel, r.battery_low, r.button, r.temp_dc,
          r.humidity);

    /* 39 bits: two extra leading bits are ignored. */
    CHECK(gt_wt02_decode((2ULL << 37) | frame1, 39, &r) == GT_WT02_OK && r.temp_dc == 237, "39-bit row");

    /* Outdoor Lidl unit, 39-bit row as captured: sends 93 % instead of HH. */
    CHECK(gt_wt02_decode(0x0fc2031774ULL, 39, &r) == GT_WT02_OK, "93 %% row decode");
    CHECK(r.id == 0x7e && r.channel == 2 && !r.battery_low && !r.button && r.temp_dc == 24 && r.humidity == 93,
          "93 %% row fields id %x ch %d bat %d btn %d t %d h %d", r.id, r.channel, r.battery_low, r.button, r.temp_dc,
          r.humidity);

    CHECK(gt_wt02_decode(frame1, 38, &r) == GT_WT02_ERR_LENGTH, "38 bits rejected");
    CHECK(gt_wt02_decode(0, 37, &r) == GT_WT02_ERR_ZERO, "zero rejected");

    for (int bit = 0; bit < 37; bit++)
    {
        enum gt_wt02_result res = gt_wt02_decode(frame1 ^ (1ULL << bit), 37, &r);

        CHECK(res != GT_WT02_OK, "single bit flip %d accepted", bit);
    }
}

/* Pulse train builder */
struct train
{
    int n;
    uint8_t high[4096];
    uint32_t us[4096];
};

static void add(struct train *t, int high, uint32_t us)
{
    t->high[t->n] = high;
    t->us[t->n] = us;
    t->n++;
}

static uint32_t jitter(uint32_t us, int pct)
{
    int delta = (int)(us * pct / 100);

    return delta ? us - delta + (uint32_t)(rand() % (2 * delta + 1)) : us;
}

static void add_noise(struct train *t, int count)
{
    for (int i = 0; i < count; i++)
    {
        add(t, 1, 5 + rand() % 150);
        add(t, 0, 5 + rand() % 400);
    }
}

static void add_frame(struct train *t, uint64_t frame, int nbits, uint32_t pulse, uint32_t zero, uint32_t one,
                      uint32_t sync, int pct)
{
    for (int i = nbits - 1; i >= 0; i--)
    {
        add(t, 1, jitter(pulse, pct));
        add(t, 0, jitter((frame >> i) & 1 ? one : zero, pct));
    }
    add(t, 1, jitter(pulse, pct));
    add(t, 0, jitter(sync, pct));
}

static int run(const struct train *t, uint64_t *good, int max)
{
    struct gt_wt02_ppm ppm;
    int found = 0;

    gt_wt02_ppm_reset(&ppm);
    for (int i = 0; i < t->n; i++)
    {
        uint64_t bits;
        uint8_t nbits;
        struct gt_wt02_reading r;

        if (gt_wt02_ppm_feed(&ppm, t->high[i], t->us[i], &bits, &nbits) &&
            gt_wt02_decode(bits, nbits, &r) == GT_WT02_OK && found < max)
        {
            good[found++] = gt_wt02_frame(bits);
        }
    }
    return found;
}

static void test_ppm(uint32_t pulse, uint32_t zero, uint32_t one, uint32_t sync, int pct, const char *name)
{
    struct train *t = calloc(1, sizeof(*t));
    uint64_t good[16];
    int found;

    add_noise(t, 200);
    add(t, 1, pulse); /* sync pulse before the first frame */
    add(t, 0, sync);
    for (int rep = 0; rep < 6; rep++)
    {
        add_frame(t, rep % 2 ? frame2 : frame1, 37, pulse, zero, one, sync, pct);
    }
    add_noise(t, 200);

    found = run(t, good, 16);
    CHECK(found == 6, "%s: %d of 6 frames decoded", name, found);
    for (int i = 0; i < found; i++)
    {
        CHECK(good[i] == (i % 2 ? frame2 : frame1), "%s: frame %d wrong", name, i);
    }
    free(t);
}

/* Last frame ended by noise instead of a sync gap. */
static void test_noise_after_last_frame(void)
{
    struct train *t = calloc(1, sizeof(*t));
    uint64_t good[4];

    add(t, 1, 500);
    add(t, 0, 9000);
    for (int i = 36; i >= 0; i--)
    {
        add(t, 1, 500);
        add(t, 0, (frame1 >> i) & 1 ? 4000 : 2000);
    }
    add(t, 1, 500);
    add(t, 0, 300); /* noise starts */
    add_noise(t, 50);
    CHECK(run(t, good, 4) == 1, "frame ended by noise not decoded");
    free(t);
}

int main(void)
{
    srand(1);
    test_decode();
    test_ppm(500, 2000, 4000, 9000, 0, "new timing");
    test_ppm(500, 3000, 6000, 10000, 0, "old timing");
    test_ppm(500, 2000, 4000, 9000, 10, "new timing +-10%");
    test_ppm(500, 3000, 6000, 10000, 10, "old timing +-10%");
    /* Receiver stretches pulses by 150 us, gaps shrink by the same. */
    test_ppm(650, 1850, 3850, 8850, 5, "stretched pulses");
    test_ppm(300, 2000, 4000, 9000, 10, "short pulses");
    test_ppm(1000, 3000, 6000, 10000, 10, "long pulses");
    test_noise_after_last_frame();

    if (failures)
    {
        printf("%d FAILED\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}

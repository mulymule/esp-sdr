"""Host tests for the S3 weather edge decoder."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / 'main/targets/esp32s3'
WEATHER = TARGET / 'weather.c'


HARNESS = r'''
#include "subghz.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

static void tick(subghz_t *s, bool high, uint32_t *us, uint32_t *ms)
{
    weather_edge(s, high, *us, *ms);
    *ms += 1;
}

static void wait_us(uint32_t *us, uint32_t amount)
{
    *us += amount;
}

/* A frame starts with the rising edge of its sync mark.  The low period after
 * that mark is the long inter-frame sync gap.  Every data bit is MSB-first and
 * is a 500 us high mark followed by a 1000/2000 us low gap.  A trailing mark
 * and sync gap are sent as on the wire before the next frame. */
static void frame(subghz_t *s, uint64_t data, unsigned bits, bool nexus,
                  uint32_t *us, uint32_t *ms, int jitter)
{
    uint32_t sync = nexus ? 4000u : 8912u;
    /* The preceding frame's delimiter starts the next one as well. */
    if (!s->edges) {
        tick(s, true, us, ms);
        wait_us(us, (uint32_t)(500 + jitter));
        tick(s, false, us, ms);
        wait_us(us, (uint32_t)(sync + jitter));
        tick(s, true, us, ms);
    }
    for (unsigned i = bits; i != 0; --i) {
        unsigned bit = (unsigned)((data >> (i - 1)) & 1u);
        wait_us(us, (uint32_t)(500 + ((i & 1u) ? jitter : -jitter)));
        tick(s, false, us, ms);
        uint32_t gap = bit ? 2000u : 1000u;
        wait_us(us, gap + ((i & 1u) ? jitter * 2 : -jitter * 2));
        tick(s, true, us, ms);
    }

    wait_us(us, (uint32_t)(500 + jitter));
    tick(s, false, us, ms);
    wait_us(us, sync);
    tick(s, true, us, ms);
}

static uint64_t acurite(unsigned status, int temp10, unsigned humidity)
{
    /* The 12-bit temperature is signed two's complement in tenths of C. */
    unsigned raw = (unsigned)temp10 & 0xfffu;
    unsigned b0 = 0xcau;
    unsigned b1 = ((status & 0xfu) << 4) | (raw >> 8);
    unsigned b2 = raw & 0xffu;
    unsigned b3 = humidity & 0xffu;
    unsigned sum = (b0 + b1 + b2 + b3) & 0xffu;
    return ((uint64_t)b0 << 32) | ((uint64_t)b1 << 24) |
           ((uint64_t)b2 << 16) | ((uint64_t)b3 << 8) | sum;
}

static void assert_empty(const subghz_t *s)
{
    assert(s->reading.kind == WX_NONE);
    assert(s->reading.reports == 0);
}

static void assert_acurite(const subghz_t *s, int temp10, unsigned humidity,
                           bool battery_low)
{
    assert(s->reading.kind == WX_ACURITE);
    assert(s->reading.temp10 == temp10);
    assert(s->reading.humidity == humidity);
    assert(s->reading.channel == 0);
    assert(s->reading.battery_low == battery_low);
    assert(s->reading.reports == 1);
}

static void assert_nexus(const subghz_t *s, int temp10, unsigned humidity,
                         unsigned channel, bool battery_low)
{
    assert(s->reading.kind == WX_NEXUS);
    assert(s->reading.temp10 == temp10);
    assert(s->reading.humidity == humidity);
    assert(s->reading.channel == channel);
    assert(s->reading.battery_low == battery_low);
    assert(s->reading.reports == 1);
}

static void test_acurite_repeats_and_wrap(void)
{
    const uint64_t good = 0xca21064c3dULL;
    subghz_t s = {0};
    uint32_t us = UINT32_MAX - 2000u;
    uint32_t ms = 100;

    frame(&s, good, 40, false, &us, &ms, 0);
    assert_acurite(&s, 262, 76, false);
    assert(us < 1000000u); /* crossed UINT32_MAX safely */
}

static void test_acurite_jitter_negative_and_bad_frames(void)
{
    const uint64_t good = 0xca21064c3dULL;
    const uint64_t negative_low = acurite(0xa, -50, 50);
    const uint64_t bad_checksum = 0xca21064c3eULL;
    const uint64_t bad_humidity = acurite(2, 262, 101);
    subghz_t s = {0};
    uint32_t us = 100;
    uint32_t ms = 500;

    /* A single complete report is sufficient with a valid checksum. */
    frame(&s, good, 40, false, &us, &ms, 50);
    assert_acurite(&s, 262, 76, false);

    s = (subghz_t){0};
    us = 100;
    frame(&s, negative_low, 40, false, &us, &ms, 0);
    assert_acurite(&s, -50, 50, true);

    s = (subghz_t){0};
    us = 100;
    for (unsigned i = 0; i < 3; ++i)
        frame(&s, bad_checksum, 40, false, &us, &ms, 0);
    assert_empty(&s);

    s = (subghz_t){0};
    us = 100;
    for (unsigned i = 0; i < 3; ++i)
        frame(&s, bad_humidity, 40, false, &us, &ms, 0);
    assert_empty(&s);
}

static void test_nexus_repeats_and_rejections(void)
{
    const uint64_t good = 0x2a80d5f39ULL;
    const uint64_t other = 0x2a80d5f3aULL;
    const uint64_t bad_fixed = 0x2a80d5e39ULL;
    const uint64_t bad_humidity = 0x2a80d5f65ULL;
    subghz_t s = {0};
    uint32_t us = 100;
    uint32_t ms = 900;

    frame(&s, good, 36, true, &us, &ms, -50);
    assert_empty(&s);
    frame(&s, good, 36, true, &us, &ms, 0);
    assert_empty(&s);
    frame(&s, good, 36, true, &us, &ms, 0);
    assert_nexus(&s, 213, 57, 1, false);

    /* Two copies do not survive a different candidate in the middle. */
    s = (subghz_t){0};
    us = 100;
    frame(&s, good, 36, true, &us, &ms, 0);
    frame(&s, good, 36, true, &us, &ms, 0);
    frame(&s, other, 36, true, &us, &ms, 0);
    assert_empty(&s);
    frame(&s, good, 36, true, &us, &ms, 0);
    frame(&s, good, 36, true, &us, &ms, 0);
    assert_empty(&s);
    frame(&s, good, 36, true, &us, &ms, 0);
    assert_nexus(&s, 213, 57, 1, false);

    s = (subghz_t){0};
    us = 100;
    for (unsigned i = 0; i < 3; ++i)
        frame(&s, bad_fixed, 36, true, &us, &ms, 0);
    assert_empty(&s);

    s = (subghz_t){0};
    us = 100;
    for (unsigned i = 0; i < 3; ++i)
        frame(&s, bad_humidity, 36, true, &us, &ms, 0);
    assert_empty(&s);

    /* A truncated row never becomes a three-copy candidate. */
    s = (subghz_t){0};
    us = 100;
    for (unsigned i = 0; i < 3; ++i)
        frame(&s, good >> 1, 35, true, &us, &ms, 0);
    assert_empty(&s);
}

int main(void)
{
    test_acurite_repeats_and_wrap();
    test_acurite_jitter_negative_and_bad_frames();
    test_nexus_repeats_and_rejections();
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Weather(unittest.TestCase):
    def test_edge_decoder(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'weather_test.c'
            binary = Path(directory) / 'weather_test'
            source.write_text(HARNESS)
            subprocess.run([
                'cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-I' + str(TARGET), str(source), str(WEATHER), '-o', str(binary)
            ], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()

"""Host tests for the ESP32-S3 2.4 GHz survey accumulator."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


TARGET = Path(__file__).resolve().parents[1] / "main/targets/esp32s3"


@unittest.skipUnless(shutil.which("cc"), "Host C compiler unavailable")
class Survey(unittest.TestCase):
    def test_accumulation_channels_and_classes(self):
        harness = r'''
#include "survey.h"
#include <assert.h>
#include <stdint.h>

static void frame(uint8_t *row, unsigned first, unsigned count, unsigned value) {
    for (unsigned i = first; i < first + count; ++i) row[i] = (uint8_t)value;
}
static void add(survey_t *s, unsigned first, unsigned count, unsigned value, unsigned n) {
    uint8_t row[320];
    frame(row, 0, 320, 80);
    frame(row, first, count, value);
    while (n--) survey_add(s, row);
}

int main(void) {
    survey_t s = {0};
    uint8_t row[320];
    frame(row, 0, 320, 80);
    survey_add(&s, row);
    assert(s.classes[SURVEY_NONE] == 1 && s.floor_code == 80 && s.gate_code == 96);
    assert(!survey_quiet(&s) && !s.hits[319]);
    s = (survey_t){0};

    /* A uniform 80-column capture fills exactly one channel. */
    frame(row, 20, 80, 134);
    for (unsigned i = 0; i < 128; ++i) survey_add(&s, row);
    assert(s.samples == 128 && survey_channel(&s, 1) == 1000);
    assert(s.hits[19] == 0 && s.hits[20] == 128 && s.hits[99] == 128 && s.hits[100] == 0);

    /* A single strong line and a wider Bluetooth-like shape. */
    s = (survey_t){0};
    add(&s, 80, 1, 134, 128);
    assert(s.hits[80] == 128 && survey_channel(&s, 0) == 0 && survey_channel(&s, 1) == 13);
    assert(s.classes[SURVEY_NARROW] == 128 && survey_busiest(&s) == 80);
    assert(s.density[40][17] && !s.density[41][17]);
    add(&s, 80, 1, 95, 2560);
    assert(!s.density[40][17] && s.hits[80] == 128);
    add(&s, 80, 16, 96, 1);
    assert(s.classes[SURVEY_OTHER] == 1 && s.hits[80] == 129);
    s = (survey_t){0};
    add(&s, 78, 4, 134, 128);
    assert(survey_channel(&s, 1) == 50 && s.classes[SURVEY_BT] == 128);

    /* A contiguous 68-column signal centered on x=140 is a Wi-Fi-width signal. */
    s = (survey_t){0};
    add(&s, 106, 68, 134, 128);
    assert(survey_channel(&s, 5) == 850 && s.classes[SURVEY_WIFI] == 128);

    /* Per-column occupancy is averaged across frames and overlapping signals add once. */
    s = (survey_t){0};
    add(&s, 20, 80, 134, 64);
    add(&s, 60, 80, 134, 64);
    assert(survey_channel(&s, 0) == 500 && survey_channel(&s, 1) == 750);
    assert(s.hits[20] == 64 && s.hits[60] == 128 && s.hits[99] == 128 && s.hits[139] == 64);

    /* Only channel 13 stays quiet; ties and an incomplete survey are not answers. */
    s = (survey_t){0};
    assert(survey_quiet(&s) == 0);
    for (unsigned ch = 0; ch < 12; ++ch) add(&s, ch * 20, 20, 134, 10);
    assert(s.samples == 120 && survey_quiet(&s) == 0);
    add(&s, 0, 20, 134, 8);
    assert(survey_quiet(&s) == 13);
    s = (survey_t){0};
    add(&s, 0, 20, 134, 128);
    add(&s, 20, 20, 134, 128);
    assert(survey_quiet(&s) == 0); /* equal lowest channels */

    /* Long runs use bounded history/counters and remain saturated, not wrapped. */
    s = (survey_t){0};
    for (unsigned i = 0; i < 70001; ++i) survey_add(&s, row);
    assert(s.samples > 0 && s.hits[20] == s.samples && survey_channel(&s, 1) == 1000);
    assert(s.classes[SURVEY_WIFI] == s.samples && s.total == 70001);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            (d / "test.c").write_text(harness)
            exe = d / "survey"
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(TARGET),
                 str(d / "test.c"), str(TARGET / "survey.c"), "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True)

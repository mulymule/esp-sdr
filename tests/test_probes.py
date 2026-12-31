"""Exercise the firmware measurements with synthetic logic, ADC and IQ traces."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


TARGET = Path(__file__).resolve().parents[1] / 'main/targets/esp32s3'


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Probes(unittest.TestCase):
    def test_known_inputs(self):
        harness = r'''
#include "probes.h"
#include <assert.h>
static uint32_t iq[BURST_WORDS];
int main(void) {
    probe_t p;
    assert(PROBE_PIN == 2 && probe_interval(0) == 4 && probe_interval(1) == 16 && probe_interval(2) == 64);
    /* Exactly 1 kHz, 25.2% high. Reject the clipped cycles at either end. */
    for (unsigned i = 0; i < LOGIC_SAMPLES; i++)
        probe_logic_sample(&p, i, 4*i, 4, i%250 < 63);
    assert(p.hit && p.hz10 == 10000 && p.duty10 == 252 && p.periods == 4);
    assert(p.high_us == 252 && p.low_us == 748 && !p.gaps);
    for (unsigned i = 0; i < LOGIC_SAMPLES; i++)
        probe_logic_sample(&p, i, 4*i + (i >= 127 ? 25 : 0), 4, true);
    assert(!p.hit && !p.periods && p.previous && p.gaps == 1);
    for (unsigned i = 0; i < LOGIC_SAMPLES; i++)
        probe_logic_sample(&p, i, 16*i, 16, i > 400);
    assert(p.hit && !p.periods && p.edges == 1);
    probe_burst(&p, iq, 0);
    assert(!p.hit && p.peak_db == -60 && !p.active && p.elapsed == 1024);
    /* 80 consecutive 3.2 us columns, Q = -128 -> -12 dBFS. */
    for (unsigned i = BURST_WORDS / 4; i < BURST_WORDS / 2; i++) iq[i] = (1024 - 128) << 10;
    probe_burst(&p, iq, 0);
    assert(p.hit && p.longest == 256 && p.peak_db == -12 && p.active == 80 && p.gate_db == -30);
    probe_burst(&p, iq, 2);
    assert(!p.hit && !p.active && p.gate_db == -10);
    for (unsigned i = 0; i < BURST_WORDS; i++) iq[i] = 512;
    probe_burst(&p, iq, 3);
    assert(!p.hit && p.active == 320 && p.longest == 1024 && p.peak_db == 0);
    probe_burst(&p, iq, BURST_AUTO);
    assert(!p.hit && p.active == 0 && p.floor_db == 0 && p.active20 == 320);
    for (unsigned i = 0; i < BURST_WORDS; i++) iq[i] = 16;
    for (unsigned i = BURST_WORDS/4; i < BURST_WORDS/2; i++) iq[i] = 128;
    probe_burst(&p, iq, BURST_SENSITIVE);
    assert(p.hit && p.active == 80 && p.floor_db == -30 && p.gate_db == -16);
    probe_burst(&p, iq, BURST_AUTO);
    assert(!p.hit && p.gate_db == -10 && !p.active && p.active20 == 80);
    for (unsigned i = BURST_WORDS/4; i < BURST_WORDS/2; i++) iq[i] = 256;
    probe_burst(&p, iq, BURST_AUTO);
    assert(p.hit && p.active == 80 && p.floor_db == -30 && p.gate_db == -10);
    for (unsigned i = 0; i < BURST_WORDS; i++) iq[i] = 32;
    for (unsigned i = BURST_WORDS/4; i < BURST_WORDS/4 + 51; i++) iq[i] = 256;
    probe_burst(&p, iq, BURST_SENSITIVE);
    assert(!p.hit && p.active == 1 && p.floor_db == -24 && p.gate_db == -10);
    for (unsigned i = 0; i < BURST_WORDS; i++) iq[i] = 512 | (512 << 10);
    probe_burst(&p, iq, BURST_AUTO);
    assert(!p.hit && p.floor_db == 3 && p.gate_db == 23);
    p = (probe_t){0};
    probe_voltage(&p, 1330, 970);
    probe_voltage(&p, 2100, 1500);
    probe_voltage(&p, 1600, 1160);
    assert(p.value == 1160 && p.min_value == 970 && p.max_value == 1500 && p.calibrated);
    assert(p.samples == 3 && !p.saturated && p.trace[PROBE_W-1] == 23);
    probe_voltage(&p, 4088, 3000);
    assert(p.saturated);
    probe_voltage(&p, 1800, -1);
    assert(!p.calibrated && p.value == 1800 && !p.saturated && p.min_value == 1800 && p.samples == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            (d / 'test.c').write_text(harness)
            exe = d / 'probes'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(TARGET),
                            str(d / 'test.c'), str(TARGET / 'probes.c'), '-lm', '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

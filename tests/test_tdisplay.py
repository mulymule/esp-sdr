"""Host tests of the production T-Display controls, bin mapping and history."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

TARGET = Path(__file__).resolve().parents[1] / 'main/targets/esp32s3'


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class TDisplay(unittest.TestCase):
    def test_controls_and_display(self):
        harness = r'''
#include "analyser.h"
#include <assert.h>
#include <string.h>
static analyser_view_t v;
static analyser_controls_t c = {.mhz = 2442, .span = 80};
static void press(uint32_t t, bool right, unsigned ms) {
    assert(!analyser_buttons(&c, t, !right, right));
    assert(!analyser_buttons(&c, t+26, !right, right));
    assert(analyser_buttons(&c, t+ms, !right, right) == (ms >= 676));
    assert(!analyser_buttons(&c, t+ms+5, false, false));
    assert(analyser_buttons(&c, t+ms+31, false, false) == (ms < 676));
}
static void chord(uint32_t t) {
    assert(!analyser_buttons(&c, t, true, false));
    assert(!analyser_buttons(&c, t+30, true, true));
    assert(analyser_buttons(&c, t+60, true, true));
    assert(!analyser_buttons(&c, t+900, false, true));
    assert(!analyser_buttons(&c, t+930, false, true));
    assert(!analyser_buttons(&c, t+990, false, false));
    assert(!analyser_buttons(&c, t+1020, false, false));
}
int main(void) {
    assert(!analyser_buttons(&c, 1, true, false));
    assert(!analyser_buttons(&c, 8, false, false));
    assert(!analyser_buttons(&c, 40, false, false));
    assert(c.mhz == 2442);
    press(100, false, 90); assert(c.mhz == 2437);
    press(300, true, 90); assert(c.mhz == 2442);
    press(500, false, 800); assert(c.span == 40 && c.mhz == 2442);
    press(1500, false, 800); assert(c.span == 16);
    press(2500, false, 800); assert(c.span == 80);
    press(3500, true, 800); assert(c.frozen);
    press(4500, true, 800); assert(!c.frozen);
    c.mhz = 2402;
    press(UINT32_MAX - 38, false, 100); assert(c.mhz == 2482);
    press(200, true, 100); assert(c.mhz == 2402);
    c.mhz = 2442;
    v.bins[256] = 121; v.bins[768] = 110; v.bins[0] = 60;
    analyser_add(&v, &c);
    assert(v.row[80] == 121 && v.row[240] == 110 && v.row[160] == 60);
    assert(v.strongest_khz == 2422000);
    memset(v.bins, 0, sizeof(v.bins));
    v.bins[768] = 129;
    analyser_add(&v, &c);
    assert(v.row[80] == 121 && v.row[240] == 129);
    analyser_draw(&v, &c, true, NULL);
    assert(v.peak_khz == 2462000 && v.peak_dbfs == -20);
    assert(v.row[80] == 0 && v.trace[80] == 121 && v.peak[80] == 121);
    uint16_t previous = v.pixels[91][80];
    analyser_draw(&v, &c, false, "HOST");
    assert(v.pixels[91][80] == previous);
    analyser_draw(&v, &c, true, NULL);
    assert(v.pixels[92][80] == previous && v.pixels[91][80] != previous);
    assert(v.peak[80] == 120);
    chord(1000);
    assert(c.menu && c.selection == SPECTRUM && c.mhz == 2442 && c.span == 80 && !c.frozen);
    analyser_draw(&v, &c, false, NULL);
    press(2100, false, 90);
    press(2300, true, 90);
    assert(c.mode == BROADCASTS && !c.menu);
    for (unsigned i = 0; i < 4; i++) {
        press(2600 + 200*i, false, 90);
        assert(c.ble_lock == (i == 3 ? 0 : 37 + i));
    }
    press(3500, true, 90);
    assert(c.frozen);
    for (unsigned i = 0; i < BLE_PAGES; i++) {
        press(3700 + 1000*i, false, 800);
        assert(c.page == (i + 1) % BLE_PAGES && c.frozen);
        analyser_draw(&v, &c, false, NULL);
    }
    chord(7000);
    press(8100, false, 90);
    chord(8400);
    assert(!c.menu && c.mode == BROADCASTS);
    c = (analyser_controls_t){.mhz = 2442, .span = 80, .mode = CHANNEL_METER};
    memset(&v, 0, sizeof(v));
    memset(v.row, 80, sizeof(v.row));
    memset(v.row + 20, 120, 80);
    analyser_draw(&v, &c, true, NULL);
    assert(v.energy[1] == 120 * 16 && v.energy[0] == 110 * 16 && v.energy[12] == 80 * 16);
    assert(!v.row[21]);
    press(9700, false, 90);
    press(10000, false, 800);
    assert(c.zoom && c.channel == 1);
    analyser_zoom(&c, &v);
    assert(!c.zoom && c.mode == SPECTRUM && c.mhz == 2417 && c.span == 16);
    c = (analyser_controls_t){.mhz = 2442, .span = 80, .mode = PEAK_FINDER};
    v.bins[256] = 129; v.bins[257] = 128; v.bins[768] = 122;
    analyser_add(&v, &c);
    analyser_draw(&v, &c, true, NULL);
    assert(v.frequencies[0] == 2422000 && v.frequencies[1] == 2462000 && !v.frequencies[2]);
    press(11000, true, 90);
    press(11200, false, 90);
    press(11400, false, 800);
    assert(c.frozen && c.zoom);
    analyser_zoom(&c, &v);
    assert(c.mode == SPECTRUM && c.mhz == 2462 && c.span == 16 && !c.frozen);
    chord(13000);
    for (unsigned i = 0; i < 4; ++i) press(14100 + 200*i, false, 90);
    assert(c.selection == SUBGHZ);
    press(15000, true, 90);
    assert(c.mode == SUBGHZ && !c.menu && !c.band);
    v.sub.status = SUB_MISSING;
    analyser_draw(&v, &c, false, NULL);
    press(15200, false, 90);
    assert(c.band == 1 && sub_frequency_khz(c.band) == 868300);
    press(15400, true, 90);
    assert(c.frozen);
    press(15600, false, 90);
    assert(!c.frozen && c.band == 2 && sub_frequency_khz(c.band) == 915000);
    press(15800, false, 90);
    press(16000, false, 800);
    assert(c.retry && !c.band && !c.zoom && sub_frequency_khz(c.band) == 433920);
    v.sub.status = SUB_RX;
    v.sub.used = SUB_HISTORY;
    v.sub.reading = (weather_reading_t){.kind=WX_NEXUS, .temp10=-499, .humidity=100,
                                        .battery_low=true, .channel=3, .reports=1};
    analyser_draw(&v, &c, false, NULL);
    c = (analyser_controls_t){.mhz = 2442, .span = 80, .mode = LOGIC_PROBE};
    press(17000, false, 90);
    assert(c.timebase == 1 && !c.armed);
    press(17200, false, 800);
    assert(c.armed && !c.frozen);
    press(18200, true, 90);
    assert(!c.armed && c.frozen);
    chord(18500);
    assert(c.selection == LOGIC_PROBE);
    press(19700, false, 90);
    assert(c.selection == VOLT_METER);
    analyser_draw(&v, &c, false, NULL);
    press(19900, false, 90);
    assert(c.selection == OCCUPANCY);
    analyser_draw(&v, &c, false, NULL);
    press(20100, true, 90);
    assert(c.mode == OCCUPANCY && !c.menu);
    c.frozen = false; /* tdisplay_idle resets the view when leaving Logic Scope. */
    memset(&v, 0, sizeof(v));
    memset(v.bins, 80, sizeof(v.bins));
    v.bins[256] = 135;
    analyser_add(&v, &c);
    assert(v.survey.hits[80] == 1 && !v.row[80]);
    v.bins[256] = 80;
    analyser_add(&v, &c);
    assert(v.survey.hits[80] == 1 && v.survey.samples == 2);
    press(20400, true, 90);
    for (unsigned i = 0; i < 4; i++) {
        assert(c.mode == OCCUPANCY + i && c.frozen);
        analyser_draw(&v, &c, false, NULL);
        press(20700 + i*200, false, 90);
    }
    assert(c.mode == OCCUPANCY && c.frozen && v.survey.samples == 2);
    press(21600, false, 800);
    assert(c.retry && !c.frozen);
    c.mode = QUIET_CHANNELS;
    press(22600, false, 800);
    analyser_zoom(&c, &v);
    assert(c.mode == QUIET_CHANNELS && !c.zoom);
    v.survey.samples = 128;
    memset(v.survey.hits, 0, sizeof(v.survey.hits));
    for (unsigned i = 0; i < 240; i++) v.survey.hits[i] = 128;
    press(23600, false, 800);
    analyser_zoom(&c, &v);
    assert(c.mode == SPECTRUM && c.mhz == 2472 && c.span == 16);
    c.mode = RF_BURST;
    c.threshold = BURST_AUTO;
    press(24700, false, 90);
    assert(c.threshold == BURST_SENSITIVE);
    press(24900, false, 90);
    assert(c.threshold == 0);

    /* A menu hold flips once, with no open action on release. The chord
     * itself may be held beyond the threshold without triggering a flip. */
    c = (analyser_controls_t){.mhz = 2452, .span = 16, .mode = OCCUPANCY, .frozen = true};
    chord(25100);
    assert(c.menu && !c.flipped);
    press(26300, false, 90);
    assert(c.selection == PERSISTENCE);
    assert(!analyser_buttons(&c, 26600, false, true));
    assert(!analyser_buttons(&c, 26626, false, true));
    assert(!analyser_buttons(&c, 27275, false, true));
    assert(analyser_buttons(&c, 27276, false, true));
    assert(c.flipped && c.menu && c.frozen && c.selection == PERSISTENCE);
    assert(!analyser_buttons(&c, 30000, false, true));
    assert(!analyser_buttons(&c, 30010, false, false));
    assert(!analyser_buttons(&c, 30040, false, false));
    assert(c.flipped && c.menu && c.mode == OCCUPANCY && c.mhz == 2452 && c.span == 16);
    analyser_draw(&v, &c, false, NULL);
    chord(30100);
    assert(!c.menu && c.flipped && c.frozen && c.mode == OCCUPANCY);
    press(31300, true, 800);
    assert(!c.frozen && c.flipped);
    chord(32300);
    press(33500, true, 800);
    assert(!c.flipped && c.menu && c.mode == OCCUPANCY);
    press(34500, true, 90);
    assert(!c.menu && !c.flipped && c.mode == OCCUPANCY);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 'display.c'
            binary = Path(tmp) / 'display'
            source.write_text(harness)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(TARGET),
                            str(source), str(TARGET / 'analyser.c'), str(TARGET / 'ble_radio.c'),
                            str(TARGET / 'weather.c'), str(TARGET / 'probes.c'), str(TARGET / 'survey.c'),
                            '-lm', '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

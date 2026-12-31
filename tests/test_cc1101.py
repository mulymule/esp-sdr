"""Bit-level CC1101 SPI model, exercising the production driver on a host."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


TARGET = Path(__file__).resolve().parents[1] / 'main/targets/esp32s3'

GPIO = r'''
#pragma once
#include <stdint.h>
typedef int esp_err_t;
typedef struct { uint64_t pin_bit_mask; int mode, pull_up_en, pull_down_en; } gpio_config_t;
enum { ESP_OK, ESP_ERR_INVALID_STATE, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT,
       GPIO_PULLUP_ENABLE, GPIO_PULLDOWN_ENABLE, GPIO_INTR_ANYEDGE };
int gpio_config(const gpio_config_t *cfg);
int gpio_set_level(int pin, int value);
int gpio_get_level(int pin);
int gpio_install_isr_service(int flags);
int gpio_set_intr_type(int pin, int kind);
int gpio_isr_handler_add(int pin, void (*handler)(void *), void *arg);
int gpio_isr_handler_remove(int pin);
'''

MODEL = r'''
#include "subghz.h"
#include "driver/gpio.h"
#include <assert.h>
#include <string.h>
static unsigned cs = 1, clk, si, so, bits, cmd, byte, irq_level;
static unsigned missing, stuck, bad_readback, bad_rx, no_irq, sleeps;
static uint8_t regs[256];
static int64_t clock_us;
static void (*irq)(void *);
int64_t esp_timer_get_time(void) { return ++clock_us; }
void esp_rom_delay_us(unsigned us) { clock_us += us; }
int gpio_config(const gpio_config_t *cfg) {
    assert(!(cfg->pin_bit_mask & ~0x3c02ULL));
    return ESP_OK;
}
int gpio_install_isr_service(int flags) { assert(!flags); return ESP_OK; }
int gpio_set_intr_type(int pin, int kind) {
    assert(pin == CC_DATA && kind == GPIO_INTR_ANYEDGE);
    return ESP_OK;
}
int gpio_isr_handler_add(int pin, void (*handler)(void *), void *arg) {
    assert(pin == CC_DATA && !arg && !irq);
    if (no_irq) return 2;
    irq = handler;
    return ESP_OK;
}
int gpio_isr_handler_remove(int pin) { assert(pin == CC_DATA && irq); irq = 0; return ESP_OK; }
int gpio_get_level(int pin) {
    if (pin == CC_DATA) return irq_level;
    assert(pin == CC_SO && !cs);
    return missing || (!stuck && so);
}
int gpio_set_level(int pin, int value) {
    if (pin == CC_CS) {
        cs = value;
        if (!cs) so = bits = byte = cmd = 0;
    } else if (pin == CC_SI) si = value;
    else {
        assert(pin == CC_CLK);
        if (!cs && !clk && value) {
            if (bits < 8) cmd = (cmd << 1) | si;
            else {
                unsigned reg = cmd >= 0xc0 ? cmd : cmd & 0x7f;
                unsigned out = regs[reg];
                if (bad_readback && reg == 0x10) out ^= 1;
                so = (out >> (15 - bits)) & 1;
                byte = (byte << 1) | si;
            }
            if (++bits == 8 && cmd >= 0x30 && cmd < 0x40) {
                /* Only reset, receive, idle and power-down strobes are permitted. */
                assert(cmd == 0x30 || cmd == 0x34 || cmd == 0x36 || cmd == 0x39);
                if (cmd == 0x30) {
                    memset(regs, 0, sizeof(regs));
                    regs[0xf1] = 0x14;
                    regs[0xf4] = 0xe0;
                }
                if (cmd == 0x34) regs[0xf5] = bad_rx ? 1 : 13;
                if (cmd == 0x36) regs[0xf5] = 1;
                if (cmd == 0x39) { assert(!irq); sleeps++; }
            } else if (bits == 16 && cmd < 0x30) regs[cmd] = byte;
        }
        clk = value;
    }
    return ESP_OK;
}
static void change(unsigned gap) {
    clock_us += gap - 1;
    irq_level ^= 1;
    irq(0);
}
static void failure(sub_status_t status) {
    subghz_t s = {0};
    int64_t before = clock_us;
    cc1101_poll(&s, 0, 100);
    assert(s.status == status && !irq && cs && clock_us - before < 20000);
    before = clock_us;
    cc1101_poll(&s, 0, 400);
    assert(clock_us == before); /* failure stays latched until explicit retry */
    cc1101_stop();
}
int main(void) {
    assert(CC_CS == 10 && CC_CLK == 12 && CC_SI == 11 && CC_SO == 13 && CC_DATA == 1);
    missing = 1; failure(SUB_MISSING); missing = 0;
    stuck = 1; failure(SUB_FAULT); stuck = 0;
    bad_readback = 1; failure(SUB_FAULT); bad_readback = 0;
    bad_rx = 1; failure(SUB_FAULT); bad_rx = 0;
    no_irq = 1; failure(SUB_IRQ); no_irq = 0;
    for (unsigned band = 0; band < SUB_BANDS; band++) {
        subghz_t s = {0};
        unsigned start = sleeps;
        cc1101_poll(&s, band, 100);
        assert(s.status == SUB_RX && s.version == 20 && !!irq == !band);
        assert(regs[2] == 0x0d && regs[8] == 0x32 && regs[0x12] == 0x30);
        unsigned f = (regs[13] << 16) | (regs[14] << 8) | regs[15];
        assert(((uint64_t)f * 26000 + 32768) / 65536 == sub_frequency_khz(band));
        if (!band) {
            change(100); change(500); change(8912);
            for (int i = 39; i >= 0; i--) {
                change(500); change((0xca21064c3dULL >> i) & 1 ? 1968 : 976);
            }
            change(500); change(8912);
            cc1101_poll(&s, band, 200);
            assert(s.reading.reports == 1 && s.reading.temp10 == 262 && s.reading.humidity == 76);
            for (unsigned i = 0; i < 300; i++) change(500);
            cc1101_poll(&s, band, 390);
            assert(s.overruns == 1 && !s.parser.synced && s.reading.reports == 1);
        }
        cc1101_poll(&s, band, 450);
        assert(s.samples && s.rssi == -90 && s.peak == -90 && s.history[SUB_HISTORY-1] == -90);
        if (!band) {
            regs[0xf5] = 1;
            cc1101_poll(&s, band, 550);
            assert(!irq && s.status == SUB_FAULT);
        }
        cc1101_stop();
        assert(!irq && cs && sleeps == start + 1);
    }
    subghz_t sweep = {.task = CC_SWEEP};
    cc1101_poll(&sweep, 0, 1000);
    for (unsigned i = 0; i < 41; i++) {
        unsigned f = (regs[13] << 16) | (regs[14] << 8) | regs[15];
        assert(((uint64_t)f * 26000 + 32768) / 65536 == 431920 + i * 100);
        regs[0xf4] = i == 20 ? 28 : 0xe0;
        cc1101_poll(&sweep, 0, 1006 + i * 6);
        assert(!irq && sweep.status == SUB_RX && sweep.scan[i] == (i == 20 ? -60 : -90));
    }
    assert(sweep.strongest_khz == 433920 && sweep.sweeps == 1 && !sweep.step);
    cc1101_stop();
    subghz_t pulses = {.task = CC_PULSES};
    cc1101_poll(&pulses, 1, 1500);
    assert(irq && pulses.status == SUB_RX);
    irq_level = 0;
    change(120);
    change(510);
    change(1580);
    cc1101_poll(&pulses, 1, 1510);
    assert(pulses.widths == 2 && pulses.high_us == 510 && pulses.low_us == 1580);
    assert(pulses.pulse_bins[3] == 1 && pulses.pulse_bins[4] == 1);
    cc1101_stop();
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'Host C compiler unavailable')
class Cc1101(unittest.TestCase):
    def test_receive_only_driver(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / 'driver').mkdir()
            (d / 'driver/gpio.h').write_text(GPIO)
            (d / 'esp_timer.h').write_text('int64_t esp_timer_get_time(void);\n')
            (d / 'esp_rom_sys.h').write_text('void esp_rom_delay_us(unsigned);\n')
            (d / 'model.c').write_text(MODEL)
            exe = d / 'radio'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(d),
                            '-I' + str(TARGET), str(d / 'model.c'), str(TARGET / 'cc1101.c'),
                            str(TARGET / 'weather.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

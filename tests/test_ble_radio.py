"""Host-vector tests for the portable ESP32-S3 BLE legacy-advertising decoder."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


TARGET = Path(__file__).resolve().parents[1] / "main/targets/esp32s3"


@unittest.skipUnless(shutil.which("cc"), "Host C compiler unavailable")
class BleRadio(unittest.TestCase):
    def test_synthetic_legacy_advertisements(self):
        harness = r'''
#include "ble_radio.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PI 3.14159265358979323846
#define SAMPLE_RATE 16000000.0
#define MAX_SAMPLES BLE_IQ_WORDS

static uint32_t iq[MAX_SAMPLES];

static void check(int condition, int line) {
    if (!condition) {
        fprintf(stderr, "BLE host check failed at line %d\n", line);
        fflush(stderr);
        __builtin_trap();
    }
}

#define CHECK(x) check((x), __LINE__)

static uint32_t iq_word(int i, int q) {
    return ((uint32_t)i & 0x3ffu) | (((uint32_t)q & 0x3ffu) << 10);
}

/* Normal (non-reflected) advertising CRC, fed by the transmitted PDU bits. */
static uint32_t crc24(const uint8_t *p, unsigned n) {
    uint32_t crc = 0x555555u;
    while (n--) {
        for (unsigned bit = 0; bit < 8; bit++) {
            unsigned feedback = ((crc >> 23) & 1u) ^ ((p[0] >> bit) & 1u);
            crc = (crc << 1) & 0xffffffu;
            if (feedback) crc ^= 0x65bu;
        }
        p++;
    }
    return crc;
}

/* Build PDU + CRC, whiten the complete on-air bit stream, and emit reversed
 * continuous phase FSK as IQ10. A non-zero lead is a sample-timing offset. The
 * small frequency offset and arbitrary initial phase exercise acquisition. */
static size_t emit(unsigned channel, uint8_t type, const uint8_t *ad,
                   unsigned ad_n, bool bad_crc, unsigned lead,
                   double frequency_offset) {
    uint8_t pdu[2 + 37];
    unsigned pdu_n = 2 + 6 + ad_n;
    CHECK(pdu_n <= 37);
    pdu[0] = type;
    pdu[1] = (uint8_t)(6 + ad_n);
    memset(pdu + 2, 0, 6); /* synthetic public advertiser address */
    memcpy(pdu + 8, ad, ad_n);

    uint32_t crc = crc24(pdu, pdu_n);
    static const uint8_t prefix[] = {0xaa, 0xd6, 0xbe, 0x89, 0x8e};
    unsigned prefix_n = sizeof(prefix) * 8;
    unsigned bits_n = prefix_n + (pdu_n + 3) * 8;
    uint8_t bits[48 * 8];
    unsigned out = 0;
    for (unsigned j = 0; j < sizeof(prefix); j++) {
        for (unsigned bit = 0; bit < 8; bit++) bits[out++] = (prefix[j] >> bit) & 1u;
    }
    for (unsigned j = 0; j < pdu_n; j++) {
        for (unsigned bit = 0; bit < 8; bit++) bits[out++] = (pdu[j] >> bit) & 1u;
    }
    /* The advertising CRC is appended most-significant bit first. */
    for (int bit = 23; bit >= 0; bit--) bits[out++] = (crc >> bit) & 1u;
    CHECK(out == bits_n);

    uint8_t whitening = (uint8_t)(channel + 64);
    for (unsigned j = prefix_n; j < bits_n; j++) {
        unsigned bit = bits[j] ^ (whitening & 1u);
        whitening = (uint8_t)((whitening >> 1) ^ ((whitening & 1u) ? 0x44u : 0));
        if (bad_crc && j == bits_n - 1) bit ^= 1u;
        bits[j] = (uint8_t)bit;
    }

    CHECK(lead + bits_n * 16 + 64 <= MAX_SAMPLES);
    for (unsigned j = 0; j < lead; j++) iq[j] = iq_word(0, 0);
    double phase = 0.37;
    size_t sample = lead;
    for (unsigned j = 0; j < bits_n; j++) {
        /* The receiver's IF is reversed: one is -4.25 MHz and zero is
         * -3.75 MHz. The phase is deliberately continuous at bit edges. */
        double frequency = -(4000000.0 + (bits[j] ? 250000.0 : -250000.0))
                         + frequency_offset;
        double step = 2.0 * PI * frequency / SAMPLE_RATE;
        for (unsigned k = 0; k < 16; k++, sample++) {
            int i = (int)lrint(430.0 * cos(phase));
            int q = (int)lrint(430.0 * sin(phase));
            iq[sample] = iq_word(i, q);
            phase += step;
        }
    }
    for (unsigned j = 0; j < 64; j++) iq[sample++] = iq_word(0, 0);
    return sample;
}

static void receive(ble_monitor_t *m, unsigned channel, uint8_t type,
                    const uint8_t *ad, unsigned ad_n, bool bad_crc,
                    unsigned lead, double frequency_offset,
                    size_t truncate, uint32_t now_ms) {
    size_t count = emit(channel, type, ad, ad_n, bad_crc, lead, frequency_offset);
    CHECK(truncate <= count);
    memset(m, 0, sizeof(*m));
    ble_receive(m, channel, iq, count - truncate, now_ms);
}

static void test_valid_and_rejection(void) {
    static const uint8_t generic[] = {3, 0x09, 'H', 'I'};
    ble_monitor_t m;
    receive(&m, 37, 0x02, generic, sizeof(generic), false, 7, 1800.0, 0, 100);
    CHECK(m.packets == 1); /* all four discriminator phases count once */
    CHECK(m.per_channel[0] == 1 && m.formats[BLE_GENERIC] == 1);
    CHECK(m.last_channel == 37 && m.last_type == 2);
    CHECK(m.last_bytes == sizeof(generic));
    CHECK(m.last_ms == 100);

    receive(&m, 37, 0x02, generic, sizeof(generic), true, 7, 1800.0, 0, 101);
    CHECK(m.packets == 0);
    receive(&m, 36, 0x02, generic, sizeof(generic), false, 7, 1800.0, 0, 102);
    CHECK(m.packets == 0);
    receive(&m, 37, 0x01, generic, sizeof(generic), false, 7, 1800.0, 0, 103);
    CHECK(m.packets == 0);
    receive(&m, 37, 0x02, generic, sizeof(generic), false, 7, 1800.0, 150, 104);
    CHECK(m.packets == 0);
    size_t n = emit(37, 0x06, generic, sizeof(generic), false, 47, -35000);
    ble_receive(&m, 38, iq, n, 105); /* valid channel, wrong whitening sequence */
    CHECK(m.packets == 0);
    memcpy(iq + n, iq, n * sizeof(*iq));
    ble_receive(&m, 37, iq, 2 * n, 106);
    CHECK(m.packets == 2 && m.last_type == 6);
    memset(iq, 0, sizeof(iq));
    ble_receive(&m, 37, iq, MAX_SAMPLES, 107);
    ble_receive(&m, 37, iq, MAX_SAMPLES + 1, 108);
    CHECK(m.packets == 2);
}

static void test_bthome(void) {
    /* BTHome v2: battery 90%, signed -9.99 C, and 100.00% RH. */
    static const uint8_t bthome[] = {
        12, 0x16, 0xd2, 0xfc, 0x40,
        0x01, 90, 0x02, 0x19, 0xfc, 0x03, 0x10, 0x27
    };
    static const uint8_t locked[] = {6, 0x16, 0xd2, 0xfc, 0x41, 0x01, 90};
    static const uint8_t malformed[] = {6, 0x16, 0xd2, 0xfc, 0x40, 0x02, 0x19};
    ble_monitor_t m;

    receive(&m, 38, 0x02, bthome, sizeof(bthome), false, 5, -1200.0, 0, 200);
    CHECK(m.packets == 1 && m.formats[BLE_BTHOME] == 1);
    CHECK(m.readings == 1 && m.reading_format == BLE_BTHOME);
    CHECK(m.reading.fields == (BLE_TEMP | BLE_RH | BLE_BATT));
    CHECK(m.reading.temperature == -999 && m.reading.humidity == 10000);
    CHECK(m.reading.battery == 90 && m.reading_ms == 200);

    receive(&m, 38, 0x02, locked, sizeof(locked), false, 9, 900.0, 0, 201);
    CHECK(m.packets == 1 && m.formats[BLE_BTHOME_LOCKED] == 1);
    CHECK(m.readings == 0 && m.reading.fields == 0);

    receive(&m, 38, 0x02, malformed, sizeof(malformed), false, 3, 600.0, 0, 202);
    CHECK(m.packets == 1 && m.formats[BLE_GENERIC] == 1);
    CHECK(m.readings == 0 && m.reading.fields == 0);
}

static void test_eddystone_and_ibeacon(void) {
    /* TLM v0 with usable 3124 mV and +1.50 C values. */
    static const uint8_t tlm[] = {
        17, 0x16, 0xaa, 0xfe, 0x20, 0x00, 0x0c, 0x34,
        0x01, 0x80, 0, 0, 0, 0, 0, 0, 0, 0
    };
    /* TLM v0's distinct unsupported-value sentinels: VBAT=0 and TEMP=-128 C. */
    static const uint8_t tlm_sentinel[] = {
        17, 0x16, 0xaa, 0xfe, 0x20, 0x00, 0x00, 0x00,
        0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    static const uint8_t ibeacon[] = {
        26, 0xff, 0x4c, 0x00, 0x02, 0x15,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0
    };
    ble_monitor_t m;

    receive(&m, 39, 0x02, tlm, sizeof(tlm), false, 11, -800.0, 0, 300);
    CHECK(m.packets == 1 && m.formats[BLE_TLM] == 1);
    CHECK(m.readings == 1 && m.reading.fields == (BLE_TEMP | BLE_MV));
    CHECK(m.reading.temperature == 150 && m.reading.mv == 0x0c34);

    receive(&m, 39, 0x02, tlm_sentinel, sizeof(tlm_sentinel), false, 13, 700.0, 0, 301);
    CHECK(m.packets == 1 && m.formats[BLE_TLM] == 1);
    CHECK(m.readings == 0 && m.reading.fields == 0);

    receive(&m, 37, 0x02, ibeacon, sizeof(ibeacon), false, 6, 1100.0, 0, 302);
    CHECK(m.packets == 1 && m.formats[BLE_IBEACON] == 1);
    CHECK(m.readings == 0 && m.last_bytes == sizeof(ibeacon));
    CHECK(m.counts[0] == 1 && m.last_company == 0x4c);
    CHECK(!strcmp(ble_company_name(m.last_company), "APPLE"));
}

static void test_ruuvi_and_manufacturer(void) {
    /* Ruuvi RAWv2. Ignore the movement data, sequence and embedded address. */
    uint8_t ad[28] = {27, 0xff, 0x99, 0x04, 5, 0x13, 0x88, 0x4e, 0x20};
    ad[17] = 0xaf; ad[18] = 0x16; /* 1400 mV above the 1600 mV offset */
    ble_monitor_t m;
    receive(&m, 37, 0, ad, sizeof(ad), false, 61, 12000, 0, 410);
    CHECK(m.packets == 1 && m.last_format == BLE_RUUVI && m.last_company == 0x0499);
    CHECK(m.reading.fields == (BLE_TEMP | BLE_RH | BLE_MV));
    CHECK(m.reading.temperature == 2500 && m.reading.humidity == 5000 && m.reading.mv == 3000);
    ad[5] = 0x80; ad[6] = 0;
    ad[7] = ad[8] = ad[17] = ad[18] = 0xff;
    receive(&m, 39, 0, ad, sizeof(ad), false, 11, -12000, 0, 411);
    CHECK(m.packets == 1 && m.last_format == BLE_RUUVI && !m.readings);
    ad[0] = 28; /* length runs past the end of the advertising data */
    receive(&m, 39, 0, ad, sizeof(ad), false, 42, 0, 0, 412);
    CHECK(m.packets == 1 && m.last_format == BLE_GENERIC && !m.counts[0]);
    uint8_t manufacturer[] = {2, 1, 6, 4, 0xff, 0, 0, 1};
    for (unsigned i = 0; i <= BLE_COMPANIES; i++) {
        manufacturer[5] = i;
        size_t n = emit(39, 0, manufacturer, sizeof(manufacturer), false, i, 0);
        ble_receive(&m, 39, iq, n, 413 + i);
        CHECK(m.last_format == BLE_MANUFACTURER && m.last_company == i);
    }
    CHECK(m.others == 1 && m.companies[0] == 0 && m.counts[0] == 1);
}

int main(void) {
    CHECK(ble_frequency(37) == 2402 && ble_frequency(38) == 2426);
    CHECK(ble_frequency(39) == 2480 && ble_frequency(36) == 0);
    test_valid_and_rejection();
    test_bthome();
    test_eddystone_and_ibeacon();
    test_ruuvi_and_manufacturer();
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "ble_radio_host.c"
            binary = Path(tmp) / "ble_radio_host"
            source.write_text(harness)
            subprocess.run(
                [
                    "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I" + str(TARGET), str(source), str(TARGET / "ble_radio.c"),
                    "-lm", "-o", str(binary),
                ],
                check=True,
            )
            subprocess.run([str(binary)], check=True)

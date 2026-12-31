/* Optional 26 MHz CC1101, receive only. Register map and reset sequence:
 * TI SWRS061I sections 10, 19, 27 and 29. OOK starting values from DN022.
 * A short software SPI transaction lets SO double as CHIP_RDYn. */
#include "subghz.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include <string.h>

enum {
    SRES = 0x30, SRX = 0x34, SIDLE = 0x36, SPWD = 0x39,
    PARTNUM = 0xf0, VERSION = 0xf1, RSSI = 0xf4, MARCSTATE = 0xf5,
    RX_STATE = 0x0d, EDGE_COUNT = 256
};
static bool attempted, chip, attached, service;
static uint32_t last_sample;

/* The interrupt never touches memory shared with the USB capture engine.
 * One producer and one consumer. Each event stores the new level in bit 0. */
static uint32_t edges[EDGE_COUNT];
static unsigned head, tail, lost;

static void edge(void *arg) {
    (void)arg;
    uint32_t time = (uint32_t)esp_timer_get_time();
    unsigned h = __atomic_load_n(&head, __ATOMIC_RELAXED);
    unsigned next = (h + 1) % EDGE_COUNT;
    if (next == __atomic_load_n(&tail, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&lost, 1, __ATOMIC_RELEASE);
        return;
    }
    edges[h] = (time & ~1u) | gpio_get_level(CC_DATA);
    __atomic_store_n(&head, next, __ATOMIC_RELEASE);
}

static void pulse_width(subghz_t *s, bool high, uint32_t us) {
    /* Summarise durations only. Noise on an unsquelched input also creates edges. */
    static const uint32_t limits[] = {100, 250, 500, 1000, 2000, 5000, 10000};
    uint32_t width = us - s->pulse_time;
    if (s->pulse_seen && s->pulse_high != high && width && width < 1000000) {
        unsigned i = 0;
        while (i < sizeof(limits) / sizeof(limits[0]) && width >= limits[i]) i++;
        s->pulse_bins[i]++;
        s->widths++;
        if (high) s->low_us = width;
        else s->high_us = width;
    }
    s->edges++;
    s->pulse_high = high;
    s->pulse_seen = true;
    s->pulse_time = us;
}

static void drain(subghz_t *s, uint32_t now_ms) {
    unsigned end = __atomic_load_n(&head, __ATOMIC_ACQUIRE);
    unsigned i = __atomic_load_n(&tail, __ATOMIC_RELAXED);
    if (__atomic_load_n(&lost, __ATOMIC_ACQUIRE)) {
        /* Never try to join a partial frame across a dropped transition. */
        s->overruns++;
        s->parser = (weather_parser_t){0};
        s->pulse_seen = false;
        __atomic_store_n(&tail, end, __ATOMIC_RELEASE);
        __atomic_store_n(&lost, 0, __ATOMIC_RELEASE);
        return;
    }
    while (i != end) {
        uint32_t event = edges[i];
        if (s->task == CC_PULSES) pulse_width(s, event & 1u, event & ~1u);
        else weather_edge(s, event & 1u, event & ~1u, now_ms);
        i = (i + 1) % EDGE_COUNT;
    }
    __atomic_store_n(&tail, end, __ATOMIC_RELEASE);
}

static bool ready(void) {
    int64_t limit = esp_timer_get_time() + 3000;
    while (gpio_get_level(CC_SO)) {
        if (esp_timer_get_time() >= limit) return false;
    }
    return true;
}

static uint8_t shift(uint8_t out) {
    uint8_t in = 0;
    for (unsigned i = 0; i < 8; i++) {
        gpio_set_level(CC_SI, out >> 7);
        esp_rom_delay_us(1);
        gpio_set_level(CC_CLK, 1);
        in = (in << 1) | gpio_get_level(CC_SO);
        esp_rom_delay_us(1);
        gpio_set_level(CC_CLK, 0);
        out <<= 1;
    }
    return in;
}

static bool transfer(uint8_t cmd, uint8_t *data) {
    gpio_set_level(CC_CS, 0);
    bool ok = ready();
    if (ok) {
        shift(cmd);
        if (data) *data = shift(*data);
        if (cmd == SRES) {
            esp_rom_delay_us(50);
            ok = ready();
        }
    }
    gpio_set_level(CC_CS, 1);
    esp_rom_delay_us(2);
    return ok;
}

static bool read_byte(uint8_t address, uint8_t *value) {
    *value = 0;
    return transfer(address | 0x80, value);
}

static unsigned tune_khz(const subghz_t *s) {
    unsigned center = sub_frequency_khz(s->band);
    if (!center || s->task != CC_SWEEP) return center;
    return center - (SUB_STEPS / 2) * SUB_STEP_KHZ + s->step * SUB_STEP_KHZ;
}

static bool frequency(unsigned khz) {
    uint32_t f = ((uint64_t)khz * 65536 + 13000) / 26000;
    for (unsigned j = 0; j < 3; j++) {
        uint8_t byte = f >> (16 - 8 * j), expected = byte;
        if (!transfer(0x0d + j, &byte) || !read_byte(0x0d + j, &byte) || byte != expected) return false;
    }
    return true;
}

static bool program(unsigned khz) {
    /* 26 MHz crystal, 203 kHz filter, 4.8 kbaud, asynchronous ASK/OOK,
     * no sync word, carrier qualification, packet FIFO or TX transitions. */
    const uint8_t config[][2] = {
        {0x00, 0x2e}, {0x02, 0x0d}, /* GDO2 high impedance, GDO0 demodulated data */
        {0x03, 0x47}, {0x07, 0x00}, {0x08, 0x32}, {0x0b, 0x06},
        {0x10, 0x87}, {0x11, 0x83}, {0x12, 0x30},
        {0x17, 0x0c}, {0x18, 0x18}, /* remain in RX, calibrate on entry */
        {0x1b, 0x04}, {0x1c, 0x00}, {0x1d, 0x92},
        {0x21, 0xb6}, {0x2c, 0x81}, {0x2d, 0x35}
    };
    for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
        uint8_t v = config[i][1];
        if (!transfer(config[i][0], &v)) return false;
        if (!read_byte(config[i][0], &v) || v != config[i][1]) return false;
    }
    return frequency(khz);
}

static bool in_rx(void) {
    /* Status registers can change during an SPI read. Require two matches. */
    uint8_t a, b;
    return read_byte(MARCSTATE, &a) && read_byte(MARCSTATE, &b) &&
           (a & 31) == RX_STATE && (b & 31) == RX_STATE;
}

static sub_status_t start(subghz_t *s, unsigned band) {
    unsigned khz = tune_khz(s);
    if (!khz) return SUB_FAULT;
    gpio_config_t pins = {.mode = GPIO_MODE_INPUT, .pin_bit_mask = 1ULL << CC_SO,
                          .pull_up_en = GPIO_PULLUP_ENABLE};
    if (gpio_config(&pins) != ESP_OK) return SUB_FAULT;
    pins = (gpio_config_t){.mode = GPIO_MODE_INPUT, .pin_bit_mask = 1ULL << CC_DATA,
                           .pull_down_en = GPIO_PULLDOWN_ENABLE};
    if (gpio_config(&pins) != ESP_OK) return SUB_FAULT;
    gpio_set_level(CC_CS, 1);
    gpio_set_level(CC_CLK, 1);
    gpio_set_level(CC_SI, 0);
    pins = (gpio_config_t){.mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << CC_CS) | (1ULL << CC_CLK) | (1ULL << CC_SI)};
    if (gpio_config(&pins) != ESP_OK) return SUB_FAULT;
    gpio_set_level(CC_CS, 0);
    esp_rom_delay_us(50);
    gpio_set_level(CC_CS, 1);
    gpio_set_level(CC_CLK, 0);
    esp_rom_delay_us(50);
    if (!transfer(SRES, NULL)) return SUB_MISSING;
    uint8_t part, version;
    if (!read_byte(PARTNUM, &part) || !read_byte(VERSION, &version) ||
        part != 0 || !version || version == 255) return SUB_FAULT;
    chip = true;
    s->version = version;
    if (!program(khz) || !transfer(SRX, NULL)) return SUB_FAULT;
    esp_rom_delay_us(1800);
    if (!in_rx() && !in_rx()) return SUB_FAULT;
    if ((band == 0 && s->task == CC_WEATHER) || s->task == CC_PULSES) {
        if (!service) {
            esp_err_t err = gpio_install_isr_service(0);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return SUB_IRQ;
            service = true;
        }
        head = tail = lost = 0;
        if (gpio_set_intr_type(CC_DATA, GPIO_INTR_ANYEDGE) != ESP_OK ||
            gpio_isr_handler_add(CC_DATA, edge, NULL) != ESP_OK) return SUB_IRQ;
        attached = true;
    }
    return SUB_RX;
}

static void idle(void) {
    if (attached) {
        gpio_isr_handler_remove(CC_DATA);
        attached = false;
    }
    if (chip) {
        if (transfer(SIDLE, NULL)) transfer(SPWD, NULL);
        chip = false;
    }
}

void cc1101_stop(void) {
    idle();
    attempted = false;
}

void cc1101_poll(subghz_t *s, unsigned band, uint32_t now_ms) {
    if (!attempted) {
        attempted = true;
        s->band = band;
        s->parser = (weather_parser_t){0};
        s->pulse_seen = false;
        s->status = start(s, band);
        if (s->status != SUB_RX) idle();
        last_sample = now_ms;
    }
    if (s->status != SUB_RX) return;
    if (attached) drain(s, now_ms);
    if (now_ms - last_sample < (s->task == CC_SWEEP ? 6u : 50u)) return;
    last_sample = now_ms;
    uint8_t raw;
    if ((!in_rx() && !in_rx()) || !read_byte(RSSI, &raw)) {
        idle();
        s->status = SUB_FAULT;
        return;
    }
    /* TI nominal 74 dB offset. Actual levels depend on the RF module. */
    s->rssi = (int8_t)raw / 2 - 74;
    if (!s->samples || s->rssi > s->peak) {
        s->peak = s->rssi;
        s->strongest_khz = tune_khz(s);
    }
    s->samples++;
    if (s->task == CC_SWEEP) {
        s->scan[s->step++] = s->rssi;
        if (s->step == SUB_STEPS) {
            s->sweeps++;
            s->step = 0;
        }
        /* Stay in IDLE while changing all three frequency registers.
         * The next poll leaves time for auto-calibration and RSSI settling. */
        uint8_t state;
        bool ok = transfer(SIDLE, NULL);
        esp_rom_delay_us(100);
        if (!ok || !read_byte(MARCSTATE, &state) || (state & 31) != 1 ||
            !frequency(tune_khz(s)) || !transfer(SRX, NULL)) {
            idle();
            s->status = SUB_FAULT;
        }
        return;
    }
    if (s->used < SUB_HISTORY) s->used++;
    memmove(s->history, s->history + 1, (SUB_HISTORY - 1) * sizeof(s->history[0]));
    s->history[SUB_HISTORY - 1] = s->rssi;
}

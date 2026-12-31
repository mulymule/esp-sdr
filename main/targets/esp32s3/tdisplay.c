#include "tdisplay.h"

#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_io_i80.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "burst_serial.h"
#include "ring_capture.h"

/* While standalone, the snapshot engine takes only bank 2. Banks 0 and 1
 * are contiguous, DMA-capable and already excluded from the heap. Do not
 * dereference view after yielding to a host command: RING/SPEC/IQS may
 * overwrite all three banks. No LCD DMA can outlive the serial idle hook. */
_Static_assert(sizeof(analyser_view_t) <= 2 * RING_BANK_STRIDE, "LCD would overlap IQ");
static analyser_view_t *const view = (analyser_view_t *)RING_BANK_BASE;
/* The menu pauses capture, freeing bank 2 to preserve a frozen waterfall. */
static void *const saved_water = (void *)(RING_BANK_BASE + 2 * RING_BANK_STRIDE);
enum { WATER_BYTES = (LCD_FOOT - LCD_WATER) * sizeof(view->pixels[0]) };
_Static_assert(WATER_BYTES <= RING_BANK_STRIDE, "Waterfall exceeds snapshot bank");
static analyser_controls_t controls = {.mhz = 2442, .span = 80, .threshold = BURST_AUTO};
static esp_lcd_panel_io_handle_t io;
static esp_lcd_panel_handle_t panel;
static esp_err_t lcd_error;
static bool local, fresh;
static uint32_t frames, snapshots, failures;
static int64_t next_frame, next_channel;
static const char *const modes[TOOL_COUNT] = {
    "SPECTRUM", "BLE", "CHANNELS", "PEAKS", "SUBGHZ", "SWEEP", "PULSES", "BURST", "LOGIC", "DC",
    "OCCUPANCY", "PERSIST", "SIGNALS", "QUIET"
};

enum { POWER = 15, BACKLIGHT = 38, RD = 9, KEY0 = 0, KEY14 = 14 };

#define TRY(call) ESP_RETURN_ON_ERROR((call), "tdisplay", #call)

static bool load_flip(void) {
    nvs_handle_t handle;
    if (nvs_open("tdisplay", NVS_READONLY, &handle) != ESP_OK) return false;
    uint8_t value = 0;
    esp_err_t err = nvs_get_u8(handle, "flipped", &value);
    nvs_close(handle);
    return err == ESP_OK && value == 1;
}

static esp_err_t save_flip(bool flipped) {
    nvs_handle_t handle;
    TRY(nvs_open("tdisplay", NVS_READWRITE, &handle));
    esp_err_t err = nvs_set_u8(handle, "flipped", flipped);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

/* The visible 170 rows are centred with a 35-row margin on either side.
 * Reverse both axes in hardware, keeping the logical framebuffer upright. */
static esp_err_t orient_panel(void) {
    return esp_lcd_panel_mirror(panel, controls.flipped, !controls.flipped);
}

static void change_orientation(void) {
    lcd_error = orient_panel();
    if (lcd_error == ESP_OK) controls.flip_unsaved = save_flip(controls.flipped) != ESP_OK;
}

static esp_err_t lcd_init(void) {
    gpio_config_t pins = {
        .pin_bit_mask = (1ULL << POWER) | (1ULL << RD) | (1ULL << BACKLIGHT),
        .mode = GPIO_MODE_OUTPUT,
    };
    TRY(gpio_config(&pins));
    TRY(gpio_set_level(BACKLIGHT, 0));
    TRY(gpio_set_level(POWER, 1));
    TRY(gpio_set_level(RD, 1));
    pins.pin_bit_mask = (1ULL << KEY0) | (1ULL << KEY14);
    pins.mode = GPIO_MODE_INPUT;
    pins.pull_up_en = GPIO_PULLUP_ENABLE;
    TRY(gpio_config(&pins));
    vTaskDelay(pdMS_TO_TICKS(20));

    esp_lcd_i80_bus_handle_t bus;
    const esp_lcd_i80_bus_config_t bus_cfg = {
        .dc_gpio_num = 7, .wr_gpio_num = 8, .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_gpio_nums = {39, 40, 41, 42, 45, 46, 47, 48},
        .bus_width = 8, .max_transfer_bytes = sizeof(view->pixels), .dma_burst_size = 16,
    };
    TRY(esp_lcd_new_i80_bus(&bus_cfg, &bus));
    const esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = 6, .pclk_hz = 10000000, .trans_queue_depth = 1,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .dc_levels.dc_data_level = 1,
        .flags.swap_color_bytes = 1,
    };
    TRY(esp_lcd_new_panel_io_i80(bus, &io_cfg, &io));
    const esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = 5, .bits_per_pixel = 16, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
    };
    TRY(esp_lcd_new_panel_st7789(io, &dev, &panel));
    TRY(esp_lcd_panel_reset(panel));
    TRY(esp_lcd_panel_init(panel));
    vTaskDelay(pdMS_TO_TICKS(20)); /* 120 ms total after SLPOUT */

    /* ST7789V porch, power and gamma values for the 1.9-inch LCD, from
     * Xinyuan-LilyGO/LilyGo-Display-IDF main/display_s3.c. */
    static const struct { uint8_t cmd, len, data[14]; } init[] = {
        {0x3a, 1, {0x05}}, {0xb2, 5, {11, 11, 0, 0x33, 0x33}},
        {0xb7, 1, {0x75}}, {0xbb, 1, {0x28}}, {0xc0, 1, {0x2c}},
        {0xc2, 1, {1}}, {0xc3, 1, {0x1f}}, {0xc6, 1, {0x13}},
        {0xd0, 1, {0xa7}}, {0xd0, 2, {0xa4, 0xa1}}, {0xd6, 1, {0xa1}},
        {0xe0, 14, {0xf0, 5, 10, 6, 6, 3, 0x2b, 0x32, 0x43, 0x36, 0x11, 0x10, 0x2b, 0x32}},
        {0xe1, 14, {0xf0, 8, 12, 11, 9, 0x24, 0x2b, 0x22, 0x43, 0x38, 0x15, 0x16, 0x2f, 0x37}},
    };
    for (unsigned i = 0; i < sizeof(init) / sizeof(init[0]); i++)
        TRY(esp_lcd_panel_io_tx_param(io, init[i].cmd, init[i].data, init[i].len));
    TRY(esp_lcd_panel_invert_color(panel, true));
    TRY(esp_lcd_panel_swap_xy(panel, true));
    controls.flipped = load_flip();
    TRY(orient_panel());
    TRY(esp_lcd_panel_set_gap(panel, 0, 35));
    TRY(esp_lcd_panel_disp_on_off(panel, true));
    return ESP_OK;
}

static esp_err_t flush(int rows) {
    TRY(esp_lcd_panel_draw_bitmap(panel, 0, 0, LCD_W, rows, view->pixels));
    /* A synchronous NOP drains the i80 transaction queue before the next
     * snapshot, repaint or host command can reuse the framebuffer. */
    return esp_lcd_panel_io_tx_param(io, 0x00, NULL, 0);
}

void tdisplay_init(void) {
    /* A panel allocation failure must leave the original receiver usable. */
    lcd_error = lcd_init();
}

static void paint(bool advance, const char *status) {
    analyser_draw(view, &controls, advance, status);
    lcd_error = flush(LCD_H);
    if (lcd_error == ESP_OK) {
        if (!frames) gpio_set_level(BACKLIGHT, 1);
        frames++;
    }
    fresh = false;
}

static void stop_inputs(void) {
    cc1101_stop();
    probe_input_stop();
}

static void sample_probe(int64_t now, bool redraw) {
    probe_t *p = &view->probe;
    if (controls.retry) {
        *p = (probe_t){0};
        controls.retry = false;
    }
    if (!redraw && now < next_frame && !controls.armed) return;
    bool ok;
    if (controls.mode == RF_BURST) {
        const uint32_t *iq = tdisplay_burst_snapshot(controls.mhz);
        ok = iq != NULL;
        if (ok) {
            probe_burst(p, iq, controls.threshold);
            snapshots++;
        } else failures++;
    } else ok = probe_input_read(p, controls.mode == VOLT_METER, controls.timebase);
    p->error = !ok;
    if (!ok || (controls.armed && p->hit)) {
        controls.armed = false;
        controls.frozen = true;
        probe_input_stop();
    }
    if (controls.armed && !redraw && now < next_frame) return;
    next_frame = now + 100000;
    paint(false, ok ? NULL : "ERROR");
    if (lcd_error != ESP_OK) probe_input_stop();
}

static bool receive(int64_t now) {
    if (controls.mode == BROADCASTS) {
        if (controls.ble_lock) view->listening = controls.ble_lock;
        else if (now >= next_channel) {
            view->listening = view->listening < 37 || view->listening == 39 ? 37 : view->listening + 1;
            next_channel = now + 450000;
        }
        const uint32_t *iq = tdisplay_ble_snapshot(view->listening);
        if (!iq) return false;
        ble_receive(&view->ble, view->listening, iq, BLE_IQ_WORDS, view->now_ms);
        return true;
    }
    analyser_controls_t tuning = controls;
    if (controls.mode != SPECTRUM) {
        tuning.mhz = 2442;
        tuning.span = 80;
    }
    if (!tdisplay_capture(tuning.mhz, tuning.span, view->bins, survey_mode(controls.mode))) return false;
    analyser_add(view, &tuning);
    return true;
}

void tdisplay_idle(void) {
    if (lcd_error != ESP_OK) return;
    int64_t now = esp_timer_get_time();
    bool redraw = !local;
    if (!local) {
        memset(controls.keys, 0, sizeof(controls.keys));
        controls.frozen = false;
    }
    unsigned mhz = controls.mhz, span = controls.span;
    analyser_mode_t mode = controls.mode;
    bool was_menu = local && controls.menu;
    bool flipped = controls.flipped;
    if (analyser_buttons(&controls, now / 1000, !gpio_get_level(KEY0), !gpio_get_level(KEY14))) {
        if (controls.flipped != flipped) {
            change_orientation();
            if (lcd_error != ESP_OK) return;
        }
        if (controls.zoom) analyser_zoom(&controls, view);
        redraw = true;
    }
    bool same_survey = survey_mode(mode) && survey_mode(controls.mode);
    if (!local || (mode != controls.mode && !same_survey) || mhz != controls.mhz || span != controls.span) {
        stop_inputs();
        memset(view, 0, sizeof(*view));
        next_channel = 0;
        local = true;
        controls.frozen = fresh = false;
        controls.armed = controls.retry = false;
    } else if (same_survey && controls.retry) {
        memset(&view->survey, 0, sizeof(view->survey));
        controls.retry = false;
    } else if (was_menu && !controls.menu && controls.mode == SPECTRUM) {
        memcpy(view->pixels[LCD_WATER], saved_water, WATER_BYTES);
    }
    if (!was_menu && controls.menu && controls.mode == SPECTRUM)
        memcpy(saved_water, view->pixels[LCD_WATER], WATER_BYTES);
    if (controls.menu || controls.frozen) {
        if (redraw) {
            stop_inputs();
            paint(false, NULL);
        }
        return;
    }
    view->now_ms = now / 1000;
    if (controls.mode == RF_BURST || controls.mode == LOGIC_PROBE || controls.mode == VOLT_METER) {
        sample_probe(now, redraw);
        return;
    }
    if (external_radio(controls.mode)) {
        if (controls.retry || controls.band != view->sub.band) {
            cc1101_stop();
            memset(&view->sub, 0, sizeof(view->sub));
            controls.retry = false;
        }
        view->sub.task = controls.mode == SUB_SWEEP ? CC_SWEEP : controls.mode == SUB_PULSES ? CC_PULSES : CC_WEATHER;
        sub_status_t old = view->sub.status;
        cc1101_poll(&view->sub, controls.band, view->now_ms);
        if (redraw || old != view->sub.status || (now >= next_frame && view->sub.status == SUB_RX)) {
            next_frame = now + 150000;
            paint(false, NULL);
            if (lcd_error != ESP_OK) cc1101_stop();
        }
        return;
    }
    if (receive(now)) {
        snapshots++;
        fresh = true;
    } else failures++;
    if (!redraw && now < next_frame) return;
    next_frame = now + (controls.mode == SPECTRUM ? 66667 : 150000);
    paint(fresh, fresh ? NULL : "RX ERR");
}

bool tdisplay_command(const char *line) {
    char h[256];
    if (!strcmp(line, "LCDROT?") || !strncmp(line, "LCDROT ", 7)) {
        if (!local || lcd_error != ESP_OK) {
            burst_serial_send("ERR lcd_idle\n", sizeof("ERR lcd_idle\n") - 1);
            return true;
        }
        if (line[6] == ' ') {
            bool flipped = !strcmp(line + 7, "180");
            if (!flipped && strcmp(line + 7, "0")) {
                burst_serial_send("ERR lcd_angle\n", sizeof("ERR lcd_angle\n") - 1);
                return true;
            }
            if (controls.flipped != flipped || controls.flip_unsaved) {
                controls.flipped = flipped;
                change_orientation();
                if (lcd_error == ESP_OK) paint(false, NULL);
                if (lcd_error != ESP_OK) {
                    burst_serial_send("ERR lcd_panel\n", sizeof("ERR lcd_panel\n") - 1);
                    return true;
                }
            }
        }
        int n = snprintf(h, sizeof(h), "LCDROT %u %s\n", controls.flipped ? 180u : 0u,
                         controls.flip_unsaved ? "UNSAVED" : "SAVED");
        burst_serial_send(h, n);
        return true;
    }
    if (!strncmp(line, "LCDMODE ", 8)) {
        const char *arg = line + 8;
        bool menu = !strcmp(arg, "MENU"), types = !strcmp(arg, "TYPES"), makers = !strcmp(arg, "MAKERS");
        unsigned i = 0;
        while (i < TOOL_COUNT && strcmp(arg, modes[i])) i++;
        if (menu) i = controls.mode;
        if (types || makers) i = BROADCASTS;
        if (i >= TOOL_COUNT || lcd_error != ESP_OK) {
            burst_serial_send("ERR lcd_mode\n", sizeof("ERR lcd_mode\n") - 1);
            return true;
        }
        bool keep = local && ((!menu && controls.mode == BROADCASTS && i == BROADCASTS) ||
                              (survey_mode(controls.mode) && survey_mode(i)));
        stop_inputs();
        controls.menu = menu;
        controls.mode = controls.selection = i;
        controls.page = types ? BLE_TYPES : makers ? BLE_MAKERS : BLE_DATA;
        if (keep) paint(false, NULL);
        else local = false; /* Initialise the view after RELEASE. */
        burst_serial_send("OK\n", 3);
        return true;
    }
    if (!strcmp(line, "SURVEY?") || !strcmp(line, "SURVEYBINS?")) {
        if (!local || !survey_mode(controls.mode) || controls.menu || lcd_error != ESP_OK) {
            burst_serial_send("ERR survey_idle\n", sizeof("ERR survey_idle\n") - 1);
            return true;
        }
        const survey_t *s = &view->survey;
        if (!strcmp(line, "SURVEYBINS?")) {
            const uint8_t *data = (const uint8_t *)s->hits;
            uint32_t crc = esp_rom_crc32_le(0, data, sizeof(s->hits));
            int n = snprintf(h, sizeof(h), "BINS %u %u %08x\n", SURVEY_COLS, s->samples, (unsigned)crc);
            if (burst_serial_send(h, n)) burst_serial_send(data, sizeof(s->hits));
            return true;
        }
        int n = snprintf(h, sizeof(h), "SURVEY %s TOTAL %u N %u FLOOR %d GATE %d QUIET %u "
                         "NONE %u WIFI %u BT %u NARROW %u OTHER %u CH10",
                         modes[controls.mode], s->total, s->samples, (int)s->floor_code / 2 - 84,
                         (int)s->gate_code / 2 - 84, survey_quiet(s), s->classes[SURVEY_NONE],
                         s->classes[SURVEY_WIFI], s->classes[SURVEY_BT], s->classes[SURVEY_NARROW],
                         s->classes[SURVEY_OTHER]);
        for (unsigned i = 0; i < SURVEY_CHANNELS; i++)
            n += snprintf(h + n, sizeof(h) - n, " %u", survey_channel(s, i));
        h[n++] = '\n';
        burst_serial_send(h, n);
        return true;
    }
    if (!strncmp(line, "BURSTCFG ", 9)) {
        static const char *const gates[BURST_GATES] = {"-30", "-20", "-10", "-40", "AUTO", "AUTO14"};
        unsigned mhz, gate = 0;
        char name[8], tail;
        if (sscanf(line + 9, "%4u %7s %c", &mhz, name, &tail) == 2 && line[13] == ' ' &&
            mhz >= 2402 && mhz <= 2482 && (mhz - 2402) % 5 == 0 && lcd_error == ESP_OK) {
            while (gate < BURST_GATES && strcmp(name, gates[gate])) gate++;
            if (gate < BURST_GATES) {
                stop_inputs();
                controls.mhz = mhz;
                controls.threshold = gate;
                controls.mode = controls.selection = RF_BURST;
                controls.menu = local = false;
                burst_serial_send("OK\n", 3);
                return true;
            }
        }
        burst_serial_send("ERR burst_args\n", sizeof("ERR burst_args\n") - 1);
        return true;
    }
    if (!strcmp(line, "BURSTARM")) {
        if (local && !controls.menu && controls.mode == RF_BURST && lcd_error == ESP_OK) {
            controls.frozen = false;
            controls.armed = true;
            burst_serial_send("OK\n", 3);
        } else burst_serial_send("ERR probe_idle\n", sizeof("ERR probe_idle\n") - 1);
        return true;
    }
    if (!strcmp(line, "PROBE?")) {
        if (!local || controls.menu || lcd_error != ESP_OK ||
            (controls.mode != LOGIC_PROBE && controls.mode != VOLT_METER && controls.mode != RF_BURST)) {
            burst_serial_send("ERR probe_idle\n", sizeof("ERR probe_idle\n") - 1);
            return true;
        }
        const probe_t *p = &view->probe;
        int n;
        if (p->error) n = snprintf(h, sizeof(h), "ERR probe_input\n");
        else if (controls.mode == VOLT_METER)
            n = snprintf(h, sizeof(h), "DC %s %u MIN %u MAX %u LIMIT %u\n", p->calibrated ? "MV" : "RAW",
                         p->value, p->min_value, p->max_value, (unsigned)p->saturated);
        else if (controls.mode == LOGIC_PROBE)
            n = snprintf(h, sizeof(h), "LOGIC US %u EDGES %u PERIODS %u HZ10 %u DUTY10 %u HIGH_US %u LOW_US %u GAPS %u\n",
                         p->elapsed, p->edges, p->periods, p->hz10, p->duty10, p->high_us, p->low_us, p->gaps);
        else n = snprintf(h, sizeof(h), "BURST MHZ %u PEAK %d GATE %d ACTIVE %u/320 LONGEST_US %u "
                          "FLOOR %d AUTO_DB %d HIT %u AT_MINUS20 %u\n",
                          controls.mhz, p->peak_db, p->gate_db, p->active, p->longest, p->floor_db,
                          controls.threshold >= BURST_AUTO ? p->gate_db - p->floor_db : 0,
                          (unsigned)p->hit, p->active20);
        if (n > 0 && (size_t)n < sizeof(h)) burst_serial_send(h, n);
        return true;
    }
    if (!strcmp(line, "SUB?")) {
        if (!local || !external_radio(controls.mode) || controls.menu || lcd_error != ESP_OK) {
            burst_serial_send("ERR sub_idle\n", sizeof("ERR sub_idle\n") - 1);
            return true;
        }
        const subghz_t *s = &view->sub;
        const weather_reading_t *r = &s->reading;
        if (s->task == CC_SWEEP || s->task == CC_PULSES) {
            int count = snprintf(h, sizeof(h), "SUB %s %s KHZ %u RSSI %d PEAK %d PK_KHZ %u SWEEPS %u "
                                 "WIDTHS %u HIGH_US %u LOW_US %u DROPS %u\n",
                                 controls.frozen ? "HOLD" : sub_status_name(s->status), modes[controls.mode],
                                 sub_frequency_khz(controls.band), s->rssi, s->peak, s->strongest_khz, s->sweeps,
                                 (unsigned)s->widths, (unsigned)s->high_us, (unsigned)s->low_us, (unsigned)s->overruns);
            if (count > 0 && (size_t)count < sizeof(h)) burst_serial_send(h, count);
            return true;
        }
        int n = snprintf(h, sizeof(h),
                         "SUB %s KHZ %u VER %02X SAMPLES %u RSSI %d PK %d EDGES %u DROPS %u "
                         "REPORTS %u TEMP10 %d RH %u LOW %u CH %u AGE_MS %u FORMAT %s\n",
                         controls.frozen ? "HOLD" : sub_status_name(s->status),
                         sub_frequency_khz(controls.band), s->version, (unsigned)s->samples,
                         s->rssi, s->peak, (unsigned)s->edges, (unsigned)s->overruns,
                         (unsigned)r->reports, r->temp10, r->humidity, (unsigned)r->battery_low,
                         r->channel, r->reports ? (unsigned)(view->now_ms - r->last_ms) : 0, weather_name(r->kind));
        if (n > 0 && (size_t)n < sizeof(h)) burst_serial_send(h, n);
        return true;
    }
    if (!strcmp(line, "RADIO?")) {
        if (!local || lcd_error != ESP_OK) {
            burst_serial_send("ERR lcd_idle\n", sizeof("ERR lcd_idle\n") - 1);
            return true;
        }
        const ble_monitor_t *b = &view->ble;
        int n = snprintf(h, sizeof(h), "RADIO %s CH %u ADV %u %u %u %u SENSORS %u TYPES",
                         controls.menu ? "MENU" : modes[controls.mode], view->listening,
                         (unsigned)b->packets, (unsigned)b->per_channel[0], (unsigned)b->per_channel[1],
                         (unsigned)b->per_channel[2], (unsigned)b->readings);
        for (unsigned i = 0; i < BLE_FORMATS; i++)
            n += snprintf(h + n, sizeof(h) - n, " %u", (unsigned)b->formats[i]);
        h[n++] = '\n';
        burst_serial_send(h, n);
        return true;
    }
    if (!strcmp(line, "LCD?")) {
        unsigned mhz = controls.mhz, span = controls.span;
        if (local && controls.mode == BROADCASTS && view->listening) {
            mhz = ble_frequency(view->listening);
            span = 16;
        } else if (external_radio(controls.mode)) {
            mhz = sub_frequency_khz(controls.band) / 1000;
            span = 0; /* External receiver. SUB? gives the exact frequency. */
        } else if (controls.mode == LOGIC_PROBE || controls.mode == VOLT_METER) {
            mhz = span = 0;
        } else if (controls.mode == RF_BURST) {
            span = 16;
        } else if (controls.mode == CHANNEL_METER || controls.mode == PEAK_FINDER || survey_mode(controls.mode)) {
            mhz = 2442;
            span = 80;
        }
        int n = snprintf(h, sizeof(h), "LCD %d %u %u %u %u %u %u %u\n", (int)lcd_error, (unsigned)local,
                         mhz, span, (unsigned)controls.frozen,
                         (unsigned)frames, (unsigned)snapshots, (unsigned)failures);
        burst_serial_send(h, n);
        return true;
    }
    if (!strcmp(line, "LCDSHOT")) {
        if (!local || lcd_error != ESP_OK || !frames) {
            burst_serial_send("ERR lcd_idle\n", sizeof("ERR lcd_idle\n") - 1);
            return true;
        }
        const uint8_t *data = (const uint8_t *)view->pixels;
        uint32_t crc = esp_rom_crc32_le(0, data, sizeof(view->pixels));
        int n = snprintf(h, sizeof(h), "RGB565 %u %u %08x\n", LCD_W, LCD_H, (unsigned)crc);
        if (burst_serial_send(h, n)) burst_serial_send(data, sizeof(view->pixels));
        return true;
    }
    if (local) {
        stop_inputs();
        if (lcd_error == ESP_OK) {
            analyser_draw(view, &controls, false, "HOST");
            lcd_error = flush(23);
        }
        local = false;
    }
    return false;
}

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ble_radio.h"
#include "subghz.h"
#include "probes.h"
#include "survey.h"

enum { LCD_W = 320, LCD_H = 170, LCD_FFT = 1024, LCD_BLOCKS = 12, CHANNELS = 13, PEAKS = 4 };
enum { LCD_WATER = 91, LCD_FOOT = 156 };
typedef enum {
    SPECTRUM, BROADCASTS, CHANNEL_METER, PEAK_FINDER, SUBGHZ, SUB_SWEEP,
    SUB_PULSES, RF_BURST, LOGIC_PROBE, VOLT_METER,
    OCCUPANCY, PERSISTENCE, SIGNAL_TYPES, QUIET_CHANNELS, TOOL_COUNT
} analyser_mode_t;
static inline bool survey_mode(analyser_mode_t m) {
    return m >= OCCUPANCY && m <= QUIET_CHANNELS;
}
static inline bool external_radio(analyser_mode_t m) {
    return m == SUBGHZ || m == SUB_SWEEP || m == SUB_PULSES;
}
typedef enum { BLE_DATA, BLE_TYPES, BLE_MAKERS, BLE_PAGES } ble_page_t;

typedef struct {
    uint32_t changed_ms, pressed_ms;
    bool raw, down, long_press;
} analyser_key_t;

typedef struct {
    unsigned mhz, span;
    bool frozen, menu, zoom;
    bool flipped, flip_unsaved;
    ble_page_t page;
    analyser_mode_t mode, selection;
    unsigned channel, peak, ble_lock;
    unsigned band;
    bool retry;
    unsigned timebase, threshold;
    bool armed;
    analyser_key_t keys[2];
} analyser_controls_t;

typedef struct {
    uint16_t pixels[LCD_H][LCD_W];
    uint8_t bins[LCD_FFT], row[LCD_W], trace[LCD_W], peak[LCD_W];
    uint8_t strongest;
    unsigned strongest_khz, peak_khz;
    int peak_dbfs;
    uint8_t peak_bins[LCD_FFT], levels[PEAKS];
    unsigned frequencies[PEAKS], energy[CHANNELS];
    ble_monitor_t ble;
    subghz_t sub;
    probe_t probe;
    survey_t survey;
    uint32_t now_ms;
    unsigned listening;
} analyser_view_t;

bool analyser_buttons(analyser_controls_t *c, uint32_t now_ms, bool left, bool right);
void analyser_zoom(analyser_controls_t *c, const analyser_view_t *v);
void analyser_add(analyser_view_t *v, const analyser_controls_t *c);
void analyser_draw(analyser_view_t *v, const analyser_controls_t *c, bool advance, const char *status);

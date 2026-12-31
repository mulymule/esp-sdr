#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Regular T-Display-S3 header labels. No SD shield on these pins. */
enum { CC_CS = 10, CC_SI = 11, CC_CLK = 12, CC_SO = 13, CC_DATA = 1 };
enum { SUB_BANDS = 3, SUB_HISTORY = 100, SUB_STEPS = 41, SUB_STEP_KHZ = 100 };
typedef enum { CC_WEATHER, CC_SWEEP, CC_PULSES } sub_task_t;
typedef enum { SUB_OFF, SUB_RX, SUB_MISSING, SUB_FAULT, SUB_IRQ } sub_status_t;
typedef enum { WX_NONE, WX_ACURITE, WX_NEXUS } weather_kind_t;

typedef struct {
    weather_kind_t kind;
    int temp10; /* tenths of a degree Celsius */
    unsigned humidity, channel; /* channel zero when the format has none */
    bool battery_low;
    uint32_t reports, last_ms;
} weather_reading_t;

typedef struct {
    uint64_t data, candidate;
    uint32_t last_edge_us, candidate_ms;
    unsigned bits, repeats;
    bool high, have_edge, mark, synced;
} weather_parser_t;

typedef struct {
    sub_status_t status;
    sub_task_t task;
    unsigned band, version;
    int rssi, peak;
    int16_t history[SUB_HISTORY];
    unsigned used;
    uint32_t samples, overruns, edges;
    int16_t scan[SUB_STEPS];
    unsigned step, strongest_khz, sweeps;
    uint32_t pulse_time, high_us, low_us, pulse_bins[8], widths;
    bool pulse_seen, pulse_high;
    weather_reading_t reading;
    weather_parser_t parser;
} subghz_t;

unsigned sub_frequency_khz(unsigned band);
const char *sub_status_name(sub_status_t status);
const char *weather_name(weather_kind_t kind);
/* Supply each transition with its new logic level and a wrapping microsecond
 * timestamp. now_ms is a separate clock so age survives the 71-minute wrap. */
void weather_edge(subghz_t *s, bool high, uint32_t us, uint32_t now_ms);
void cc1101_poll(subghz_t *s, unsigned band, uint32_t now_ms);
void cc1101_stop(void);

#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { PROBE_PIN = 2, PROBE_W = 320, LOGIC_SAMPLES = 4 * PROBE_W, BURST_WORDS = 16380 };
enum { BURST_AUTO = 4, BURST_SENSITIVE, BURST_GATES };
typedef struct {
    uint8_t trace[PROBE_W]; /* Logic bit mask, dBFS + 60, or scaled ADC history */
    unsigned samples, elapsed, edges, periods, gaps;
    unsigned hz10, duty10, high_us, low_us;
    uint32_t rise, fall, high_sum, period_sum, previous_time;
    bool have_rise, have_fall, previous, hit;
    int peak_db, gate_db, floor_db;
    unsigned longest, active, active20;
    bool calibrated, saturated, error;
    unsigned value, min_value, max_value;
} probe_t;

unsigned probe_interval(unsigned timebase);
void probe_logic_sample(probe_t *p, unsigned i, uint32_t us, unsigned interval, bool high);
void probe_burst(probe_t *p, const uint32_t *iq, unsigned threshold);
void probe_voltage(probe_t *p, unsigned raw, int mv);
void probe_input_stop(void);
bool probe_input_read(probe_t *p, bool voltage, unsigned timebase);

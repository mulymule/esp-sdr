#include "probes.h"
#include <math.h>
#include <string.h>

unsigned probe_interval(unsigned timebase) {
    return timebase == 0 ? 4 : timebase == 1 ? 16 : 64;
}

/* Count only complete rise-fall-rise cycles, using actual timestamps.
 * Each pixel holds the set of levels seen across its four samples. */
void probe_logic_sample(probe_t *p, unsigned i, uint32_t us, unsigned interval, bool high) {
    if (!i) {
        *p = (probe_t){0};
        p->previous = high;
    }
    if (i >= LOGIC_SAMPLES) return;
    p->trace[i / 4] |= high ? 2 : 1;
    if (i && us - p->previous_time > 2 * interval) p->gaps++;
    p->previous_time = us;
    if (high != p->previous) {
        p->edges++;
        if (high) {
            if (p->have_rise && p->have_fall && us != p->rise) {
                p->period_sum += us - p->rise;
                p->high_sum += p->fall - p->rise;
                p->periods++;
            }
            p->rise = us;
            p->have_rise = true;
            p->have_fall = false;
            p->hit = true;
        } else {
            p->fall = us;
            p->have_fall = true;
        }
        p->previous = high;
    }
    p->samples = i + 1;
    if (i + 1 == LOGIC_SAMPLES) {
        p->elapsed = us;
        if (p->periods && p->period_sum) {
            p->hz10 = (uint64_t)p->periods * 10000000 / p->period_sum;
            p->duty10 = (uint64_t)p->high_sum * 1000 / p->period_sum;
            p->high_us = p->high_sum / p->periods;
            p->low_us = (p->period_sum - p->high_sum) / p->periods;
        }
    }
}

/* 16 MS/s IQ10. Average squared magnitude within each ~3.2 us column.
 * The threshold is relative to a complex sinusoid of amplitude 512. */
void probe_burst(probe_t *p, const uint32_t *iq, unsigned threshold) {
    *p = (probe_t){0};
    static const int gates[] = {-30, -20, -10, -40};
    uint16_t histogram[64] = {0};
    p->peak_db = -60;
    unsigned n = 0, run = 0;
    for (unsigned x = 0; x < PROBE_W; x++) {
        unsigned end = (x + 1) * BURST_WORDS / PROBE_W;
        unsigned sum = 0, count = end - n;
        for (; n < end; n++) {
            int i = (int32_t)(iq[n] << 22) >> 22, q = (int32_t)(iq[n] << 12) >> 22;
            sum += i * i + q * q;
        }
        int db = sum ? (int)lroundf(10 * log10f((float)sum / (count * 262144.0f))) : -60;
        if (db < -60) db = -60;
        if (db > p->peak_db) p->peak_db = db;
        p->trace[x] = db + 60;
        histogram[db + 60]++;
        if (db >= -20) p->active20++;
    }
    /* Track the lower quartile within this capture, even if gain changes
     * between snapshots. The IQ magnitude can reach +3 dBFS. */
    unsigned below = 0;
    p->floor_db = -60;
    while ((below += histogram[p->floor_db + 60]) < PROBE_W / 4) p->floor_db++;
    bool automatic = threshold >= BURST_AUTO;
    p->gate_db = automatic ? p->floor_db + (threshold == BURST_SENSITIVE ? 14 : 20) : gates[threshold];
    unsigned quiet = 0;
    bool ready = false;
    for (unsigned x = 0; x < PROBE_W; x++) {
        int db = p->trace[x] - 60;
        if (db >= p->gate_db) {
            p->active++;
            if (++run > p->longest) p->longest = run;
            if (automatic) {
                /* Require a quiet lead-in and ~13 us of sustained energy. */
                if (run == 1) ready = quiet >= 16;
                if (ready && run >= 4) p->hit = true;
            } else if (x && run == 1) p->hit = true;
            quiet = 0;
        } else {
            run = 0;
            quiet = db <= p->gate_db - 3 ? quiet + 1 : 0;
        }
    }
    p->samples = n;
    p->elapsed = (n + 8) / 16;
    p->longest = (p->longest * n + PROBE_W * 8) / (PROBE_W * 16);
}

void probe_voltage(probe_t *p, unsigned raw, int mv) {
    /* Never combine extrema in different units after resuming a session. */
    if (p->samples && p->calibrated != (mv >= 0)) *p = (probe_t){0};
    p->calibrated = mv >= 0;
    p->value = p->calibrated ? (unsigned)mv : raw;
    if (!p->samples || p->value < p->min_value) p->min_value = p->value;
    if (!p->samples || p->value > p->max_value) p->max_value = p->value;
    p->saturated = raw >= 4080 || mv >= 2900;
    memmove(p->trace, p->trace + 1, PROBE_W - 1);
    p->trace[PROBE_W - 1] = raw * 60 / 4095;
    p->samples++;
}

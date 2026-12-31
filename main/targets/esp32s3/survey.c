#include "survey.h"

/* Use the 35th percentile of the central 60 MHz to follow the hardware
 * gain without letting the filter skirts or a single busy channel set it. */
static unsigned estimate_floor(const uint8_t *row) {
    uint8_t histogram[256] = {0};
    for (unsigned x = 40; x < 280; x++) histogram[row[x]]++;
    unsigned count = 0;
    for (unsigned code = 0; code < 256; code++) {
        count += histogram[code];
        if (count >= 84) return code;
    }
    return 255;
}

/* Describe the strongest occupied cluster in one FFT. Bridge small spectral
 * holes, but require density and plausible centre alignment before naming a
 * shape. These labels are never protocol or transmitter identifications. */
static survey_kind_t shape(const uint8_t *row, unsigned peak, unsigned gate) {
    if (row[peak] < gate) return SURVEY_NONE;
    unsigned lo = peak, hi = peak, active = 1;
    for (int x = (int)peak - 1; x >= 0 && (int)lo - x <= 4; x--)
        if (row[x] >= gate) { lo = x; active++; }
    for (unsigned x = peak + 1; x < SURVEY_COLS && x - hi <= 4; x++)
        if (row[x] >= gate) { hi = x; active++; }
    unsigned width = hi - lo + 1;
    unsigned mid = lo + hi + 1; /* units of 125 kHz from 2402 MHz */
    if (width <= 2) return SURVEY_NARROW;
    if (width >= 48 && width <= 96 && active * 2 >= width) {
        for (unsigned centre = 80; centre <= 560; centre += 40)
            if (mid + 12 >= centre && mid <= centre + 12) return SURVEY_WIFI;
    }
    if (width <= 8 && active * 4 >= width * 3 && (mid + 2) % 8 <= 4)
        return SURVEY_BT;
    return SURVEY_OTHER;
}

void survey_add(survey_t *s, const uint8_t *row) {
    /* Bound history without clearing the display. Carry remainders across
     * classes to keep their sum equal to the effective sample count. */
    if (s->samples == 16384) {
        s->samples /= 2;
        for (unsigned x = 0; x < SURVEY_COLS; x++) s->hits[x] /= 2;
        unsigned carry = 0;
        for (unsigned i = 0; i < SURVEY_KINDS; i++) {
            unsigned n = s->classes[i] + carry;
            s->classes[i] = n / 2;
            carry = n % 2;
        }
    }
    s->floor_code = estimate_floor(row);
    s->gate_code = s->floor_code + 16; /* 8 dB in half-dB units */
    unsigned peak = 0;
    for (unsigned x = 0; x < SURVEY_COLS; x++) {
        if (row[x] > row[peak]) peak = x;
        if (row[x] >= s->gate_code) s->hits[x]++;
    }
    s->classes[shape(row, peak, s->gate_code)]++;
    s->samples++;
    s->total++;

    /* One cell per 500 kHz and 1 dB. A single hit survives several fades. */
    for (unsigned x = 0; x < SURVEY_COLS / 2; x++) {
        uint8_t *col = s->density[x];
        if (!(s->total % 256))
            for (unsigned y = 0; y < SURVEY_ROWS; y++) col[y] /= 2;
        unsigned code = row[2*x] > row[2*x+1] ? row[2*x] : row[2*x+1];
        unsigned y = code >= 169 ? 0 : (169 - code) / 2;
        if (y < SURVEY_ROWS) col[y] = col[y] > 251 ? 255 : col[y] + 4;
    }
}

unsigned survey_channel(const survey_t *s, unsigned index) {
    if (!s->samples || index >= SURVEY_CHANNELS) return 0;
    unsigned sum = 0;
    for (unsigned x = index * 20; x < index * 20 + 80; x++) sum += s->hits[x];
    return (sum * 1000 + s->samples * 40) / (s->samples * 80);
}

unsigned survey_quiet(const survey_t *s) {
    if (s->samples < 128) return 0;
    unsigned best = 1001, channel = 0;
    for (unsigned i = 0; i < SURVEY_CHANNELS; i++) {
        unsigned score = survey_channel(s, i);
        if (score < best) {
            best = score;
            channel = i + 1;
        } else if (score == best) channel = 0;
    }
    return channel;
}

unsigned survey_busiest(const survey_t *s) {
    unsigned peak = 0;
    for (unsigned x = 1; x < SURVEY_COLS; x++)
        if (s->hits[x] > s->hits[peak]) peak = x;
    return peak;
}

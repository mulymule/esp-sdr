#pragma once

#include <stdint.h>

enum { SURVEY_COLS = 320, SURVEY_ROWS = 50, SURVEY_CHANNELS = 13 };
typedef enum { SURVEY_NONE, SURVEY_WIFI, SURVEY_BT, SURVEY_NARROW, SURVEY_OTHER, SURVEY_KINDS } survey_kind_t;

typedef struct {
    uint8_t density[SURVEY_COLS / 2][SURVEY_ROWS];
    uint16_t hits[SURVEY_COLS], classes[SURVEY_KINDS];
    unsigned samples, total, floor_code, gate_code;
} survey_t;

/* One instantaneous 80 MHz spectrum, 250 kHz per column in ascending RF order. */
void survey_add(survey_t *s, const uint8_t *row);
unsigned survey_channel(const survey_t *s, unsigned index); /* 0..12, tenths of a percent */
unsigned survey_quiet(const survey_t *s);                   /* 1..13, zero if inconclusive */
unsigned survey_busiest(const survey_t *s);                 /* column index */

#pragma once

#include "analyser.h"

void tdisplay_init(void);
void tdisplay_idle(void);
bool tdisplay_command(const char *line);
bool tdisplay_capture(unsigned mhz, unsigned span, uint8_t *bins, bool single);
const uint32_t *tdisplay_ble_snapshot(unsigned channel);
const uint32_t *tdisplay_burst_snapshot(unsigned mhz);
bool tdisplay_fft(const uint32_t *iq, uint8_t *bins, unsigned blocks);

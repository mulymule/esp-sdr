#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Passive LE 1M legacy advertisements. Only aggregate counts and the most
 * recent public measurement are retained. No address or raw payload leaves
 * the decoder. Channels are numbered 37..39 on air. */
enum { BLE_IQ_WORDS = 16380, BLE_PHASES = 4, BLE_COMPANIES = 7 };
typedef enum {
    BLE_GENERIC, BLE_IBEACON, BLE_EDDYSTONE, BLE_TLM, BLE_BTHOME, BLE_BTHOME_LOCKED,
    BLE_MANUFACTURER, BLE_SERVICE, BLE_RUUVI, BLE_FORMATS
} ble_format_t;
enum { BLE_TEMP = 1, BLE_RH = 2, BLE_BATT = 4, BLE_MV = 8 };
typedef struct {
    unsigned fields;
    int temperature;             /* hundredths of a degree Celsius */
    unsigned humidity, battery, mv; /* hundredths of % RH, %, millivolts */
} ble_reading_t;

typedef struct {
    uint32_t packets, per_channel[3], formats[BLE_FORMATS], readings;
    uint32_t last_ms, reading_ms;
    ble_format_t last_format, reading_format;
    unsigned last_channel, last_type, last_bytes;
    /* Bluetooth SIG company codes refer to data formats, never to individuals. */
    unsigned last_company, companies[BLE_COMPANIES], counts[BLE_COMPANIES], others;
    ble_reading_t reading;
    uint8_t decisions[BLE_IQ_WORDS / BLE_PHASES];
} ble_monitor_t;

unsigned ble_frequency(unsigned channel);
const char *ble_format_name(ble_format_t format);
const char *ble_company_name(unsigned code);
/* IQ is ESP-SDR packed IQ10 at 16 MS/s with LO 4 MHz below the channel. */
void ble_receive(ble_monitor_t *m, unsigned channel, const uint32_t *iq, size_t count, uint32_t now_ms);

/* Bluetooth Core, Vol 6 Part B sections 2 and 3. Only broadcast advertising
 * PDUs are accepted. No controller, pairing, scan requests or connections. */
#include "ble_radio.h"

unsigned ble_frequency(unsigned channel) {
    return channel == 37 ? 2402 : channel == 38 ? 2426 : channel == 39 ? 2480 : 0;
}

const char *ble_format_name(ble_format_t format) {
    static const char *const names[BLE_FORMATS] = {
        "LEGACY ADV", "IBEACON", "EDDYSTONE", "EDDYSTONE TLM", "BTHOME V2",
        "BTHOME LOCKED", "MANUFACTURER", "SERVICE DATA", "RUUVI RAWV2"
    };
    return (unsigned)format < BLE_FORMATS ? names[format] : "UNKNOWN";
}

/* Selected Bluetooth SIG Assigned Numbers, section 7.1. */
const char *ble_company_name(unsigned code) {
    switch (code) {
    case 0x0006: return "MICROSOFT";
    case 0x004c: return "APPLE";
    case 0x0059: return "NORDIC";
    case 0x0075: return "SAMSUNG";
    case 0x0087: return "GARMIN";
    case 0x0157: return "HUAMI";
    case 0x027d: return "HUAWEI";
    case 0x02e5: return "ESPRESSIF";
    case 0x038f: return "XIAOMI";
    case 0x0499: return "RUUVI";
    default: return NULL;
    }
}

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/* https://bthome.io/format/  Never guess the length of an unknown object. */
static bool bthome(ble_reading_t *r, const uint8_t *p, unsigned n) {
    unsigned previous = 0;
    while (n) {
        unsigned id = *p++;
        n--;
        if (id < previous) return false;
        previous = id;
        unsigned size;
        switch (id) {
        case 0x00: case 0x01: case 0x2e: case 0x57: case 0x58: size = 1; break;
        case 0x02: case 0x03: case 0x0c: case 0x45: size = 2; break;
        case 0x04: case 0x05: size = 3; break; /* Pressure and illuminance */
        default: return true; /* retain only the understood prefix */
        }
        if (n < size) return false;
        if (id == 1) {
            if (*p > 100) return false;
            r->battery = *p;
            r->fields |= BLE_BATT;
        } else if (id == 2 || id == 0x45 || id == 0x57 || id == 0x58) {
            r->temperature = size == 2 ? (int16_t)le16(p) * (id == 2 ? 1 : 10)
                                      : (int8_t)*p * (id == 0x57 ? 100 : 35);
            r->fields |= BLE_TEMP;
        } else if (id == 3 || id == 0x2e) {
            r->humidity = id == 3 ? le16(p) : *p * 100u;
            if (r->humidity > 10000) return false;
            r->fields |= BLE_RH;
        } else if (id == 0x0c) {
            r->mv = le16(p);
            r->fields |= BLE_MV;
        }
        p += size;
        n -= size;
    }
    return true;
}

/* Ruuvi RAWv2 uses big-endian fields and reserves the signed minimum and
 * unsigned maxima for unavailable measurements. Ignore the embedded address. */
static ble_reading_t ruuvi(const uint8_t *data) {
    ble_reading_t r = {0};
    int t = (int16_t)((data[1] << 8) | data[2]);
    unsigned rh = (data[3] << 8) | data[4];
    unsigned voltage = ((data[13] << 8) | data[14]) >> 5;
    if (t != -32768) {
        r.temperature = (t + (t < 0 ? -1 : 1)) / 2;
        r.fields |= BLE_TEMP;
    }
    if (rh <= 40000) {
        r.humidity = (rh + 2) / 4;
        r.fields |= BLE_RH;
    }
    if (voltage != 2047) {
        r.mv = voltage + 1600;
        r.fields |= BLE_MV;
    }
    return r;
}

static ble_format_t classify(const uint8_t *p, unsigned n, ble_reading_t *reading, unsigned *company) {
    ble_format_t format = BLE_GENERIC;
    ble_reading_t r = {0};
    unsigned code = 0x10000;
    while (n) {
        unsigned len = *p++;
        n--;
        if (!len) break;
        if (len > n) return BLE_GENERIC;
        if (p[0] == 0x16 && len >= 3) {
            unsigned uuid = le16(p + 1);
            if (uuid == 0xfcd2 && len >= 5 && (p[3] >> 5) == 2) {
                if (p[3] & 1) return BLE_BTHOME_LOCKED;
                r = (ble_reading_t){0};
                if (!bthome(&r, p + 4, len - 4)) return BLE_GENERIC;
                format = BLE_BTHOME;
            } else if (uuid == 0xfeaa && len >= 4) {
                /* Eddystone-TLM v0 uses big-endian mV and signed 8.8 C.
                 * Unsupported battery and temperature have distinct sentinels. */
                if (len == 17 && p[3] == 0x20 && p[4] == 0) {
                    r = (ble_reading_t){0};
                    r.mv = (p[5] << 8) | p[6];
                    if (r.mv) r.fields |= BLE_MV;
                    int t = (int16_t)((p[7] << 8) | p[8]);
                    if (t != -32768) {
                        r.temperature = (t * 100 + (t < 0 ? -128 : 128)) / 256;
                        r.fields |= BLE_TEMP;
                    }
                    format = BLE_TLM;
                } else if (!r.fields) format = BLE_EDDYSTONE;
            } else if (format == BLE_GENERIC) format = BLE_SERVICE;
        } else if (p[0] == 0xff && len >= 3) {
            code = le16(p + 1);
            if (len == 27 && code == 0x0499 && p[3] == 5) {
                r = ruuvi(p + 3);
                format = BLE_RUUVI;
            } else if (len == 26 && code == 0x004c && p[3] == 2 && p[4] == 0x15 && !r.fields)
                format = BLE_IBEACON;
            else if (format == BLE_GENERIC || format == BLE_SERVICE) format = BLE_MANUFACTURER;
        }
        p += len;
        n -= len;
    }
    *reading = r;
    *company = code;
    return format;
}

/* Read one phase of the discriminator output. The on-air bit order is
 * LSB first. Whitening starts at the PDU header and includes the CRC. */
static bool packet(ble_monitor_t *m, unsigned channel, unsigned pos, unsigned end, uint32_t now_ms) {
    uint8_t pdu[2 + 37 + 3];
    uint8_t whitening = (uint8_t)(channel | 0x40);
    uint32_t crc = 0xaaaaaa; /* reflected advertising CRCInit 0x555555 */
    unsigned bytes = 2;
    for (unsigned j = 0; j < bytes; j++) {
        if (pos + 7 * BLE_PHASES >= end) return false;
        uint8_t octet = 0;
        for (unsigned bit = 0; bit < 8; bit++, pos += BLE_PHASES) {
            unsigned value = m->decisions[pos] ^ (whitening & 1u);
            whitening = (whitening >> 1) ^ ((whitening & 1u) ? 0x44u : 0);
            octet |= value << bit;
            crc = (crc >> 1) ^ (((crc ^ value) & 1u) ? 0xda6000u : 0);
        }
        pdu[j] = octet;
        if (j == 0) {
            unsigned type = octet & 15;
            if (type != 0 && type != 2 && type != 6) return false;
        } else if (j == 1) {
            if (octet < 6 || octet > 37) return false;
            bytes = 2 + octet + 3;
        }
    }
    if (crc) return false;
    ble_reading_t r = {0};
    /* Skip the six-byte advertiser address. Expose aggregate data only. */
    unsigned company = 0x10000;
    ble_format_t format = classify(pdu + 8, pdu[1] - 6, &r, &company);
    if (company <= 0xffff) {
        unsigned slot = 0;
        while (slot < BLE_COMPANIES && m->counts[slot] && m->companies[slot] != company) slot++;
        if (slot < BLE_COMPANIES) {
            m->companies[slot] = company;
            m->counts[slot]++;
        } else m->others++;
    }
    m->last_company = company;
    m->packets++;
    m->per_channel[channel - 37]++;
    m->formats[format]++;
    m->last_format = format;
    m->last_ms = now_ms;
    m->last_type = pdu[0] & 15;
    m->last_channel = channel;
    m->last_bytes = pdu[1] - 6;
    if (r.fields) {
        m->reading = r;
        m->reading_format = format;
        m->reading_ms = now_ms;
        m->readings++;
    }
    return true;
}

static inline int in_phase(uint32_t word) { return (int32_t)(word << 22) >> 22; }
static inline int quadrature(uint32_t word) { return (int32_t)(word << 12) >> 22; }

void ble_receive(ble_monitor_t *m, unsigned channel, const uint32_t *iq, size_t count, uint32_t now_ms) {
    if (!ble_frequency(channel) || count > BLE_IQ_WORDS) return;
    int i0 = 0, i1 = 0, i2 = 0, i3 = 0, prev_i = 0;
    int q0 = 0, q1 = 0, q2 = 0, q3 = 0, prev_q = 0;
    int d0 = 0, d1 = 0, d2 = 0;
    unsigned end = count / 4;
    for (unsigned k = 0; k < end; k++, iq += 4) {
        /* Receiver frequency is reversed. Mix the -4 MHz IF up with j^n,
         * integrate four samples, then low-pass at 4 samples per symbol. */
        int i4 = in_phase(iq[0]) - quadrature(iq[1]) - in_phase(iq[2]) + quadrature(iq[3]);
        int q4 = quadrature(iq[0]) + in_phase(iq[1]) - quadrature(iq[2]) - in_phase(iq[3]);
        int re = (i0 + 4 * (i1 + i3) + 6 * i2 + i4) >> 2;
        int im = (q0 + 4 * (q1 + q3) + 6 * q2 + q4) >> 2;
        /* Explicit taps avoid two Xtensa memmove calls per output sample. */
        i0 = i1; i1 = i2; i2 = i3; i3 = i4;
        q0 = q1; q1 = q2; q2 = q3; q3 = q4;
        /* Negative phase slope represents a one. Accumulate over one bit. */
        int d = prev_q * re - prev_i * im;
        m->decisions[k] = (d + d0 + d1 + d2) > 0;
        prev_i = re; prev_q = im;
        d2 = d1; d1 = d0; d0 = d;
    }
    uint32_t sync[BLE_PHASES] = {0};
    for (unsigned k = 0; k < end; k++) {
        uint32_t *history = &sync[k % BLE_PHASES];
        *history = (*history >> 1) | ((uint32_t)m->decisions[k] << 31);
        if (*history == 0x8e89bed6 && packet(m, channel, k + BLE_PHASES, end, now_ms)) {
            /* The same packet often validates at multiple sampling phases. */
            k += (8 + m->last_bytes + 3) * 8 * BLE_PHASES;
            for (unsigned j = 0; j < BLE_PHASES; j++) sync[j] = 0;
        }
    }
}

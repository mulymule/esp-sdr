/* Receive-only, pulse-distance weather sensors. Format references and
 * acceptance rules are in docs/cc1101.md. No transmitter IDs are exported. */
#include "subghz.h"

unsigned sub_frequency_khz(unsigned band) {
    static const unsigned khz[SUB_BANDS] = {433920, 868300, 915000};
    return band < SUB_BANDS ? khz[band] : 0;
}

const char *sub_status_name(sub_status_t status) {
    switch (status) {
    case SUB_RX: return "RX";
    case SUB_MISSING: return "MISSING";
    case SUB_FAULT: return "FAULT";
    case SUB_IRQ: return "IRQ";
    default: return "OFF";
    }
}

const char *weather_name(weather_kind_t kind) {
    if (kind == WX_ACURITE) return "ACURITE 609TXC";
    if (kind == WX_NEXUS) return "NEXUS TH";
    return "NONE";
}

/* Reject Rubicson-like temperature-only frames whose check byte can look
 * like a plausible Nexus humidity. The constant nibble is padded with zero. */
static bool rubicson(uint64_t bits) {
    uint8_t crc = 0x6c;
    uint8_t data[] = {bits >> 28, bits >> 20, bits >> 12, (bits >> 4) & 0xf0, bits};
    for (unsigned i = 0; i < sizeof(data); i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) crc = (crc << 1) ^ ((crc & 0x80) ? 0x31 : 0);
    }
    return crc == 0;
}

static void complete(subghz_t *s, uint32_t gap, uint32_t ms) {
    weather_parser_t *p = &s->parser;
    uint64_t data = p->data;
    weather_reading_t r = {0};
    if (p->bits == 40) {
        p->repeats = 0;
        unsigned sum = 0;
        for (int i = 1; i <= 4; i++) sum += (data >> (8 * i)) & 255;
        if ((sum & 255) != (data & 255)) return;
        unsigned status = (data >> 28) & 15;
        if (status != 2 && status != 10) return;
        r.kind = WX_ACURITE;
        r.battery_low = status == 10;
        r.temp10 = (data >> 16) & 4095;
        r.humidity = (data >> 8) & 255;
    } else if (p->bits == 36 && gap >= 3200 && gap <= 5000 &&
               ((data >> 8) & 15) == 15 && ((data >> 24) & 3) < 3 && !rubicson(data)) {
        /* Nexus has no checksum. Require a train of three identical frames.
         * Count a sustained train just once, starting again after a break. */
        if (data != p->candidate || ms - p->candidate_ms > 300) p->repeats = 0;
        p->candidate = data;
        p->candidate_ms = ms;
        if (p->repeats >= 3 || ++p->repeats < 3) return;
        r.kind = WX_NEXUS;
        r.battery_low = !(data & (1ULL << 27));
        r.channel = 1 + ((data >> 24) & 3);
        r.temp10 = (data >> 12) & 4095;
        r.humidity = data & 255;
    } else {
        p->repeats = 0;
        return;
    }
    if (r.temp10 >= 2048) r.temp10 -= 4096;
    if (r.temp10 < -500 || r.temp10 > 700 || !r.humidity || r.humidity > 100) return;
    r.last_ms = ms;
    r.reports = s->reading.reports + 1;
    s->reading = r;
}

void weather_edge(subghz_t *s, bool high, uint32_t us, uint32_t now_ms) {
    weather_parser_t *p = &s->parser;
    s->edges++;
    uint32_t width = us - p->last_edge_us;
    bool transition = p->have_edge && p->high != high;
    p->have_edge = true;
    p->last_edge_us = us;
    p->high = high;
    if (transition && !high && width >= 270 && width <= 790) {
        p->mark = true;
        return;
    }
    bool gap = transition && high && p->mark;
    p->mark = false;
    if (gap && width >= 3000 && width <= 15000) {
        if (p->synced) complete(s, width, now_ms);
        p->synced = true;
        p->bits = 0;
        p->data = 0;
    } else if (gap && p->synced && p->bits < 40 &&
               ((width >= 700 && width <= 1300) || (width >= 1600 && width <= 2400))) {
        p->data = (p->data << 1) | (width >= 1600);
        p->bits++;
    } else {
        p->synced = false;
        p->repeats = 0;
    }
}

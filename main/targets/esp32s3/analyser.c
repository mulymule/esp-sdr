#include "analyser.h"

#include <stdio.h>
#include <string.h>

/* RGB565 in native byte order. All drawing is independent of the LCD driver. */
#define RGB(r, g, b) ((((r) & 248) << 8) | (((g) & 252) << 3) | ((b) >> 3))
enum {
    BG = RGB(4, 10, 22), BAR = RGB(11, 24, 42), GRID = RGB(27, 48, 67),
    TEXT = RGB(235, 248, 255), MUTE = RGB(148, 182, 203), CYAN = RGB(66, 235, 248),
    GOLD = RGB(255, 187, 69), GREEN = RGB(86, 239, 169),
    TOP = 23, BOTTOM = 77, WATER = LCD_WATER, FOOT = LCD_FOOT
};

/* Five columns per glyph, low bit at the top. */
static const uint8_t glyphs[][5] = {
    ['0'] = {62,81,73,69,62}, ['1'] = {0,66,127,64,0}, ['2'] = {98,81,73,73,70},
    ['3'] = {34,65,73,73,54}, ['4'] = {24,20,18,127,16}, ['5'] = {39,69,69,69,57},
    ['6'] = {60,74,73,73,48}, ['7'] = {1,113,9,5,3}, ['8'] = {54,73,73,73,54},
    ['9'] = {6,73,73,41,30}, ['.'] = {0,96,96,0,0}, ['-'] = {8,8,8,8,8},
    ['+'] = {8,8,62,8,8}, ['A'] = {126,9,9,9,126}, ['B'] = {127,73,73,73,54},
    ['C'] = {62,65,65,65,34}, ['D'] = {127,65,65,34,28}, ['E'] = {127,73,73,73,65},
    ['F'] = {127,9,9,9,1}, ['G'] = {62,65,73,73,122}, ['H'] = {127,8,8,8,127},
    ['I'] = {0,65,127,65,0}, ['J'] = {32,64,65,63,1}, ['K'] = {127,8,20,34,65},
    ['L'] = {127,64,64,64,64}, ['M'] = {127,2,12,2,127}, ['N'] = {127,4,8,16,127},
    ['O'] = {62,65,65,65,62}, ['P'] = {127,9,9,9,6}, ['Q'] = {62,65,81,33,94},
    ['R'] = {127,9,25,41,70}, ['S'] = {70,73,73,73,49}, ['T'] = {1,1,127,1,1},
    ['U'] = {63,64,64,64,63}, ['V'] = {31,32,64,32,31}, ['W'] = {63,64,56,64,63},
    ['X'] = {99,20,8,20,99}, ['Y'] = {7,8,112,8,7}, ['Z'] = {97,81,73,69,67},
    ['d'] = {48,72,72,72,127}, ['z'] = {68,100,84,76,68},
    ['/'] = {64,32,8,2,1}, ['%'] = {35,19,8,100,98}, ['>'] = {0,65,34,20,8}
};

static void label(analyser_view_t *v, int x, int y, const char *s, int scale, uint16_t color) {
    for (; *s && x + 5 * scale <= LCD_W; s++, x += 6 * scale) {
        unsigned char ch = *s;
        if (ch >= sizeof(glyphs) / sizeof(glyphs[0])) continue;
        for (int i = 0; i < 5 * scale; i++)
            for (int j = 0; j < 7 * scale; j++)
                if (glyphs[ch][i / scale] & (1u << (j / scale))) v->pixels[y + j][x + i] = color;
    }
}

static void action(analyser_controls_t *c, bool right, bool hold) {
    if (c->menu) {
        if (right) {
            c->mode = c->selection;
            c->menu = false;
        } else c->selection = (c->selection + 1) % TOOL_COUNT;
    } else if (right && (hold || c->mode != SPECTRUM)) {
        c->frozen = !c->frozen;
    } else if (c->mode == SPECTRUM) {
        if (hold) c->span = c->span == 80 ? 40 : c->span == 40 ? 16 : 80;
        else if (right) c->mhz = c->mhz >= 2482 ? 2402 : c->mhz + 5;
        else c->mhz = c->mhz <= 2402 ? 2482 : c->mhz - 5;
        c->frozen = false;
    } else if (c->mode == BROADCASTS) {
        if (hold) c->page = (c->page + 1) % BLE_PAGES;
        else {
            c->ble_lock = !c->ble_lock ? 37 : c->ble_lock == 39 ? 0 : c->ble_lock + 1;
            c->frozen = false;
        }
    } else if (hold) c->zoom = true;
    else if (c->mode == CHANNEL_METER) c->channel = (c->channel + 1) % CHANNELS;
    else c->peak = (c->peak + 1) % PEAKS;
}

void analyser_zoom(analyser_controls_t *c, const analyser_view_t *v) {
    c->zoom = false;
    unsigned khz = c->mode == CHANNEL_METER ? (2412 + 5 * c->channel) * 1000 : v->frequencies[c->peak];
    if (!khz) return;
    c->mhz = 2402 + (khz - 2402000 + 2500) / 5000 * 5;
    c->span = 16;
    c->mode = SPECTRUM;
    c->frozen = false;
}

bool analyser_buttons(analyser_controls_t *c, uint32_t now_ms, bool left, bool right) {
    bool changed = false;
    for (unsigned i = 0; i < 2; i++) {
        analyser_key_t *key = &c->keys[i];
        bool pressed = i ? right : left;
        if (key->raw != pressed) {
            key->raw = pressed;
            key->changed_ms = now_ms;
        }
        if (key->down != pressed && now_ms - key->changed_ms >= 25) {
            key->down = pressed;
            if (pressed) {
                key->pressed_ms = now_ms;
                key->long_press = false;
            } else if (!key->long_press) {
                action(c, i, false);
                changed = true;
            }
        }
    }
    if (c->keys[0].down && c->keys[1].down) {
        /* Consume both releases, even if one key is let go much later. */
        if (!c->keys[0].long_press && !c->keys[1].long_press) {
            c->menu = !c->menu;
            c->selection = c->mode;
            changed = true;
        }
        c->keys[0].long_press = c->keys[1].long_press = true;
        return changed;
    }
    for (unsigned i = 0; i < 2; i++) {
        analyser_key_t *key = &c->keys[i];
        if (key->down && key->raw && !key->long_press && now_ms - key->pressed_ms >= 650) {
            key->long_press = true;
            action(c, i, true);
            changed = true;
        }
    }
    return changed;
}

void analyser_add(analyser_view_t *v, const analyser_controls_t *c) {
    /* ESP-SDR captures I,-Q. Reverse the natural FFT bins around DC so RF
     * increases left to right. Keep narrow peaks when mapping 1024 -> 320. */
    for (unsigned i = 0; i < LCD_FFT; i++) {
        unsigned k = (LCD_FFT + LCD_FFT / 2 - i) % LCD_FFT;
        unsigned x = i * LCD_W / LCD_FFT;
        uint8_t code = v->bins[k];
        if (c->mode == PEAK_FINDER) {
            if (code > v->peak_bins[i]) v->peak_bins[i] = code;
            continue;
        }
        if (code > v->row[x]) v->row[x] = code;
        if (c->mode == SPECTRUM && code > v->strongest) {
            v->strongest = code;
            v->strongest_khz = (c->mhz - c->span / 2) * 1000 +
                               (i * c->span * 1000 + LCD_FFT / 2) / LCD_FFT;
        }
    }
}

/* Full-scale IQ10 after the Q15 Hann FFT is 16384, or 168.58 half-dB steps. */
static int trace_y(int code) {
    int y = TOP + (169 - code) * (BOTTOM - TOP) / 80; /* 0 to -40 dBFS */
    return y < TOP ? TOP : y > BOTTOM ? BOTTOM : y;
}

static uint16_t waterfall(int code) {
    static const uint8_t colors[][3] = {
        {3, 6, 19}, {9, 20, 58}, {24, 46, 137}, {24, 113, 203},
        {29, 209, 226}, {118, 241, 154}, {255, 228, 86}, {255, 99, 47}, {255, 244, 222}
    };
    int t = (code - 49) * 128 / 100; /* -60 to -10 dBFS */
    t = t < 0 ? 0 : t > 127 ? 127 : t;
    const uint8_t *a = colors[t / 16], *b = colors[t / 16 + 1];
    int f = t % 16;
    return RGB((a[0] * (16 - f) + b[0] * f) / 16, (a[1] * (16 - f) + b[1] * f) / 16,
               (a[2] * (16 - f) + b[2] * f) / 16);
}

static void box(analyser_view_t *v, int x, int y, int w, int h, uint16_t color) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) v->pixels[j][i] = color;
}

static void footer(analyser_view_t *v, const char *left, const char *right, bool menu) {
    box(v, 0, FOOT, LCD_W, LCD_H - FOOT, BAR);
    label(v, 5, 160, "0", 1, CYAN);
    label(v, 16, 160, left, 1, TEXT);
    label(v, 127, 160, menu ? "BOTH BACK" : "BOTH MENU", 1, GOLD);
    label(v, 205, 160, "14", 1, CYAN);
    label(v, 221, 160, right, 1, TEXT);
}

static void menu(analyser_view_t *v, const analyser_controls_t *c) {
    static const char *const titles[] = {"SPECTRUM", "BLE BROADCASTS", "CHANNEL METER", "PEAK FINDER"};
    static const char *const hints[] = {"WATERFALL", "DECODE", "CH 1-13", "TOP 4"};
    for (unsigned i = 0; i < TOOL_COUNT; i++) {
        int y = 28 + 31 * i;
        bool selected = i == c->selection;
        if (selected) {
            box(v, 4, y, 312, 28, GRID);
            box(v, 4, y, 3, 28, CYAN);
        }
        label(v, 15, y + 7, selected ? ">" : " ", 2, CYAN);
        label(v, 38, y + 7, titles[i], 2, selected ? CYAN : TEXT);
        label(v, 242, y + 11, hints[i], 1, selected ? TEXT : MUTE);
    }
    footer(v, "NEXT", "OPEN", true);
}

static unsigned scaled(unsigned count, unsigned max, unsigned width) {
    if (!max) return 0;
    return count >= max ? width : (uint64_t)count * width / max;
}

static void broadcasts(analyser_view_t *v, const analyser_controls_t *c) {
    const ble_monitor_t *b = &v->ble;
    char s[64];
    snprintf(s, sizeof(s), "%s CH %u", c->ble_lock ? "LOCK" : "AUTO", v->listening);
    label(v, 184, 8, s, 1, CYAN);
    static const char *const hints[] = {"CH / HOLD TYPES", "CH / HOLD MAKERS", "CH / HOLD DATA"};
    footer(v, hints[c->page], c->frozen ? "RESUME" : "FREEZE", false);
    if (c->page == BLE_MAKERS) {
        label(v, 8, 29, "COMPANY CODE       SHARE OF ALL PACKETS", 1, MUTE);
        for (unsigned i = 0; i <= BLE_COMPANIES; i++) {
            int y = 44 + i * 14;
            unsigned count = i == BLE_COMPANIES ? b->others : b->counts[i];
            if (!count) {
                if (!i) label(v, 8, y, "WAITING FOR MANUFACTURER DATA", 1, TEXT);
                continue;
            }
            if (i == BLE_COMPANIES) label(v, 8, y, "OTHER", 1, MUTE);
            else {
                const char *name = ble_company_name(b->companies[i]);
                snprintf(s, sizeof(s), "%04X  %s", b->companies[i], name ? name : "UNLISTED");
                label(v, 8, y, s, 1, TEXT);
            }
            box(v, 121, y, 116, 7, GRID);
            box(v, 121, y, scaled(count, b->packets, 116), 7, CYAN);
            snprintf(s, sizeof(s), "%u", count);
            label(v, 248, y, s, 1, TEXT);
        }
        return;
    }
    if (c->page == BLE_TYPES) {
        for (unsigned i = 0; i < BLE_FORMATS; i++) {
            int y = 29 + i * 14;
            label(v, 8, y, ble_format_name(i), 1, b->formats[i] ? TEXT : MUTE);
            box(v, 105, y, 132, 7, GRID);
            box(v, 105, y, scaled(b->formats[i], b->packets, 132), 7, CYAN);
            snprintf(s, sizeof(s), "%u", (unsigned)b->formats[i]);
            label(v, 248, y, s, 1, TEXT);
        }
        return;
    }
    label(v, 8, 32, "CRC-VALID PACKETS", 1, MUTE);
    snprintf(s, sizeof(s), "%u", (unsigned)b->packets);
    label(v, 8, 47, s, b->packets < 1000000 ? 3 : 2, GREEN);
    for (unsigned i = 0; i < 3; i++) {
        int y = 30 + i * 16;
        snprintf(s, sizeof(s), "%u", 37 + i);
        label(v, 139, y, s, 1, v->listening == 37 + i ? GOLD : MUTE);
        box(v, 159, y, 80, 7, GRID);
        box(v, 159, y, scaled(b->per_channel[i], b->packets, 80), 7, CYAN);
        snprintf(s, sizeof(s), "%u", (unsigned)b->per_channel[i]);
        label(v, 248, y, s, 1, TEXT);
    }
    box(v, 0, 78, LCD_W, 27, BAR);
    if (b->packets) {
        const char *name = ble_format_name(b->last_format);
        if (b->last_format == BLE_MANUFACTURER) {
            name = ble_company_name(b->last_company);
            snprintf(s, sizeof(s), "MFR %04X", b->last_company);
            if (!name) name = s;
        }
        label(v, 8, 84, name, 2, CYAN);
        snprintf(s, sizeof(s), "CH %u  %u B   %s", b->last_channel, b->last_bytes,
                 b->last_type == 0 ? "ADV IND" : b->last_type == 2 ? "NONCONN" : "SCAN IND");
        label(v, 177, 81, s, 1, TEXT);
        snprintf(s, sizeof(s), "%u S AGO", (unsigned)(v->now_ms - b->last_ms) / 1000);
        label(v, 177, 94, s, 1, MUTE);
    } else label(v, 8, 88, "LISTENING FOR LEGACY ADVERTISEMENTS", 1, CYAN);
    if (!b->readings) {
        label(v, 8, 116, "SENSOR DATA", 1, GOLD);
        label(v, 8, 134, "WAITING FOR BTHOME V2 / EDDYSTONE TLM / RUUVI", 1, MUTE);
        return;
    }
    const ble_reading_t *r = &b->reading;
    snprintf(s, sizeof(s), "LAST SENSOR   %s   %u S AGO", ble_format_name(b->reading_format),
             (unsigned)(v->now_ms - b->reading_ms) / 1000);
    label(v, 8, 114, s, 1, GOLD);
    unsigned t = r->temperature < 0 ? -r->temperature : r->temperature;
    if (r->fields & BLE_TEMP) {
        snprintf(s, sizeof(s), "%s%u.%02u C", r->temperature < 0 ? "-" : "", t / 100, t % 100);
        label(v, 8, 130, s, 2, TEXT);
    }
    if (r->fields & BLE_RH) {
        snprintf(s, sizeof(s), "%u.%02u%%", r->humidity / 100, r->humidity % 100);
        label(v, 126, 130, s, 2, CYAN);
    }
    if (r->fields & BLE_BATT) {
        snprintf(s, sizeof(s), "BAT %u%%", r->battery);
        label(v, 230, 127, s, 1, GREEN);
    }
    if (r->fields & BLE_MV) {
        snprintf(s, sizeof(s), "%u MV", r->mv);
        label(v, 230, 140, s, 1, TEXT);
    }
}

static void channels(analyser_view_t *v, const analyser_controls_t *c, bool advance) {
    char s[48];
    unsigned strongest = 0;
    for (unsigned i = 0; i < CHANNELS; i++) {
        if (advance) {
            /* 80 columns at 250 kHz per column. Smooth mean log levels,
             * retaining four fractional bits. These are overlapping bands. */
            unsigned sum = 0;
            for (unsigned x = 20 * i; x < 20 * i + 80; x++) sum += v->row[x];
            unsigned level = sum / 5;
            v->energy[i] = v->energy[i] ? (3 * v->energy[i] + level + 2) / 4 : level;
        }
        if (v->energy[i] > v->energy[strongest]) strongest = i;
    }
    if (advance) memset(v->row, 0, sizeof(v->row));
    label(v, 8, 31, "RELATIVE LEVEL   20 MHz BANDS", 1, MUTE);
    snprintf(s, sizeof(s), "HIGHEST  CH %u", strongest + 1);
    label(v, 218, 31, s, 1, GOLD);
    for (unsigned i = 0; i < CHANNELS; i++) {
        int x = 7 + 24 * i;
        int h = (int)(v->energy[i] / 16) - 59;
        h = h < 1 ? 1 : h > 73 ? 73 : h;
        bool selected = i == c->channel;
        box(v, x, 46, 18, 73, GRID);
        box(v, x, 119 - h, 18, h, i == strongest ? GOLD : selected ? GREEN : CYAN);
        snprintf(s, sizeof(s), "%u", i + 1);
        label(v, x + (i < 9 ? 6 : 3), 124, s, 1, selected ? GREEN : TEXT);
        if (selected) box(v, x, 133, 18, 2, GREEN);
    }
    snprintf(s, sizeof(s), "CH %u   %u MHz     MEAN %d dBFS", c->channel + 1, 2412 + 5 * c->channel,
             (int)(v->energy[c->channel] / 32) - 84);
    label(v, 8, 142, s, 1, TEXT);
}

static void peaks(analyser_view_t *v, const analyser_controls_t *c, bool advance) {
    char s[48];
    label(v, 8, 30, "STRONGEST BINS    2 MHz MINIMUM SEPARATION", 1, MUTE);
    for (unsigned i = 0; i < PEAKS; i++) {
        if (advance) {
            int k = 0;
            for (int j = 1; j < LCD_FFT; j++) if (v->peak_bins[j] > v->peak_bins[k]) k = j;
            v->levels[i] = v->peak_bins[k];
            v->frequencies[i] = v->levels[i] ? 2402000 + (k * 80000 + 512) / LCD_FFT : 0;
            /* Suppress neighbours less than 2 MHz from the winning bin. */
            for (int j = k - 25; j <= k + 25; j++)
                if (j >= 0 && j < LCD_FFT) v->peak_bins[j] = 0;
        }
        int y = 44 + 27 * i;
        bool selected = i == c->peak;
        if (selected) box(v, 4, y, 312, 24, GRID);
        unsigned f = (v->frequencies[i] + 5) / 10;
        if (!f) continue;
        snprintf(s, sizeof(s), "%s%u.%02u", selected ? "> " : "  ", f / 100, f % 100);
        label(v, 6, y + 5, s, 2, selected ? CYAN : TEXT);
        label(v, 120, y + 10, "MHz", 1, MUTE);
        int w = v->levels[i] - 59;
        box(v, 149, y + 9, w < 1 ? 1 : w > 100 ? 100 : w, 6, i ? CYAN : GOLD);
        snprintf(s, sizeof(s), "%d dBFS", v->levels[i] / 2 - 84);
        label(v, 260, y + 9, s, 1, TEXT);
    }
    if (advance) memset(v->peak_bins, 0, sizeof(v->peak_bins));
}

void analyser_draw(analyser_view_t *v, const analyser_controls_t *c, bool advance, const char *status) {
    if (c->menu || c->mode != SPECTRUM) {
        box(v, 0, 0, LCD_W, TOP, BAR);
        box(v, 0, TOP, LCD_W, FOOT - TOP, BG);
        static const char *const ble_titles[] = {"BLE RX", "BLE TYPES", "BLE MAKERS"};
        const char *title = c->menu ? "RADIO TOOLS" : c->mode == BROADCASTS ? ble_titles[c->page]
                          : c->mode == CHANNEL_METER ? "CHANNEL METER" : "PEAK FINDER";
        label(v, 6, 4, title, 2, TEXT);
        label(v, 278, 8, status ? status : c->menu ? "MENU" : c->frozen ? "HOLD" : "LIVE", 1,
              status || c->frozen ? GOLD : GREEN);
        if (c->menu) menu(v, c);
        else if (c->mode == BROADCASTS) broadcasts(v, c);
        else {
            if (c->mode == CHANNEL_METER) channels(v, c, advance);
            else peaks(v, c, advance);
            footer(v, "NEXT / HOLD ZOOM", c->frozen ? "RESUME" : "FREEZE", false);
        }
        return;
    }
    if (advance) {
        memmove(v->pixels[WATER + 1], v->pixels[WATER], (FOOT - WATER - 1) * sizeof(v->pixels[0]));
        for (int x = 0; x < LCD_W; x++) {
            uint8_t code = v->row[x];
            v->pixels[WATER][x] = waterfall(code);
            v->trace[x] = code;
            v->peak[x] = code >= v->peak[x] ? code : v->peak[x] - 1;
            v->row[x] = 0;
        }
        v->peak_khz = v->strongest_khz;
        v->peak_dbfs = v->strongest / 2 - 84;
        v->strongest = 0;
        v->strongest_khz = 0;
    }
    for (int y = 0; y < WATER; y++)
        for (int x = 0; x < LCD_W; x++)
            v->pixels[y][x] = y < TOP || y > BOTTOM ? BAR : BG;
    char s[48];
    snprintf(s, sizeof(s), "%u", c->mhz);
    label(v, 5, 4, s, 2, TEXT);
    label(v, 56, 11, "MHz", 1, CYAN);
    snprintf(s, sizeof(s), "%u MHz", c->span);
    label(v, 88, 8, s, 1, TEXT);
    if (v->peak_khz) {
        unsigned f = (v->peak_khz + 50) / 100;
        snprintf(s, sizeof(s), "PK %u.%u  %d dBFS", f / 10, f % 10, v->peak_dbfs);
        label(v, 141, 8, s, 1, GOLD);
    }
    label(v, 278, 8, status ? status : c->frozen ? "HOLD" : "LIVE", 1,
          status || c->frozen ? GOLD : GREEN);
    int prev = trace_y(v->trace[0]);
    for (int x = 0; x < LCD_W; x++) {
        int cur = trace_y(v->trace[x]);
        for (int y = TOP; y <= BOTTOM; y++) {
            bool grid = x % 40 == 0 || (y - TOP) % 27 == 0;
            if (grid) v->pixels[y][x] = GRID;
            else if (y > cur) v->pixels[y][x] = RGB(5, 37, 58);
        }
        int pk = trace_y(v->peak[x]);
        if (pk < cur - 1) v->pixels[pk][x] = GOLD;
        for (int y = prev < cur ? prev : cur; y <= (prev > cur ? prev : cur); y++)
            v->pixels[y][x] = CYAN;
        prev = cur;
    }
    label(v, 3, TOP + 2, "0", 1, MUTE);
    label(v, 3, TOP + 29, "-20", 1, MUTE);
    for (int j = 0; j < 5; j++) {
        snprintf(s, sizeof(s), "%u", c->mhz - c->span / 2 + j * c->span / 4);
        label(v, j == 0 ? 2 : j == 4 ? 295 : j * 80 - 11, 81, s, 1, j == 2 ? CYAN : TEXT);
    }
    footer(v, "-5 / HOLD SPAN", c->frozen ? "+5 / HOLD RESUME" : "+5 / HOLD FREEZE", false);
}

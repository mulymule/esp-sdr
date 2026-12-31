/* Shared passive input on GPIO2 / ADC1_CH1. No output driver or pull-ups. */
#include "probes.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_timer.h"

static adc_oneshot_unit_handle_t unit;
static adc_cali_handle_t cal;
static bool digital;

void probe_input_stop(void) {
    if (cal) adc_cali_delete_scheme_curve_fitting(cal);
    if (unit) adc_oneshot_del_unit(unit);
    if (digital || unit) gpio_set_direction(PROBE_PIN, GPIO_MODE_DISABLE);
    cal = NULL;
    unit = NULL;
    digital = false;
}

static bool voltage_init(void) {
    adc_oneshot_unit_init_cfg_t cfg = {.unit_id = ADC_UNIT_1};
    adc_oneshot_chan_cfg_t chan = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    if (adc_oneshot_new_unit(&cfg, &unit) != ESP_OK) return false;
    if (adc_oneshot_config_channel(unit, ADC_CHANNEL_1, &chan) != ESP_OK) return false;
    adc_cali_curve_fitting_config_t fit = {
        .unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_1, .atten = chan.atten, .bitwidth = chan.bitwidth
    };
    if (adc_cali_create_scheme_curve_fitting(&fit, &cal) != ESP_OK) cal = NULL;
    return true;
}

bool probe_input_read(probe_t *p, bool voltage, unsigned timebase) {
    if (voltage) {
        if (!unit && !voltage_init()) return false;
        int sum = 0, raw, mv = -1;
        for (int i = 0; i < 32; i++) {
            if (adc_oneshot_read(unit, ADC_CHANNEL_1, &raw) != ESP_OK) return false;
            sum += raw;
        }
        raw = (sum + 16) / 32;
        if (cal && adc_cali_raw_to_voltage(cal, raw, &mv) != ESP_OK) return false;
        probe_voltage(p, raw, mv);
    } else {
        if (!digital) {
            gpio_config_t cfg = {.pin_bit_mask = 1ULL << PROBE_PIN, .mode = GPIO_MODE_INPUT};
            if (gpio_config(&cfg) != ESP_OK) return false;
            digital = true;
        }
        unsigned dt = probe_interval(timebase);
        uint32_t start = esp_timer_get_time(), due = 0;
        for (unsigned i = 0; i < LOGIC_SAMPLES; i++) {
            uint32_t t;
            do { t = (uint32_t)esp_timer_get_time() - start; } while (t < due);
            probe_logic_sample(p, i, t, dt, gpio_get_level(PROBE_PIN));
            /* Don't fill missed time with back-to-back copies of one level. */
            due = (t - due >= dt ? t : due) + dt;
        }
    }
    return true;
}

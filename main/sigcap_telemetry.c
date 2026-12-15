#include "sigcap_telemetry.h"
#include "sigcap_board.h"
#include "sigcap_state.h"
#include "sigcap_meter.h"
#include "sigcap_wifi.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#define IDLE_RATE 4000u
#define IDLE_US (1000000u / IDLE_RATE)

typedef struct {
    sigcap_meter_t meter;
    sigcap_cal_t cal;
    uint32_t rate, drops, skipped, seq;
    uint16_t i_range, v_range;
    bool streaming, incomplete;
    int64_t end_us;
} window_t;

static atomic_bool enabled;
static esp_timer_handle_t timer;
static QueueHandle_t windows;
// Only the ADC lock owner updates the active window. The network task
// consumes copies and never touches the ADCs or blocks the stream reader.
static window_t active;
static int64_t last_idle;
static uint32_t sequence;

bool sigcap_telemetry_enabled(void)
{
    return atomic_load(&enabled);
}

static void finish_window(void)
{
    if (active.meter.count || active.skipped) {
        active.seq = ++sequence;
        active.end_us = esp_timer_get_time();
        xQueueSend(windows, &active, 0);
    }
    active.meter = (sigcap_meter_t){0};
    active.drops = active.skipped = 0;
    active.incomplete = false;
}

static void begin_window(uint32_t rate, bool streaming)
{
    active = (window_t){
        .rate = rate, .streaming = streaming, .cal = *sigcap_state_cal(),
        .i_range = sigcap_state_adc_i()->cached_range_reg,
        .v_range = sigcap_state_adc_v()->cached_range_reg,
    };
    last_idle = 0;
}

static void idle_tick(void *arg)
{
    // A foreground operation can take the ADC between conversions. Discard
    // the first result after a missed tick, even if the pause was very short.
    static uint32_t missed;
    if (!sigcap_telemetry_enabled()) return;
    if (!sigcap_state_lock(0)) {
        ++missed;
        return;
    }
    if (!active.streaming && sigcap_telemetry_enabled()) {
        int64_t now = esp_timer_get_time();
        sigcap_sample_pair_t pair;
        bool ready = ads8681w_bb_pair(sigcap_state_adc_i(), sigcap_state_adc_v(), &pair);
        if (!ready || missed || !last_idle || now - last_idle > 4 * IDLE_US ||
            active.i_range != sigcap_state_adc_i()->cached_range_reg ||
            active.v_range != sigcap_state_adc_v()->cached_range_reg ||
            memcmp(&active.cal, sigcap_state_cal(), sizeof(active.cal))) {
            if (last_idle) {
                active.skipped = missed ? missed : (uint32_t)((now - last_idle) / IDLE_US);
                active.incomplete = true;
                finish_window();
            }
            begin_window(IDLE_RATE, false);
        } else {
            sigcap_meter_add(&active.meter, &pair, 1, (int)active.cal.v_zero_code);
            if (active.meter.count == IDLE_RATE) finish_window();
        }
        missed = 0;
        last_idle = ready ? now : 0;
    }
    sigcap_state_unlock();
}

esp_err_t sigcap_telemetry_set(bool on)
{
    if (!timer || !windows) return ESP_ERR_INVALID_STATE;
    if (!sigcap_state_lock(300)) return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_OK;
    if (on != sigcap_telemetry_enabled()) {
        nvs_handle_t h;
        err = nvs_open("telemetry", NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_set_u8(h, "enabled", on);
            if (err == ESP_OK) err = nvs_commit(h);
            nvs_close(h);
        }
        if (err == ESP_OK) {
            atomic_store(&enabled, on);
            if (on) {
                begin_window(IDLE_RATE, false);
                err = esp_timer_start_periodic(timer, IDLE_US);
            } else {
                esp_timer_stop(timer);
                xQueueReset(windows);
            }
        }
    }
    sigcap_state_unlock();
    return err;
}

void sigcap_telemetry_begin(uint32_t rate)
{
    if (!sigcap_telemetry_enabled()) return;
    esp_timer_stop(timer);
    finish_window();
    begin_window(rate, true);
}

void sigcap_telemetry_feed(const sigcap_sample_pair_t *pairs, uint32_t count,
                           uint32_t drops, bool pressure)
{
    if (!sigcap_telemetry_enabled()) return;
    bool gap = drops != 0;
    while (count) {
        uint32_t n = active.rate - active.meter.count - active.skipped;
        if (n > count) n = count;
        // One chunk can straddle a boundary. Count a loss only once but
        // mark both windows suspect because the loss position is unknown.
        active.incomplete |= gap;
        active.drops += drops;
        drops = 0;
        if (pressure) active.skipped += n;
        else sigcap_meter_add(&active.meter, pairs, n, (int)active.cal.v_zero_code);
        if (active.meter.count + active.skipped == active.rate) finish_window();
        pairs += n;
        count -= n;
    }
}

void sigcap_telemetry_end(void)
{
    if (!sigcap_telemetry_enabled()) return;
    finish_window();
    begin_window(IDLE_RATE, false);
    esp_timer_start_periodic(timer, IDLE_US);
}

static sigcap_reading_t calculate(const window_t *w)
{
    const sigcap_cal_t *c = &w->cal;
    double is = ads8681w_range_span_volts(w->i_range, SIGCAP_ADC_VREF_V);
    double vs = ads8681w_range_span_volts(w->v_range, SIGCAP_ADC_VREF_V);
    return sigcap_meter_read(&w->meter, w->rate, c->i_zero_code, c->v_zero_code,
        sigcap_code_to_units(1, 0, is, c->i_v_per_a, c->i_polarity),
        sigcap_code_to_units(1, 0, vs, c->v_v_per_v, c->v_polarity));
}

static void telemetry_task(void *arg)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    int fd = -1;
    double wh = 0, covered = 0;
    for (;;) {
        window_t w;
        if (!xQueueReceive(windows, &w, pdMS_TO_TICKS(1500)) || !sigcap_telemetry_enabled()) {
            if (fd >= 0) close(fd);
            fd = -1;
            continue;
        }
        const char *mode = w.streaming ? "stream" : "idle";
        double seconds = (double)w.meter.count / w.rate;
        bool valid = w.meter.count && !w.incomplete && !w.skipped;
        sigcap_reading_t r = calculate(&w);
        double delta = r.watts * seconds / 3600;
        if (valid) {
            wh += delta;
            covered += seconds;
        }
        sigcap_wifi_status_t wifi;
        sigcap_wifi_get_status(&wifi);
        if (!wifi.connected && strcmp(wifi.mode, "ap")) continue;
        char data[640];
        int n = snprintf(data, sizeof(data),
            "{\"device\":\"SigCap\",\"id\":\"%02X%02X%02X%02X%02X%02X\",\"fw\":\"%s\","
            "\"seq\":%u,\"uptime\":%u,\"mode\":\"%s\",\"rate\":%u,\"samples\":%u,"
            "\"covered_s\":%.6f,\"wh\":%.9f,"
            "\"duration_us\":%u,\"complete\":%s,"
            "\"drops\":%u,\"skipped\":%u,\"rssi\":%d,\"calibrated\":%s,\"valid\":%s",
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], SIGCAP_FW_VERSION,
            (unsigned)w.seq, (unsigned)(w.end_us / 1000000), mode, (unsigned)w.rate, (unsigned)w.meter.count,
            covered, wh, (unsigned)(seconds * 1000000 + 0.5), valid && w.meter.count == w.rate ? "true" : "false",
            (unsigned)w.drops, (unsigned)w.skipped, wifi.rssi, w.cal.valid ? "true" : "false",
            valid ? "true" : "false");
        if (n < 0 || n >= sizeof(data)) continue;
        if (valid) {
            int extra = snprintf(data + n, sizeof(data) - n,
                ",\"vrms\":%.3f,\"irms\":%.6f,\"watts\":%.4f,\"va\":%.4f,\"pf\":%.5f,"
                "\"hz\":%.3f,\"delta_wh\":%.9f,\"i_dc\":%.6f,\"v_dc\":%.3f",
                r.vrms, r.irms, r.watts, r.va, r.pf, r.hz, delta, r.i_dc, r.v_dc);
            if (extra < 0 || extra >= sizeof(data) - n) continue;
            n += extra;
        }

        data[n++] = '}';
        if (!sigcap_telemetry_enabled()) continue;
        if (fd < 0) {
            fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (fd < 0) continue;
            int yes = 1;
            if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes)) < 0) {
                close(fd);
                fd = -1;
                continue;
            }
        }
        struct sockaddr_in dest = {.sin_family = AF_INET, .sin_port = htons(SIGCAP_TELEMETRY_PORT),
                                    .sin_addr.s_addr = INADDR_BROADCAST};
        if (sendto(fd, data, n, MSG_DONTWAIT, (struct sockaddr *)&dest, sizeof(dest)) < 0) {
            close(fd);
            fd = -1;
        }
    }
}

esp_err_t sigcap_telemetry_init(void)
{
    windows = xQueueCreate(4, sizeof(window_t));
    if (!windows) return ESP_ERR_NO_MEM;
    esp_timer_create_args_t args = {.callback = idle_tick, .name = "meter"};
    esp_err_t err = esp_timer_create(&args, &timer);
    if (err != ESP_OK) return err;
    if (xTaskCreatePinnedToCore(telemetry_task, "telemetry", 6144, NULL, 2, NULL, 0) != pdPASS) {
        vQueueDelete(windows);
        windows = NULL;
        return ESP_ERR_NO_MEM;
    }
    nvs_handle_t h;
    uint8_t on = 0;
    err = nvs_open("telemetry", NVS_READONLY, &h);
    if (err == ESP_OK) {
        err = nvs_get_u8(h, "enabled", &on);
        nvs_close(h);
    }
    // Default on only for an absent preference. Never override a saved
    // opt-out, including when the flash cannot be read.
    if (err == ESP_ERR_NVS_NOT_FOUND) on = 1;
    else if (err != ESP_OK) return err;
    if (on == 1) {
        begin_window(IDLE_RATE, false);
        atomic_store(&enabled, true);
        return esp_timer_start_periodic(timer, IDLE_US);
    }
    return ESP_OK;
}

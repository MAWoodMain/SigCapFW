#include "sigcap_ota.h"
#include "sigcap_telemetry.h"
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "ads8681w.h"
#include "sigcap_board.h"
#include "sigcap_cal.h"
#include "sigcap_capture.h"
#include "sigcap_cli.h"
#include "sigcap_platform.h"
#include "sigcap_selftest.h"
#include "sigcap_state.h"
#include "sigcap_wifi.h"

static const char *TAG = "sigcap_main";

static ads8681w_t   g_adc_current;
static ads8681w_t   g_adc_voltage;
static sigcap_cal_t g_cal;

void app_main(void)
{
    sigcap_ota_boot();

    /* Brief settle so host USB Serial/JTAG terminal catches boot banner */
    vTaskDelay(pdMS_TO_TICKS(250));

    /* Keep noisy driver INFO logs quiet so WebSerial framing stays clean */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    esp_log_level_set("phy_init", ESP_LOG_WARN);
    esp_log_level_set("pp", ESP_LOG_WARN);
    esp_log_level_set("net80211", ESP_LOG_WARN);
    esp_log_level_set("esp_netif_lwip", ESP_LOG_WARN);

    /* Initialize NVS (calibration + persistent Wi-Fi credentials) */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Never erase settings to make a trial image boot. */
        if (sigcap_ota_pending()) { esp_restart(); }
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Platform GPIOs (GPIO1 power mux, GPIO0 BOOT) and internal temperature sensor */
    ESP_ERROR_CHECK(sigcap_platform_init());

    /* Safe ADC GPIO initialization: SDO0/SDO1/RVS as inputs, CS high, SCLK/SDI low */
    const ads8681w_config_t cfg_i = {
        .name      = "current",
        .refdes    = SIGCAP_I_ADC_REF,
        .spi_host  = SPI2_HOST,
        .gpio_sclk = SIGCAP_I_ADC_SCLK,
        .gpio_sdi  = SIGCAP_I_ADC_SDI,
        .gpio_sdo0 = SIGCAP_I_ADC_SDO0,
        .gpio_sdo1 = SIGCAP_I_ADC_SDO1,
        .gpio_cs   = SIGCAP_I_ADC_CS,
        .gpio_rvs  = SIGCAP_I_ADC_RVS,
    };
    const ads8681w_config_t cfg_v = {
        .name      = "voltage",
        .refdes    = SIGCAP_V_ADC_REF,
        .spi_host  = SPI3_HOST,
        .gpio_sclk = SIGCAP_V_ADC_SCLK,
        .gpio_sdi  = SIGCAP_V_ADC_SDI,
        .gpio_sdo0 = SIGCAP_V_ADC_SDO0,
        .gpio_sdo1 = SIGCAP_V_ADC_SDO1,
        .gpio_cs   = SIGCAP_V_ADC_CS,
        .gpio_rvs  = SIGCAP_V_ADC_RVS,
    };
    ESP_ERROR_CHECK(ads8681w_init(&g_adc_current, &cfg_i));
    ESP_ERROR_CHECK(ads8681w_init(&g_adc_voltage, &cfg_v));

    /* Allow >= 100 ms for ADC power & 4.096 V internal reference startup */
    vTaskDelay(pdMS_TO_TICKS(SIGCAP_ADC_STARTUP_MS));

    /* Load persistent calibration (or nominal REV A defaults) */
    sigcap_cal_load(&g_cal);

    /* Allocate 1 MiB (262,144 sample pairs) capture buffer in PSRAM */
    ESP_ERROR_CHECK(sigcap_capture_init(262144u));

    /* Initialize shared hardware mutex & Core-1 capture runner */
    ESP_ERROR_CHECK(sigcap_state_init(&g_adc_current, &g_adc_voltage, &g_cal));

    /* Print initial platform banner */
    sigcap_platform_info_t pinfo;
    sigcap_platform_get_info(&pinfo);
    sigcap_platform_print_info(&pinfo);

    /* Configure both ADCs explicitly on every boot (SW1 / idf.py flash does not reset ADCs) */
    esp_err_t ei = ads8681w_configure_defaults(&g_adc_current);
    esp_err_t ev = ads8681w_configure_defaults(&g_adc_voltage);
    ESP_LOGI(TAG, "ADC startup config: Current(%s)=%s, Voltage(%s)=%s",
             SIGCAP_I_ADC_REF, esp_err_to_name(ei),
             SIGCAP_V_ADC_REF, esp_err_to_name(ev));

    /* Auto-connect Wi-Fi STA + mDNS + HTTP REST/Binary API if credentials saved in NVS */
    if (sigcap_ota_pending() && (ei != ESP_OK || ev != ESP_OK))
    {
        esp_restart();
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(sigcap_telemetry_init());
    sigcap_wifi_init_boot();

    printf("Type 'help' for commands, 'api status' for JSON (WebSerial), or 'selftest' for HW checks.\n");

    /* Start interactive console over Native USB Serial/JTAG */
    ESP_ERROR_CHECK(sigcap_cli_start(&g_adc_current, &g_adc_voltage, &g_cal));
}

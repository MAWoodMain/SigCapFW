#include "sigcap_platform.h"
#include "sigcap_board.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/temperature_sensor.h"
#include "esp_chip_info.h"
#include "esp_clk_tree.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "soc/clk_tree_defs.h"

static const char *TAG = "platform";
static temperature_sensor_handle_t s_temp_handle = NULL;

esp_err_t sigcap_platform_init(void)
{
    /* GPIO1: TPS2116 ST (externally pulled up to 3.3 V by R35; low = USB, high = IRM) */
    const gpio_config_t mux_cfg = {
        .pin_bit_mask = (1ULL << SIGCAP_GPIO_PWR_MUX_ST),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&mux_cfg);
    if (err != ESP_OK) {
        return err;
    }

    /* GPIO0: SW2 BOOT (no external pull-up on REV A PCB; keep ESP32-S3 internal pull-up enabled) */
    const gpio_config_t boot_cfg = {
        .pin_bit_mask = (1ULL << SIGCAP_GPIO_BOOT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&boot_cfg);
    if (err != ESP_OK) {
        return err;
    }

    temperature_sensor_config_t temp_cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&temp_cfg, &s_temp_handle) == ESP_OK) {
        if (temperature_sensor_enable(s_temp_handle) != ESP_OK) {
            temperature_sensor_uninstall(s_temp_handle);
            s_temp_handle = NULL;
        }
    } else {
        ESP_LOGW(TAG, "Internal temperature sensor unavailable");
    }

    return ESP_OK;
}

const char *sigcap_reset_reason_str(int reason)
{
    switch ((esp_reset_reason_t)reason) {
        case ESP_RST_POWERON:   return "POWERON";
        case ESP_RST_EXT:       return "EXT_PIN";
        case ESP_RST_SW:        return "SW_RESET";
        case ESP_RST_PANIC:     return "PANIC";
        case ESP_RST_INT_WDT:   return "INT_WDT";
        case ESP_RST_TASK_WDT:  return "TASK_WDT";
        case ESP_RST_WDT:       return "OTHER_WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:  return "BROWNOUT";
        case ESP_RST_SDIO:      return "SDIO";
        case ESP_RST_USB:       return "USB_RESET";
        case ESP_RST_JTAG:      return "JTAG_RESET";
        default:                return "UNKNOWN";
    }
}

esp_err_t sigcap_platform_get_info(sigcap_platform_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    esp_chip_info_t chip = {0};
    esp_chip_info(&chip);
    out->chip_model = (uint8_t)chip.model;
    out->chip_rev = chip.revision;
    out->cores = chip.cores;

    uint32_t cpu_hz = 0;
    if (esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_APPROX, &cpu_hz) == ESP_OK) {
        out->cpu_freq_mhz = cpu_hz / 1000000u;
    }

    uint32_t flash_sz = 0;
    if (esp_flash_get_size(NULL, &flash_sz) == ESP_OK) {
        out->flash_bytes = flash_sz;
    }
    uint32_t jedec = 0;
    if (esp_flash_read_id(NULL, &jedec) == ESP_OK) {
        out->flash_jedec_id = jedec;
    }

    out->psram_init = esp_psram_is_initialized();
    out->psram_bytes = out->psram_init ? esp_psram_get_size() : 0;

    out->free_internal_bytes = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    out->free_dma_bytes = heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    out->free_psram_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    out->reset_reason = (int)esp_reset_reason();
    out->pwr_mux_st = gpio_get_level(SIGCAP_GPIO_PWR_MUX_ST);
    out->boot_gpio_level = gpio_get_level(SIGCAP_GPIO_BOOT);

    if (s_temp_handle != NULL) {
        float t = 0.0f;
        if (temperature_sensor_get_celsius(s_temp_handle, &t) == ESP_OK) {
            out->temp_valid = true;
            out->temp_celsius = t;
        }
    }

    esp_read_mac(out->mac, ESP_MAC_WIFI_STA);
    return ESP_OK;
}

void sigcap_platform_print_info(const sigcap_platform_info_t *info)
{
    if (!info) return;
    printf("============================================================\n");
    printf(" %s %s  |  FW %s  |  IDF %s\n",
           SIGCAP_BOARD_NAME, SIGCAP_BOARD_REV, SIGCAP_FW_VERSION, esp_get_idf_version());
    printf("============================================================\n");
    printf(" Chip        : ESP32-S3 rev v%u.%u, %u cores @ %" PRIu32 " MHz\n",
           info->chip_rev / 100u, info->chip_rev % 100u, info->cores, info->cpu_freq_mhz);
    printf(" MAC (STA)   : %02X:%02X:%02X:%02X:%02X:%02X\n",
           info->mac[0], info->mac[1], info->mac[2], info->mac[3], info->mac[4], info->mac[5]);
    printf(" Reset       : %s (%d)\n", sigcap_reset_reason_str(info->reset_reason), info->reset_reason);
    printf(" Flash       : %" PRIu32 " bytes (%.2f MB), JEDEC=0x%06" PRIX32 " [%s]\n",
           info->flash_bytes, (double)info->flash_bytes / (1024.0 * 1024.0),
           info->flash_jedec_id,
           (info->flash_bytes == SIGCAP_EXPECTED_FLASH_BYTES) ? "OK" : "MISMATCH");
    printf(" PSRAM       : %s, %u bytes (%.2f MB) [%s]\n",
           info->psram_init ? "INITIALIZED" : "NOT INITIALIZED",
           (unsigned)info->psram_bytes, (double)info->psram_bytes / (1024.0 * 1024.0),
           (info->psram_init && info->psram_bytes == SIGCAP_EXPECTED_PSRAM_BYTES) ? "OK" : "MISMATCH");
    printf(" Heap free   : internal=%u B, DMA=%u B, PSRAM=%u B\n",
           (unsigned)info->free_internal_bytes,
           (unsigned)info->free_dma_bytes,
           (unsigned)info->free_psram_bytes);
    printf(" Power mux   : GPIO%d = %d (%s)\n",
           SIGCAP_GPIO_PWR_MUX_ST, info->pwr_mux_st,
           info->pwr_mux_st == 0 ? "USB VIN2 selected" : "IRM-05-5 VIN1 selected");
    printf(" BOOT button : GPIO%d = %d (%s)\n",
           SIGCAP_GPIO_BOOT, info->boot_gpio_level,
           info->boot_gpio_level ? "released" : "PRESSED");
    if (info->temp_valid) {
        printf(" Die temp    : %.1f C\n", info->temp_celsius);
    } else {
        printf(" Die temp    : N/A\n");
    }
    printf(" Console     : Native USB Serial/JTAG (GPIO19/20, UART0 unused)\n");
    printf("============================================================\n");
}

esp_err_t sigcap_platform_test_psram(size_t test_bytes, sigcap_psram_test_result_t *res)
{
    if (!res) return ESP_ERR_INVALID_ARG;
    memset(res, 0, sizeof(*res));

    if (!esp_psram_is_initialized()) {
        return ESP_ERR_INVALID_STATE;
    }

    size_t max_alloc = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    if (test_bytes == 0 || test_bytes > max_alloc) {
        test_bytes = (max_alloc > (1024u * 1024u)) ? (1024u * 1024u) : (max_alloc & ~0xFFFu);
    }
    test_bytes &= ~3u;
    if (test_bytes < 4096u) {
        return ESP_ERR_NO_MEM;
    }

    uint32_t *buf = (uint32_t *)heap_caps_malloc(test_bytes, MALLOC_CAP_SPIRAM);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }

    const size_t words = test_bytes / sizeof(uint32_t);
    uint32_t errors = 0;

    /* Pass 1: 0x55AA55AA */
    for (size_t i = 0; i < words; ++i) buf[i] = 0x55AA55AAu;
    for (size_t i = 0; i < words; ++i) {
        if (buf[i] != 0x55AA55AAu) errors++;
    }

    /* Pass 2: 0xAA55AA55 */
    for (size_t i = 0; i < words; ++i) buf[i] = 0xAA55AA55u;
    for (size_t i = 0; i < words; ++i) {
        if (buf[i] != 0xAA55AA55u) errors++;
    }

    /* Pass 3: Address-dependent hash + throughput measurement */
    int64_t t0 = esp_timer_get_time();
    for (size_t i = 0; i < words; ++i) {
        buf[i] = ((uint32_t)i * 2654435761u) ^ 0xA5C35A3Cu;
    }
    int64_t t1 = esp_timer_get_time();
    uint32_t acc = 0;
    for (size_t i = 0; i < words; ++i) {
        uint32_t expected = ((uint32_t)i * 2654435761u) ^ 0xA5C35A3Cu;
        uint32_t got = buf[i];
        acc ^= got;
        if (got != expected) errors++;
    }
    int64_t t2 = esp_timer_get_time();
    (void)acc;

    /* Pass 4: Walking-1 / walking-0 on first 4096 words */
    size_t walk_n = words < 4096u ? words : 4096u;
    for (uint32_t bit = 0; bit < 32u; ++bit) {
        uint32_t pat = 1u << bit;
        for (size_t i = 0; i < walk_n; ++i) buf[i] = pat;
        for (size_t i = 0; i < walk_n; ++i) {
            if (buf[i] != pat) errors++;
        }
    }

    heap_caps_free(buf);

    double write_s = (double)(t1 - t0) / 1e6;
    double read_s = (double)(t2 - t1) / 1e6;
    res->tested_bytes = test_bytes;
    res->error_count = errors;
    res->passed = (errors == 0);
    res->write_mb_s = (write_s > 0.0) ? (float)((double)test_bytes / (1024.0 * 1024.0) / write_s) : 0.0f;
    res->read_mb_s  = (read_s > 0.0)  ? (float)((double)test_bytes / (1024.0 * 1024.0) / read_s)  : 0.0f;
    return ESP_OK;
}

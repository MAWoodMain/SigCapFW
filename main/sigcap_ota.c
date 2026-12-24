/**
 * @file sigcap_ota.c
 * @brief Authenticated, two-slot application maintenance for SigCap REV A.
 * @date 2026-12-24
 * @version 1.0
 */
#include "sigcap_ota.h"

#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "sigcap_board.h"
#include "sigcap_state.h"
#include "sigcap_version.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define KEY_BYTES     32
#define TRIAL_SECONDS 150
#define CHALLENGE_US  (60LL * 1000000)
#define TRANSFER_US   (120LL * 1000000)

static atomic_bool pending;
static esp_timer_handle_t deadline;
/* Only the single HTTP server task issues or consumes challenges. */
static char challenge[33];
static int64_t expires;

static void expire_trial(void *unused)
{
    (void)unused;
    if (atomic_load(&pending))
    {
        /* The rollback-enabled bootloader abandons PENDING_VERIFY on reset. */
        esp_restart();
    }
}

bool sigcap_ota_pending(void)
{
    return atomic_load(&pending);
}

void sigcap_ota_boot(void)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY)
    {
        atomic_store(&pending, true);
        const esp_timer_create_args_t timer = {.callback = expire_trial, .name = "ota_trial"};
        ESP_ERROR_CHECK(esp_timer_create(&timer, &deadline));
        ESP_ERROR_CHECK(esp_timer_start_once(deadline, TRIAL_SECONDS * 1000000ULL));
    }
}

static void hex_bytes(const uint8_t *bytes, size_t size, char *out)
{
    const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < size; ++i)
    {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15u];
    }
    out[2 * size] = 0;
}

static bool valid_hex(const char *text, size_t size)
{
    return strlen(text) == size && strspn(text, "0123456789abcdef") == size;
}

int sigcap_ota_console(const char *action)
{
    const bool pair = strcmp(action, "pair") == 0;
    wifi_ap_record_t ap;
    /* Require an active radio for ESP32-S3 hardware RNG entropy. */
    if ((!pair && strcmp(action, "disable") != 0) || (pair && esp_wifi_sta_get_ap_info(&ap) != ESP_OK) || !sigcap_state_lock(300))
    {
        printf("OTA requires idle acquisition and pairing requires a Wi-Fi station connection.\n");
        return 1;
    }
    uint8_t key[KEY_BYTES] = {0};
    nvs_handle_t handle;
    esp_err_t err = nvs_open("sigcap_ota", NVS_READWRITE, &handle);
    if (err == ESP_OK)
    {
        if (pair)
        {
            esp_fill_random(key, sizeof(key));
            err = nvs_set_blob(handle, "key", key, sizeof(key));
        }
        else
        {
            err = nvs_erase_key(handle, "key");
            if (err == ESP_ERR_NVS_NOT_FOUND)
            {
                err = ESP_OK;
            }
        }
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err == ESP_OK && pair)
    {
        char secret[65];
        hex_bytes(key, sizeof(key), secret);
        printf("OTA pairing key: %s\n", secret);
        mbedtls_platform_zeroize(secret, sizeof(secret));
    }
    else
    {
        printf("OTA credential: %s\n", esp_err_to_name(err));
    }
    mbedtls_platform_zeroize(key, sizeof(key));
    sigcap_state_unlock();
    return err == ESP_OK ? 0 : 1;
}

static bool sign_message(const char *message, char *out)
{
    uint8_t key[KEY_BYTES] = {0};
    size_t size = sizeof(key);
    nvs_handle_t handle;
    if (nvs_open("sigcap_ota", NVS_READONLY, &handle) != ESP_OK)
    {
        return false;
    }
    esp_err_t err = nvs_get_blob(handle, "key", key, &size);
    nvs_close(handle);
    uint8_t digest[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    bool ok = err == ESP_OK && size == sizeof(key) && md &&
              mbedtls_md_hmac(md, key, size, (const unsigned char *)message, strlen(message), digest) == 0;
    mbedtls_platform_zeroize(key, sizeof(key));
    if (ok)
    {
        hex_bytes(digest, sizeof(digest), out);
    }
    return ok;
}

static esp_err_t reject(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_sendstr(req, message);
    /* Never interpret a rejected upload body as another HTTP request. */
    return ESP_FAIL;
}

static bool header(httpd_req_t *req, const char *name, char *out, size_t len)
{
    return httpd_req_get_hdr_value_str(req, name, out, len + 1) == ESP_OK && valid_hex(out, len);
}

esp_err_t sigcap_ota_status(httpd_req_t *req)
{
    char client[33];
    if (!header(req, "X-SigCap-Client", client, 32))
    {
        return reject(req, "400 Bad Request", "Invalid client nonce");
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running || !esp_ota_get_next_update_partition(NULL))
    {
        return reject(req, "409 Conflict", "USB migration required");
    }
    uint8_t mac[6];
    uint8_t random[16];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        return ESP_FAIL;
    }
    esp_fill_random(random, sizeof(random));
    hex_bytes(random, sizeof(random), challenge);
    expires = esp_timer_get_time() + CHALLENGE_US;
    char address[13];
    char image[65];
    hex_bytes(mac, sizeof(mac), address);
    hex_bytes(esp_app_get_description()->app_elf_sha256, 32, image);
    char body[320];
    int n = snprintf(body, sizeof(body),
                     "{\"mac\":\"%s\",\"version\":\"%s\",\"image\":\"%s\",\"slot\":\"%s\",\"pending\":%s,\"challenge\":\"%s\"}",
                     address, SIGCAP_FW_VERSION, image, running->label, sigcap_ota_pending() ? "true" : "false", challenge);
    if (n < 0 || n >= (int)sizeof(body))
    {
        return ESP_FAIL;
    }
    char message[384];
    char proof[65];
    snprintf(message, sizeof(message), "status:%s:%s", client, body);
    if (!sign_message(message, proof))
    {
        return reject(req, "403 Forbidden", "Pair over USB first");
    }
    httpd_resp_set_hdr(req, "X-SigCap-Proof", proof);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

static bool authorized(httpd_req_t *req, const char *action, const char *digest)
{
    char auth[65];
    char proof[65];
    char message[160];
    if (!challenge[0] || esp_timer_get_time() >= expires || !header(req, "X-SigCap-Auth", auth, 64))
    {
        return false;
    }
    snprintf(message, sizeof(message), "%s:%s:%zu:%s", action, challenge, (size_t)req->content_len, digest);
    if (!sign_message(message, proof) || mbedtls_ct_memcmp(auth, proof, 64) != 0)
    {
        return false;
    }
    challenge[0] = 0;
    return true;
}

esp_err_t sigcap_ota_confirm(httpd_req_t *req)
{
    char image[65];
    hex_bytes(esp_app_get_description()->app_elf_sha256, 32, image);
    if (!sigcap_ota_pending() || req->content_len || !authorized(req, "confirm", image))
    {
        return reject(req, "403 Forbidden", "Invalid trial confirmation");
    }
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK)
    {
        return reject(req, "500 Internal Server Error", "Cannot commit trial");
    }
    atomic_store(&pending, false);
    esp_timer_stop(deadline);
    return httpd_resp_sendstr(req, "confirmed");
}

static bool receive_image(httpd_req_t *req, esp_ota_handle_t handle, const char *expected)
{
    const int64_t until = esp_timer_get_time() + TRANSFER_US;
    size_t remaining = req->content_len;
    uint8_t data[2048];
    uint8_t digest[32];
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool ok = mbedtls_sha256_starts(&hash, 0) == 0;
    while (ok && remaining && esp_timer_get_time() < until)
    {
        const size_t want = remaining > sizeof(data) ? sizeof(data) : remaining;
        int n = httpd_req_recv(req, (char *)data, want);
        if (n <= 0)
        {
            break;
        }
        ok = mbedtls_sha256_update(&hash, data, n) == 0 && esp_ota_write(handle, data, n) == ESP_OK;
        remaining -= n;
    }
    ok = ok && !remaining && mbedtls_sha256_finish(&hash, digest) == 0;
    mbedtls_sha256_free(&hash);
    if (!ok)
    {
        return false;
    }
    char actual[65];
    hex_bytes(digest, sizeof(digest), actual);
    return strcmp(actual, expected) == 0;
}

static bool stage(httpd_req_t *req, const esp_partition_t *target, const char *digest)
{
    esp_ota_handle_t handle;
    if (esp_ota_begin(target, req->content_len, &handle) != ESP_OK)
    {
        return false;
    }
    if (!receive_image(req, handle, digest))
    {
        esp_ota_abort(handle);
        return false;
    }
    if (esp_ota_end(handle) != ESP_OK)
    {
        return false;
    }
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(target, &desc) != ESP_OK ||
        strncmp(desc.project_name, "sigcap", sizeof(desc.project_name)) != 0 || !memchr(desc.version, 0, sizeof(desc.version)) ||
        !sigcap_version_newer(desc.version, SIGCAP_FW_VERSION))
    {
        return false;
    }
    return esp_ota_set_boot_partition(target) == ESP_OK;
}

esp_err_t sigcap_ota_upload(httpd_req_t *req)
{
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!target || target == esp_ota_get_running_partition() || sigcap_ota_pending())
    {
        return reject(req, "409 Conflict", "No inactive update slot");
    }
    if (req->content_len < 288 || req->content_len > target->size)
    {
        return reject(req, "413 Payload Too Large", "Invalid application length");
    }
    if (!sigcap_state_lock(300))
    {
        return reject(req, "409 Conflict", "Acquisition busy");
    }
    char digest[65];
    if (!header(req, "X-SigCap-SHA256", digest, 64) || !authorized(req, "upload", digest))
    {
        sigcap_state_unlock();
        return reject(req, "403 Forbidden", "Unauthorised update");
    }
    if (!stage(req, target, digest))
    {
        sigcap_state_unlock();
        return reject(req, "400 Bad Request", "Application transfer or validation failed");
    }
    /* Keep the ADC mutex held until reset to prevent a new capture between commit and restart. */
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_sendstr(req, "restarting");
    vTaskDelay(pdMS_TO_TICKS(250));
    esp_restart();
    return ESP_FAIL;
}

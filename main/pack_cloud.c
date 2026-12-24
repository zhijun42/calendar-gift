#include "pack_cloud.h"

#include <stdlib.h>
#include <string.h>
#ifdef CALENDAR_MAC_DNS_TEST
#include "mac_dns.h"
#include "lwip/netdb.h"
#elif defined(CALENDAR_MAC_IPV6_TEST)
#include "mac_ipv6.h"
#else
#include "mac_config.h"
#endif
extern const char mac_ca[] asm("_binary_mac_ca_pem_start");
extern const char pull_cert[] asm("_binary_pull_client_pem_start");
extern const char pull_key[] asm("_binary_pull_client_key_pem_start");
static const char *tag = "pack_mac";
static const char *state_name = "packmac";
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "pack_sd.h"
#include "pack_sync.h"

extern const uint8_t publisher[] asm("_binary_publisher_pem_start");
extern const uint8_t publisher_end[] asm("_binary_publisher_pem_end");

typedef struct {
    char magic[4];
    uint32_t version;
    uint8_t target[16];
    uint32_t count;
    pack_entry_t rows[];
} manifest_t;

typedef struct {
    char magic[4];
    uint32_t version;
    uint8_t digest[32];
    uint32_t local, downloaded, bytes;
} receipt_t;

_Static_assert(sizeof(manifest_t) == 28 && sizeof(receipt_t) == 52, "Cloud v1 wire format");
static TaskHandle_t worker;
static nvs_handle_t state;
static receipt_t last;
static bool online;
static esp_http_client_handle_t connection;

static void disconnect(void)
{
    if (connection) {
        esp_http_client_cleanup(connection);
        connection = NULL;
    }
}

static int open_request(const char *url, const receipt_t *receipt, unsigned offset)
{
    esp_http_client_config_t config = {
        .url = url,
#ifdef CALENDAR_MAC_IPV6_TEST
        .addr_type = HTTP_ADDR_TYPE_INET6, .timeout_ms = 12000,
#else
        .timeout_ms = 5000,
#endif
        .cert_pem = mac_ca, .common_name = "calendar-publisher.local",
        .client_cert_pem = pull_cert, .client_key_pem = pull_key,
        .disable_auto_redirect = true, .user_agent = "CalendarGiftLCD7/1.0",
        .method = receipt ? HTTP_METHOD_PUT : HTTP_METHOD_GET, .buffer_size = 4096,
    };
    // The cloud task alone owns this connection. A second TLS handshake can be very slow on the device.
    if (!connection) {
        connection = esp_http_client_init(&config);
        if (!connection) {
            return -1;
        }
    } else if (esp_http_client_set_url(connection, url) != ESP_OK ||
               esp_http_client_set_method(connection, config.method) != ESP_OK) {
        return -1;
    }
    esp_http_client_handle_t client = connection;
    esp_err_t err = ESP_OK;
    if (offset) {
        char range[32];
        snprintf(range, sizeof(range), "bytes=%u-", offset);
        err = esp_http_client_set_header(client, "Range", range);
    } else {
        esp_http_client_delete_header(client, "Range");
    }
    if (err == ESP_OK && receipt) {
        err = esp_http_client_set_header(client, "Content-Type", "application/octet-stream");
    }
    if (err == ESP_OK) {
        err = esp_http_client_open(client, receipt ? sizeof(*receipt) : 0);
    }
    if (err != ESP_OK) {
        int tls = 0, flags = 0;
        esp_http_client_get_and_clear_last_tls_error(client, &tls, &flags);
        ESP_LOGW(tag, "HTTPS open failed %s errno=%d tls=%d flags=%d",
                 esp_err_to_name(err), esp_http_client_get_errno(client), tls, flags);
        return -1;
    }
    if (receipt && esp_http_client_write(client, (const char *)receipt, sizeof(*receipt)) != sizeof(*receipt)) {
        return -1;
    }
    int64_t length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI(tag, "HTTPS status=%d length=%lld", status, (long long)length);
    return length < 0 ? -1 : status;
}

static bool request(const char *url, const receipt_t *receipt, unsigned offset)
{
    int expected = receipt ? 201 : (offset ? 206 : 200);
    for (unsigned attempt = 0; attempt < 4; attempt++) {
        if (attempt) {
            ESP_LOGW(tag, "Retry %u offset=%u", attempt, offset);
            vTaskDelay(pdMS_TO_TICKS(1000 * attempt));
        }
        int status = open_request(url, receipt, offset);
        if (status == expected) {
            return true;
        }
        disconnect();
        if (status > 0 && status < 500 && status != 408 && status != 429) {
            break;
        }
    }
    return false;
}

static bool read_exact(esp_http_client_handle_t client, void *out, size_t bytes)
{
    size_t pos = 0;
    while (pos < bytes) {
        int n = esp_http_client_read(client, (char *)out + pos, bytes - pos);
        if (n <= 0) {
            return false;
        }
        pos += n;
    }
    return true;
}

static manifest_t *read_manifest(esp_http_client_handle_t client, uint8_t digest[32])
{
    manifest_t head;
    if (!read_exact(client, &head, sizeof(head)) || memcmp(head.magic, "LCP1", 4) ||
        memcmp(head.target, cloud_target, 16) || head.version < last.version || !head.version ||
        !head.count || head.count > pack_index_limit) {
        return NULL;
    }
    size_t size = sizeof(head) + head.count * sizeof(pack_entry_t);
    uint8_t *raw = heap_caps_malloc(size + 73, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw) {
        return NULL;
    }
    memcpy(raw, &head, sizeof(head));
    // P-256 signatures from the paired Mac use short-form DER lengths.
    bool ok = read_exact(client, raw + sizeof(head), size - sizeof(head) + 2) && raw[size] == 0x30;
    size_t sig_size = ok ? raw[size + 1] + 2 : 0;
    uint8_t extra;
    ok = ok && sig_size <= 72 && read_exact(client, raw + size + 2, sig_size - 2) &&
         esp_http_client_read(client, (char *)&extra, 1) == 0 && esp_http_client_is_complete_data_received(client);
    mbedtls_x509_crt cert;
    mbedtls_x509_crt_init(&cert);
    uint8_t hash[32];
    ok = ok && mbedtls_x509_crt_parse(&cert, publisher, publisher_end - publisher) == 0 &&
         mbedtls_sha256(raw, size, hash, 0) == 0 &&
         mbedtls_pk_verify(&cert.pk, MBEDTLS_MD_SHA256, hash, sizeof(hash), raw + size, sig_size) == 0 &&
         mbedtls_sha256(raw, size + sig_size, digest, 0) == 0;
    mbedtls_x509_crt_free(&cert);
    if (!ok || (head.version == last.version && memcmp(last.digest, digest, 32))) {
        free(raw);
        return NULL;
    }
    return (manifest_t *)raw;
}

typedef struct {
    const char *url;
    unsigned received, total, resumes;
    bool started;
    int64_t deadline;
} transfer_t;

static bool open_blob(transfer_t *file)
{
    if (!request(file->url, NULL, file->received)) {
        return false;
    }
    return esp_http_client_get_content_length(connection) == file->total - file->received ||
           esp_http_client_is_chunked_response(connection);
}

static int receive_chunk(void *context, void *data, size_t bytes)
{
    transfer_t *file = context;
    if (!file->started) {
        ESP_LOGI(tag, "Starting download at %u/%u", file->received, file->total);
        if (!open_blob(file)) {
            return -1;
        }
        file->started = true;
    }
    while (esp_timer_get_time() < file->deadline) {
        int n = esp_http_client_read(connection, data, bytes);
        if (n > 0) {
            unsigned previous = file->received;
            file->received += n;
            if ((previous >> 16) != (file->received >> 16) || file->received == file->total) {
                ESP_LOGI(tag, "Received %u/%u", file->received, file->total);
            }
            return n;
        }
        disconnect();
        ESP_LOGW(tag, "Interrupted at %u/%u", file->received, file->total);
        if (++file->resumes > 4 || !open_blob(file)) {
            return -1;
        }
    }
    return -1;
}

#ifdef CALENDAR_MAC_IPV6_TEST
static bool verify_stream(transfer_t *file, const pack_entry_t *entry)
{
    uint8_t digest[32];
    uint8_t *buffer = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = buffer && mbedtls_sha256_starts(&sha, 0) == 0;
    while (ok && file->received < file->total) {
        unsigned left = file->total - file->received;
        int n = receive_chunk(file, buffer, left < 8192 ? left : 8192);
        ok = n > 0 && mbedtls_sha256_update(&sha, buffer, n) == 0;
    }
    ok = ok && esp_http_client_is_complete_data_received(connection) &&
         mbedtls_sha256_finish(&sha, digest) == 0 && !memcmp(digest, entry->digest, 32);
    mbedtls_sha256_free(&sha);
    free(buffer);
    return ok;
}
#endif

static bool download(const pack_entry_t *entry)
{
    char url[sizeof(CLOUD_ORIGIN "/v1/blobs/") + 64] = CLOUD_ORIGIN "/v1/blobs/";
    size_t prefix = strlen(url);
    for (int i = 0; i < 32; i++) {
        snprintf(url + prefix + 2 * i, 3, "%02x", entry->digest[i]);
    }
    transfer_t file = {
        .url = url, .total = entry->bytes, .deadline = esp_timer_get_time() + 600000000,
    };
#ifdef CALENDAR_MAC_IPV6_TEST
    bool ok = verify_stream(&file, entry);
#else
    // A local transfer must never silently inherit a partial download from another origin.
    bool ok = pack_sd_upload(entry, receive_chunk, &file);
#endif
    if (!ok || !esp_http_client_is_complete_data_received(connection)) {
        disconnect();
    }
    return ok;
}

static bool apply(manifest_t *manifest, receipt_t *receipt)
{
    const pack_index_t *local = pack_sd_index();
    unsigned added = 0;
    for (unsigned i = 0; i < manifest->count; ++i) {
        pack_entry_t *incoming = &manifest->rows[i];
        if (!incoming->pack.revision || incoming->bytes <= 1024 || incoming->bytes > pack_size_limit) {
            return false;
        }
        const pack_entry_t *found = NULL;
        for (unsigned j = local->count; j; --j) {
            const pack_entry_t *row = &local->rows[j - 1];
            if (!memcmp(incoming->pack.id, row->pack.id, 16)) {
                found = row;
                break;
            }
        }
        if (found && found->pack.revision >= incoming->pack.revision) {
            if (found->pack.revision == incoming->pack.revision && memcmp(found, incoming, sizeof(*found))) {
                return false;
            }
            continue;
        }
        manifest->rows[added++] = *incoming;
    }
    receipt->local = local->generation;
    if (!added) {
        return true;
    }
    pack_index_t *next = pack_index_merge(local, manifest->rows, added);
    if (!next) {
        return false;
    }
    for (unsigned i = 0; i < added; i++) {
        const pack_entry_t *entry = &manifest->rows[i];
        bool staged = false;
        if (!pack_sd_probe(entry, &staged) || (!staged && !download(entry))) {
            ESP_LOGW(tag, "Item %u failed, keeping previous catalog", i + 1);
            free(next);
            return false;
        }
        if (!staged) {
            receipt->bytes += entry->bytes;
            receipt->downloaded++;
        }
        ESP_LOGI(tag, "Verified item %u/%u bytes=%u staged=%d", i + 1, added, (unsigned)entry->bytes, staged);
    }
    if (!pack_sync_activate(next)) {
        free(next);
        return false;
    }
    receipt->local = next->generation;
    return true;
}

static bool acknowledge(void)
{
    if (!request(CLOUD_ORIGIN "/v1/receipt", &last, 0)) {
        return false;
    }
    ESP_LOGI(tag, "Acknowledged release=%u local=%u downloaded=%u bytes=%u", (unsigned)last.version,
             (unsigned)last.local, (unsigned)last.downloaded, (unsigned)last.bytes);
    return true;
}

#ifdef CALENDAR_MAC_DNS_TEST
static bool resolve_mac(void)
{
    struct addrinfo hints = {.ai_family = AF_INET6, .ai_socktype = SOCK_STREAM};
    struct addrinfo *answer = NULL;
    int code = getaddrinfo(CALENDAR_MAC_HOST, NULL, &hints, &answer);
    if (code || !answer) {
        ESP_LOGW(tag, "No AAAA address, resolver code=%d", code);
        return false;
    }
    // Correlate DNS changes with the server log without printing the public address.
    const struct sockaddr_in6 *addr = (const struct sockaddr_in6 *)answer->ai_addr;
    uint8_t digest[32];
    bool ok = mbedtls_sha256((const uint8_t *)&addr->sin6_addr, 16, digest, 0) == 0;
    if (ok) {
        ESP_LOGI(tag, "AAAA fingerprint=%02x%02x%02x%02x", digest[0], digest[1], digest[2], digest[3]);
    }
    freeaddrinfo(answer);
    return ok;
}
#endif

static bool synchronize(void)
{
#ifdef CALENDAR_MAC_DNS_TEST
    if (!resolve_mac()) {
        return false;
    }
#endif
    if (!request(CLOUD_ORIGIN "/v1/catalog", NULL, 0)) {
        return false;
    }
    receipt_t receipt = {.magic = "ACK1"};
    manifest_t *manifest = read_manifest(connection, receipt.digest);
    if (!manifest) {
        ESP_LOGE(tag, "Invalid, stale or unsigned manifest");
        return false;
    }
    receipt.version = manifest->version;
#ifdef CALENDAR_MAC_IPV6_TEST
    // Only replay the currently installed signed release. Never update the index or the installation receipt.
    const pack_entry_t *entry = manifest->rows;
    bool verified = manifest->count == 1 && receipt.version == last.version &&
                    entry->bytes > 1024 && entry->bytes <= pack_size_limit && download(entry);
    if (verified) {
        ESP_LOGI(tag, "Verified IPv6 SHA-256 bytes=%u", (unsigned)entry->bytes);
        memcpy(receipt.magic, "VFY1", 4);
        receipt.local = last.local;
        receipt.downloaded = 1;
        receipt.bytes = entry->bytes;
        verified = request(CLOUD_ORIGIN "/v1/receipt", &receipt, 0);
    }
    free(manifest);
    return verified;
#endif
    if (!pack_sync_acquire()) {
        free(manifest);
        return false;
    }
    bool ok = apply(manifest, &receipt);
    pack_sync_release();
    free(manifest);
    if (!ok) {
        return false;
    }
    if (last.version != receipt.version || last.local != receipt.local) {
        if (nvs_set_blob(state, "receipt", &receipt, sizeof(receipt)) != ESP_OK || nvs_commit(state) != ESP_OK) {
            return false;
        }
        last = receipt;
    }
    // Each one-shot Mac server needs its own confirmation even if the release is unchanged.
    return acknowledge();
}

static void poll_cloud(void *arg)
{
    TickType_t delay = portMAX_DELAY;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, delay);
        ESP_LOGI(tag, "Checking signed catalog");
        wifi_ps_type_t power;
        bool restore = esp_wifi_get_ps(&power) == ESP_OK && power != WIFI_PS_NONE &&
                       esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
        bool ok = synchronize();
        disconnect();
        if (restore) {
            esp_wifi_set_ps(power);
        }
        ESP_LOGI(tag, "Check %s generation=%u", ok ? "complete" : "failed", (unsigned)last.version);
    }
}

esp_err_t pack_cloud_start(void)
{
    esp_err_t err = nvs_open(state_name, NVS_READWRITE, &state);
    if (err != ESP_OK) {
        return err;
    }
    size_t size = sizeof(last);
    err = nvs_get_blob(state, "receipt", &last, &size);
    if (err != ESP_ERR_NVS_NOT_FOUND && (err != ESP_OK || size != sizeof(last) || memcmp(last.magic, "ACK1", 4))) {
        return ESP_ERR_INVALID_STATE;
    }
    return xTaskCreatePinnedToCore(poll_cloud, "cloud_pull", 16384, NULL, 2, &worker, 1) == pdPASS
               ? ESP_OK : ESP_ERR_NO_MEM;
}

void pack_cloud_check(void)
{
    if (worker) {
        xTaskNotifyGive(worker);
    }
}

void pack_cloud_online(bool connected)
{
    if (connected && !online) {
        pack_cloud_check();
    }
    online = connected;
}

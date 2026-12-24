#include "pack_sync.h"

#include <stdlib.h>
#include <string.h>
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "mbedtls/sha256.h"
#include "pack_sd.h"

extern const uint8_t cert[] asm("_binary_device_pem_start");
extern const uint8_t cert_end[] asm("_binary_device_pem_end");
extern const uint8_t key[] asm("_binary_device_key_pem_start");
extern const uint8_t key_end[] asm("_binary_device_key_pem_end");
extern const uint8_t ca[] asm("_binary_pack_ca_pem_start");
extern const uint8_t ca_end[] asm("_binary_pack_ca_pem_end");

static const char *tag = "pack_sync";
static QueueHandle_t requests, results;
static SemaphoreHandle_t gate;
static pack_index_t *pending;
static uint8_t plan_digest[32];
static uint8_t needed[pack_batch_limit];
static unsigned changes;

bool pack_sync_acquire(void)
{
    return gate && xSemaphoreTake(gate, 0) == pdTRUE;
}

void pack_sync_release(void)
{
    xSemaphoreGive(gate);
}

bool pack_sync_activate(pack_index_t *next)
{
    // Only one publisher can wait for the display task, which owns both active tables.
    bool ok = false;
    if (xQueueSend(requests, &next, 0) == pdTRUE) {
        xQueueReceive(results, &ok, portMAX_DELAY);
    }
    return ok;
}

static esp_err_t reject(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, message);
    return ESP_FAIL;
}

static bool receive_all(httpd_req_t *req, void *buffer)
{
    size_t at = 0;
    while (at < req->content_len) {
        int n = httpd_req_recv(req, (char *)buffer + at, req->content_len - at);
        if (n <= 0) {
            return false;
        }
        at += n;
    }
    return true;
}

static esp_err_t inventory(httpd_req_t *req)
{
    const pack_index_t *index = pack_sd_index();
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)index, sizeof(*index) + index->count * sizeof(pack_entry_t));
}

static esp_err_t plan(httpd_req_t *req)
{
    const pack_index_t *active = pack_sd_index();
    if (req->content_len <= sizeof(uint32_t) ||
        req->content_len > sizeof(uint32_t) + pack_batch_limit * sizeof(pack_entry_t) ||
        (req->content_len - sizeof(uint32_t)) % sizeof(pack_entry_t)) {
        return reject(req, "400 Bad Request", "Invalid change list");
    }
    uint32_t *body = malloc(req->content_len);
    if (!body || !receive_all(req, body)) {
        free(body);
        return reject(req, "400 Bad Request", "Incomplete change list");
    }
    unsigned count = (req->content_len - sizeof(uint32_t)) / sizeof(pack_entry_t);
    pack_entry_t *delta = (pack_entry_t *)(body + 1);
    bool valid = *body == active->generation;
    for (unsigned i = 0; valid && i < count; i++) {
        valid = delta[i].pack.revision && delta[i].bytes > 1024 && delta[i].bytes <= pack_size_limit;
    }
    pack_index_t *next = valid ? pack_index_merge(active, delta, count) : NULL;
    if (!next) {
        free(body);
        return reject(req, "409 Conflict", "Stale generation, revision or duplicate identity");
    }
    free(pending);
    pending = NULL;
    bool ok = mbedtls_sha256((const uint8_t *)body, req->content_len, plan_digest, 0) == 0;
    free(body);
    for (unsigned i = 0; ok && i < count; i++) {
        bool ready = false;
        ok = pack_sd_probe(&next->rows[active->count + i], &ready);
        needed[i] = !ready;
    }
    if (!ok) {
        free(next);
        return reject(req, "409 Conflict", "Existing file cannot be verified");
    }
    changes = count;
    pending = next;
    httpd_resp_set_type(req, "application/octet-stream");
    return httpd_resp_send(req, (const char *)needed, changes);
}

typedef struct {
    httpd_req_t *req;
    int64_t deadline;
} body_reader_t;

static int receive_chunk(void *context, void *data, size_t bytes)
{
    body_reader_t *reader = context;
    if (esp_timer_get_time() > reader->deadline) {
        return -1;
    }
    return httpd_req_recv(reader->req, data, bytes);
}

static esp_err_t upload(httpd_req_t *req)
{
    char number[5];
    char *end;
    if (!pending || httpd_req_get_hdr_value_str(req, "X-Pack-Index", number, sizeof(number)) != ESP_OK) {
        return reject(req, "400 Bad Request", "Plan the upload first");
    }
    unsigned i = strtoul(number, &end, 10);
    if (end == number || *end || i >= changes || !needed[i]) {
        return reject(req, "409 Conflict", "No such pending item");
    }
    const pack_entry_t *entry = &pending->rows[pending->count - changes + i];
    if (req->content_len != entry->bytes) {
        return reject(req, "400 Bad Request", "Size mismatch");
    }
    int64_t start = esp_timer_get_time();
    body_reader_t reader = {.req = req, .deadline = start + 180000000};
    if (!pack_sd_upload(entry, receive_chunk, &reader)) {
        return reject(req, "422 Unprocessable Content", "Transfer, SD write or validation failed");
    }
    needed[i] = 0;
    ESP_LOGI(tag, "verified item=%u bytes=%u elapsed_ms=%u", i, (unsigned)entry->bytes,
             (unsigned)((esp_timer_get_time() - start) / 1000));
    return httpd_resp_sendstr(req, "verified");
}

static esp_err_t commit(httpd_req_t *req)
{
    uint8_t digest[32];
    if (!pending || req->content_len != sizeof(digest) || !receive_all(req, digest) ||
        memcmp(digest, plan_digest, sizeof(digest)) || memchr(needed, 1, changes)) {
        return reject(req, "409 Conflict", "Incomplete or stale transaction");
    }
    if (!pack_sync_activate(pending)) {
        return reject(req, "503 Service Unavailable", "Could not activate the new catalog");
    }
    pending = NULL;
    return httpd_resp_sendstr(req, "active");
}

static esp_err_t serve(httpd_req_t *req)
{
    if (!pack_sync_acquire()) {
        return reject(req, "503 Service Unavailable", "Calendar is syncing, retry shortly");
    }
    const httpd_uri_t *route = req->user_ctx;
    esp_err_t status = route->handler(req);
    pack_sync_release();
    return status;
}

void pack_sync_poll(bool busy, void (*drain)(void))
{
    pack_index_t *next;
    if (requests && xQueueReceive(requests, &next, 0) == pdTRUE) {
        bool ok = false;
        if (!busy) {
            drain();
            ok = pack_sd_activate(next);
        }
        xQueueSend(results, &ok, portMAX_DELAY);
    }
}

esp_err_t pack_sync_start(void)
{
    requests = xQueueCreate(1, sizeof(pack_index_t *));
    results = xQueueCreate(1, sizeof(bool));
    gate = xSemaphoreCreateMutex();
    if (!requests || !results || !gate) {
        return ESP_ERR_NO_MEM;
    }
#ifdef CALENDAR_MAC_IPV6_TEST
    // A download test must not expose the LAN upload services on global IPv6.
    ESP_LOGI(tag, "IPv6 download test, LAN servers disabled");
    return ESP_OK;
#endif
    httpd_ssl_config_t config = HTTPD_SSL_CONFIG_DEFAULT();
    config.servercert = cert;
    config.servercert_len = cert_end - cert;
    config.prvtkey_pem = key;
    config.prvtkey_len = key_end - key;
    config.cacert_pem = ca;
    config.cacert_len = ca_end - ca;
    config.port_secure = 8443;
    config.httpd.core_id = 1;
    config.httpd.task_priority = 2;
    config.httpd.stack_size = 16384;
    config.httpd.max_open_sockets = 2;
    config.httpd.recv_wait_timeout = 10;
    if (!config.cacert_len || !config.servercert_len || !config.prvtkey_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    httpd_handle_t server;
    esp_err_t err = httpd_ssl_start(&server, &config);
    if (err != ESP_OK) {
        return err;
    }
    static const httpd_uri_t routes[] = {
        {.uri = "/v1/packs", .method = HTTP_GET, .handler = inventory},
        {.uri = "/v1/packs/plan", .method = HTTP_POST, .handler = plan},
        {.uri = "/v1/packs/file", .method = HTTP_PUT, .handler = upload},
        {.uri = "/v1/packs/commit", .method = HTTP_POST, .handler = commit},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_uri_t guarded = routes[i];
        guarded.handler = serve;
        guarded.user_ctx = (void *)&routes[i];
        err = httpd_register_uri_handler(server, &guarded);
        if (err != ESP_OK) {
            httpd_ssl_stop(server);
            return err;
        }
    }
    ESP_LOGI(tag, "mTLS ready on port 8443, generation=%u", (unsigned)pack_sd_index()->generation);
    return ESP_OK;
}

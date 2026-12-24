#include "photo_server.h"

#include <stdlib.h>
#include <strings.h>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "wifi_ui.h"

static const char *tag = "photo_net";

typedef struct {
    uint8_t *jpeg;
    size_t size;
} upload_t;

static QueueHandle_t uploads;
static QueueHandle_t results;

static esp_err_t reject(httpd_req_t *req, httpd_err_code_t status, const char *message)
{
    httpd_resp_send_err(req, status, message);
    return ESP_FAIL;
}

static esp_err_t receive_photo(httpd_req_t *req)
{
    if (wifi_ui_active()) {
        return reject(req, HTTPD_400_BAD_REQUEST, "正在设置，请稍后重试");
    }
    // A browser form cannot submit raw JPEGs with this content type without a CORS preflight.
    char type[48];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcasecmp(type, "image/jpeg") != 0) {
        return reject(req, HTTPD_400_BAD_REQUEST, "请发送 JPEG 文件");
    }
    if (req->content_len < 4 || req->content_len > photo_max_bytes) {
        return reject(req, HTTPD_413_CONTENT_TOO_LARGE, "请发送小于 1 MiB 的 JPEG");
    }
    upload_t upload = {.size = req->content_len};
    upload.jpeg = heap_caps_malloc(upload.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!upload.jpeg) {
        return reject(req, HTTPD_500_INTERNAL_SERVER_ERROR, "内存不足，请缩小照片");
    }
    int64_t deadline = esp_timer_get_time() + 30000000;
    size_t total = 0;
    while (total < upload.size) {
        int count = httpd_req_recv(req, (char *)upload.jpeg + total, upload.size - total);
        if (count <= 0 || esp_timer_get_time() > deadline) {
            free(upload.jpeg);
            return reject(req, HTTPD_408_REQ_TIMEOUT, "照片接收未完成");
        }
        total += count;
    }

    // HTTPD serializes requests. Only the display task owns the decoder, NVS selector and LCD buffers.
    esp_err_t result = ESP_FAIL;
    if (xQueueSend(uploads, &upload, 0) == pdTRUE) {
        xQueueReceive(results, &result, portMAX_DELAY);
    }
    free(upload.jpeg);
    if (result == ESP_ERR_INVALID_ARG) {
        return reject(req, HTTPD_400_BAD_REQUEST, "请先转成普通 JPEG，长边缩至 800 像素");
    }
    if (result != ESP_OK) {
        return reject(req, HTTPD_500_INTERNAL_SERVER_ERROR, "未能保存照片");
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "照片已保存到相框");
}

void photo_server_poll(photo_handler_t handle)
{
    upload_t upload;
    if (uploads && xQueueReceive(uploads, &upload, 0) == pdTRUE) {
        esp_err_t result = handle(upload.jpeg, upload.size);
        xQueueSend(results, &result, portMAX_DELAY);
    }
}

static esp_err_t health(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, "Calendar Gift / photo frame v1");
}

esp_err_t photo_server_start(void)
{
    uploads = xQueueCreate(1, sizeof(upload_t));
    results = xQueueCreate(1, sizeof(esp_err_t));
    ESP_RETURN_ON_FALSE(uploads && results, ESP_ERR_NO_MEM, tag, "Queue creation");
    httpd_config_t http = HTTPD_DEFAULT_CONFIG();
    http.stack_size = 6144;
    http.max_open_sockets = 3;
    http.lru_purge_enable = true;
    http.max_req_hdr_len = 2048;
    httpd_handle_t server;
    const httpd_uri_t receive = {.uri = "/v1/photo", .method = HTTP_POST, .handler = receive_photo};
    ESP_RETURN_ON_ERROR(httpd_start(&server, &http), tag, "HTTP");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server, &receive), tag, "Upload route");
    const httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = health};
    return httpd_register_uri_handler(server, &root);
}

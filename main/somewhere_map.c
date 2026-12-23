#include "somewhere_map.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "qrcode.h"

static bool unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

esp_err_t somewhere_map_url(somewhere_place_t place, char *url, size_t capacity)
{
    if (!url || !capacity) {
        return ESP_ERR_INVALID_ARG;
    }
    url[0] = '\0';
    if (!isfinite(place.latitude) || fabs(place.latitude) > 90 ||
        !isfinite(place.longitude) || fabs(place.longitude) > 180) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *name = place.name ? place.name : "";
    const int prefix = snprintf(url, capacity, "https://maps.apple.com/place?coordinate=%.6f,%.6f%s",
                                place.latitude, place.longitude, *name ? "&name=" : "");
    static const char suffix[] = "&map=hybrid";
    if (prefix < 0 || (size_t)prefix + sizeof(suffix) > capacity) {
        url[0] = '\0';
        return ESP_ERR_INVALID_SIZE;
    }
    size_t used = prefix;
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        const bool literal = unreserved(*p);
        if (capacity - used < (literal ? 1 : 3) + sizeof(suffix)) {
            url[0] = '\0';
            return ESP_ERR_INVALID_SIZE;
        }
        if (literal) {
            url[used++] = *p;
        } else {
            url[used++] = '%';
            url[used++] = hex[*p >> 4];
            url[used++] = hex[*p & 15];
        }
    }
    memcpy(url + used, suffix, sizeof(suffix));
    return ESP_OK;
}

typedef struct {
    uint16_t *origin;
    size_t stride;
    int side;
    esp_err_t result;
} qr_target_t;

static void draw_modules(esp_qrcode_handle_t qr, void *context)
{
    qr_target_t *target = context;
    const int modules = esp_qrcode_get_size(qr);
    // The photo may be dark or textured, so the four-module quiet zone must be opaque.
    const int scale = target->side / (modules + 8);
    if (!scale) {
        target->result = ESP_ERR_INVALID_SIZE;
        return;
    }
    const int margin = (target->side - modules * scale) / 2;
    for (int y = 0; y < target->side; ++y) {
        memset(target->origin + y * target->stride, 0xff, target->side * sizeof(uint16_t));
    }
    for (int y = 0; y < modules; ++y) {
        for (int x = 0; x < modules; ++x) {
            if (!esp_qrcode_get_module(qr, x, y)) {
                continue;
            }
            uint16_t *row = target->origin + (margin + y * scale) * target->stride + margin + x * scale;
            for (int dy = 0; dy < scale; ++dy) {
                memset(row + dy * target->stride, 0, scale * sizeof(uint16_t));
            }
        }
    }
    target->result = ESP_OK;
}

esp_err_t somewhere_map_draw_qr(somewhere_place_t place, uint16_t *pixels, uint16_t width, uint16_t height,
                                uint16_t left, uint16_t top, uint16_t side)
{
    if (!pixels || !side || left + side > width || top + side > height) {
        return ESP_ERR_INVALID_ARG;
    }
    // A version 10 symbol at level M holds at most 213 bytes in byte mode.
    char url[213 + 1];
    esp_err_t err = somewhere_map_url(place, url, sizeof(url));
    if (err != ESP_OK) {
        return err;
    }
    qr_target_t target = {
        .origin = pixels + (size_t)top * width + left,
        .stride = width,
        .side = side,
        .result = ESP_FAIL,
    };
    esp_qrcode_config_t config = {
        .display_func_with_cb = draw_modules,
        .user_data = &target,
        .max_qrcode_version = 10,
        .qrcode_ecc_level = ESP_QRCODE_ECC_MED,
    };
    err = esp_qrcode_generate(&config, url);
    return err == ESP_OK ? target.result : err;
}

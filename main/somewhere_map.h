#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    double latitude;
    double longitude;
    const char *name;
} somewhere_place_t;

esp_err_t somewhere_map_url(somewhere_place_t place, char *url, size_t capacity);
esp_err_t somewhere_map_draw_qr(somewhere_place_t place, uint16_t *pixels, uint16_t width, uint16_t height,
                                uint16_t left, uint16_t top, uint16_t side);

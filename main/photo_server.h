#pragma once

#include "photo_store.h"

typedef esp_err_t (*photo_handler_t)(uint8_t *jpeg, size_t size);

esp_err_t photo_server_start(void);
void photo_server_poll(photo_handler_t handle);

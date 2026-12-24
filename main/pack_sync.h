#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "pack_index.h"

esp_err_t pack_sync_start(void);
void pack_sync_poll(bool busy, void (*drain)(void));
bool pack_sync_acquire(void);
void pack_sync_release(void);
bool pack_sync_activate(pack_index_t *next);

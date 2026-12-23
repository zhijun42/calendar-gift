#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t pack_sync_start(void);
void pack_sync_poll(bool busy, void (*drain)(void));

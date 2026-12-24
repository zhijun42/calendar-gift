#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t pack_cloud_start(void);
void pack_cloud_online(bool online);
void pack_cloud_check(void);

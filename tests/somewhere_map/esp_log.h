#pragma once

// The host has no UART. Keep the device's QR encoder and drawing callback intact.
#define ESP_LOGI(tag, ...) ((void)(tag))

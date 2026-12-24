#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "calendar_schedule.h"

typedef bool (*schedule_save_fn)(const calendar_schedule_t *schedule);
void settings_ui_open(const uint8_t *glyphs, uint32_t now_ms,
                      const calendar_schedule_t *schedule, schedule_save_fn save);

void wifi_ui_open(const uint8_t *glyphs, uint32_t now_ms);
void wifi_ui_close(void);
bool wifi_ui_active(void);
void wifi_ui_touch(bool down, int x, int y);
bool wifi_ui_refresh(uint32_t now_ms);
const uint16_t *wifi_ui_pixels(void);

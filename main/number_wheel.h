#pragma once

#include "lvgl.h"

lv_obj_t *number_wheel_create(lv_obj_t *parent);
void number_wheel_set(lv_obj_t *wheel, int first, int last, int value, bool wrap);
int number_wheel_value(lv_obj_t *wheel);

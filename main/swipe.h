#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    swipe_width = 800,
    swipe_gap = 16,
    swipe_pitch = swipe_width + swipe_gap,
    swipe_slop = 10,
};

typedef struct {
    int offset;
    int target;
    int origin;
    int velocity;
    int64_t last_move_us;
    int64_t animation_us;
    int duration_us;
    bool dragging;
    bool settling;
} swipe_t;

typedef struct {
    const uint16_t *left;
    const uint16_t *right;
    unsigned left_width;
    unsigned right_width;
} swipe_frame_t;

void swipe_begin(swipe_t *s, int64_t now);
void swipe_drag(swipe_t *s, int dx, int64_t now);
void swipe_release(swipe_t *s, int64_t now);
bool swipe_animate(swipe_t *s, int64_t now);
swipe_frame_t swipe_frame(const uint16_t *center, const uint16_t *neighbor, int offset);
void swipe_copy_rows(const swipe_frame_t *frame, uint16_t *dst, unsigned pixel, unsigned count);

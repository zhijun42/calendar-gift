#include "swipe.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define IRAM_ATTR
#endif

void swipe_begin(swipe_t *s, int64_t now)
{
    s->origin = s->offset;
    s->velocity = 0;
    s->last_move_us = now;
    s->dragging = true;
    s->settling = false;
}

void swipe_drag(swipe_t *s, int dx, int64_t now)
{
    int x = s->origin + dx;
    x = x < -swipe_pitch ? -swipe_pitch : x > swipe_pitch ? swipe_pitch : x;
    int64_t dt = now - s->last_move_us;
    if (x == s->offset || dt <= 0) {
        return;
    }
    // Ignore a stale flick after a pause, and smooth GT911 position noise.
    int speed = (int)((x - s->offset) * 1000000LL / (dt < 4000 ? 4000 : dt));
    s->velocity = dt > 90000 ? 0 : (s->velocity * 2 + speed * 3) / 5;
    s->last_move_us = now;
    s->offset = x;
}

void swipe_release(swipe_t *s, int64_t now)
{
    int distance = abs(s->offset);
    bool flick = distance > 28 && now - s->last_move_us <= 90000 && abs(s->velocity) > 650;
    bool advance = flick ? (s->velocity > 0) == (s->offset > 0) : distance > swipe_width * 35 / 100;
    s->dragging = false;
    s->origin = s->offset;
    s->target = advance ? (s->offset > 0 ? swipe_pitch : -swipe_pitch) : 0;
    s->duration_us = 135000 + 115000 * abs(s->target - s->origin) / swipe_pitch;
    s->animation_us = now;
    s->settling = true;
}

bool swipe_animate(swipe_t *s, int64_t now)
{
    if (!s->settling) {
        return false;
    }
    int64_t remaining = s->duration_us - (now - s->animation_us);
    if (remaining <= 0 || s->origin == s->target) {
        s->offset = s->target;
        s->settling = false;
        return true;
    }
    // Fixed-point cubic ease-out keeps the duration independent of missed refreshes.
    int64_t t = remaining * 1024 / s->duration_us;
    s->offset = s->target + (int)((s->origin - s->target) * t * t * t / (1LL << 30));
    return false;
}

swipe_frame_t swipe_frame(const uint16_t *center, const uint16_t *neighbor, int offset)
{
    if (!offset) {
        return (swipe_frame_t){.left = center, .left_width = swipe_width};
    }
    unsigned distance = abs(offset);
    unsigned visible = distance < swipe_width ? swipe_width - distance : 0;
    unsigned revealed = distance > swipe_gap ? distance - swipe_gap : 0;
    if (offset < 0) {
        return (swipe_frame_t){center + swipe_width - visible, neighbor, visible, revealed};
    }
    return (swipe_frame_t){neighbor + swipe_width - revealed, center, revealed, visible};
}

// The RGB peripheral requests a whole number of rows per interrupt.
void IRAM_ATTR swipe_copy_rows(const swipe_frame_t *frame, uint16_t *dst, unsigned pixel, unsigned count)
{
    if (frame->left_width == swipe_width || frame->right_width == swipe_width) {
        const uint16_t *src = frame->left_width == swipe_width ? frame->left : frame->right;
        memcpy(dst, src + pixel, count * sizeof(*dst));
        return;
    }
    unsigned a = frame->left_width;
    unsigned b = frame->right_width;
    unsigned gap = swipe_width - a - b;
    for (unsigned row = 0; row < count; row += swipe_width) {
        if (a) {
            memcpy(dst + row, frame->left + pixel + row, a * sizeof(*dst));
        }
        memset(dst + row + a, 0, gap * sizeof(*dst));
        if (b) {
            memcpy(dst + row + swipe_width - b, frame->right + pixel + row, b * sizeof(*dst));
        }
    }
}

#include "number_wheel.h"

#include <stdlib.h>

enum { pitch = 44, visible_side = 3, tap_slop = 5 };

typedef struct {
    lv_obj_t *labels[2 * visible_side + 1];
    int first, last;
    bool wrap;
    int position;
    int pressed_position, pressed_y, last_y;
    int velocity;
    uint32_t moved_at;
    bool dragged;
} wheel_t;

static int nearest(int pixels)
{
    return (pixels + (pixels < 0 ? -pitch / 2 : pitch / 2)) / pitch;
}

static int normalized(const wheel_t *w, int value)
{
    if (!w->wrap) {
        return LV_CLAMP(w->first, value, w->last);
    }
    int count = w->last - w->first + 1;
    return w->first + ((value - w->first) % count + count) % count;
}

int number_wheel_value(lv_obj_t *wheel)
{
    wheel_t *w = lv_obj_get_user_data(wheel);
    return normalized(w, nearest(w->position));
}

// The projected spacing shrinks towards the edges, while finger travel stays linear.
static const int heights[] = {0, 44, 82, 111, 128};
static const int opacity[] = {255, 143, 82, 34, 0};

static int project(const int *levels, int distance)
{
    int i = distance / pitch;
    return levels[i] + (levels[i + 1] - levels[i]) * (distance % pitch) / pitch;
}

static void draw(lv_obj_t *wheel)
{
    wheel_t *w = lv_obj_get_user_data(wheel);
    int center = nearest(w->position);
    // Keep just seven labels even for the 1,440 possible minute intervals.
    for (int i = -visible_side; i <= visible_side; ++i) {
        int value = center + i;
        lv_obj_t *label = w->labels[i + visible_side];
        bool hidden = !w->wrap && (value < w->first || value > w->last);
        lv_obj_set_flag(label, LV_OBJ_FLAG_HIDDEN, hidden);
        if (hidden) {
            continue;
        }
        int dy = value * pitch - w->position;
        int y = project(heights, abs(dy));
        unsigned n = normalized(w, value);
        if (lv_obj_get_user_data(label) != (void *)(uintptr_t)(n + 1)) {
            lv_label_set_text_fmt(label, w->wrap ? "%02u" : "%u", n);
            lv_obj_set_user_data(label, (void *)(uintptr_t)(n + 1));
        }
        lv_obj_set_style_text_font(label, i == 0 ? &lv_font_montserrat_24 : &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_opa(label, project(opacity, abs(dy)), 0);
        lv_obj_align(label, LV_ALIGN_CENTER, 0, dy < 0 ? -y : y);
    }
}

static void move(void *object, int32_t position)
{
    lv_obj_t *wheel = object;
    wheel_t *w = lv_obj_get_user_data(wheel);
    int previous = number_wheel_value(wheel);
    if (!w->wrap) {
        position = LV_CLAMP(w->first * pitch, position, w->last * pitch);
    }
    if (position == w->position) {
        return;
    }
    w->position = position;
    draw(wheel);
    if (number_wheel_value(wheel) != previous) {
        lv_obj_send_event(wheel, LV_EVENT_VALUE_CHANGED, NULL);
    }
}

void number_wheel_set(lv_obj_t *wheel, int first, int last, int value, bool wrap)
{
    lv_anim_delete(wheel, move);
    wheel_t *w = lv_obj_get_user_data(wheel);
    w->first = first;
    w->last = last;
    w->wrap = wrap;
    w->position = value * pitch;
    for (unsigned i = 0; i < LV_ARRAYLEN(w->labels); ++i) {
        lv_obj_set_user_data(w->labels[i], NULL);
    }
    draw(wheel);
}

static void settle(lv_obj_t *wheel, int target)
{
    wheel_t *w = lv_obj_get_user_data(wheel);
    if (!w->wrap) {
        target = normalized(w, target);
    }
    int distance = abs(target * pitch - w->position);
    if (!distance) {
        return;
    }
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, wheel);
    lv_anim_set_exec_cb(&animation, move);
    lv_anim_set_values(&animation, w->position, target * pitch);
    lv_anim_set_duration(&animation, LV_MIN(520, 140 + distance / 2));
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    lv_anim_start(&animation);
}

static void pointer(lv_event_t *event)
{
    lv_obj_t *wheel = lv_event_get_current_target(event);
    wheel_t *w = lv_obj_get_user_data(wheel);
    lv_point_t p;
    lv_indev_get_point(lv_event_get_indev(event), &p);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        lv_anim_delete(wheel, move);
        // Rebase after each gesture so infinite scrolling never accumulates full revolutions.
        w->position += (number_wheel_value(wheel) - nearest(w->position)) * pitch;
        w->pressed_position = w->position;
        w->pressed_y = w->last_y = p.y;
        w->moved_at = lv_tick_get();
        w->velocity = 0;
        w->dragged = false;
    } else if (code == LV_EVENT_PRESSING) {
        int delta = w->pressed_y - p.y;
        if (w->last_y == p.y || (!w->dragged && abs(delta) < tap_slop)) {
            return;
        }
        uint32_t dt = lv_tick_elaps(w->moved_at);
        int speed = (w->last_y - p.y) * 1000 / (int)LV_MAX(dt, 8u);
        w->velocity = w->dragged ? (w->velocity + speed) / 2 : speed;
        w->dragged = true;
        w->last_y = p.y;
        w->moved_at = lv_tick_get();
        move(wheel, w->pressed_position + delta);
    } else if (w->dragged) {
        // Pausing before release allows precise single-minute changes without momentum.
        int v = lv_tick_elaps(w->moved_at) < 80 ? w->velocity : 0;
        int coast = LV_CLAMP(0, (abs(v) - 300) / 8, (w->wrap ? 10 : 40) * pitch);
        settle(wheel, nearest(w->position + (v < 0 ? -coast : coast)));
    } else {
        lv_area_t box;
        lv_obj_get_coords(wheel, &box);
        int dy = p.y - (box.y1 + box.y2 + 1) / 2;
        int steps = 0;
        while (steps < visible_side && abs(dy) > (heights[steps] + heights[steps + 1]) / 2) {
            ++steps;
        }
        settle(wheel, nearest(w->position) + (dy < 0 ? -steps : steps));
    }
}

static void destroy(lv_event_t *event)
{
    lv_obj_t *wheel = lv_event_get_current_target(event);
    lv_anim_delete(wheel, move);
    lv_free(lv_obj_get_user_data(wheel));
}

lv_obj_t *number_wheel_create(lv_obj_t *parent)
{
    lv_obj_t *wheel = lv_obj_create(parent);
    lv_obj_remove_style_all(wheel);
    lv_obj_remove_flag(wheel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(wheel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    wheel_t *w = lv_malloc_zeroed(sizeof(*w));
    LV_ASSERT_MALLOC(w);
    lv_obj_set_user_data(wheel, w);
    for (unsigned i = 0; i < LV_ARRAYLEN(w->labels); ++i) {
        w->labels[i] = lv_label_create(wheel);
        lv_obj_remove_flag(w->labels[i], LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_event_cb(wheel, pointer, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(wheel, pointer, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(wheel, pointer, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(wheel, destroy, LV_EVENT_DELETE, NULL);
    return wheel;
}

#include "swipe.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void settle(swipe_t *s, int target)
{
    assert(s->target == target);
    int previous = s->offset;
    for (int t = 0; t <= 275000 && s->settling; t += 11000) {
        bool ended = swipe_animate(s, s->animation_us + t);
        assert(ended == !s->settling);
        assert(abs(target - s->offset) <= abs(target - previous));
        assert(abs(s->offset) <= swipe_pitch);
        previous = s->offset;
    }
    assert(!s->settling && s->offset == target);
}

static void test_gestures(void)
{
    for (int direction = -1; direction <= 1; direction += 2) {
        for (int x = 0; x <= swipe_pitch; ++x) {
            swipe_t s = {0};
            swipe_begin(&s, 0);
            swipe_drag(&s, direction * x, 25000);
            swipe_drag(&s, direction * x, 2500000);
            assert(!swipe_animate(&s, 3000000));
            assert(s.offset == direction * x);
            swipe_release(&s, 3000000);
            settle(&s, x > 280 ? direction * swipe_pitch : 0);
        }
        swipe_t flick = {0};
        swipe_begin(&flick, 0);
        swipe_drag(&flick, direction * 50, 20000);
        swipe_release(&flick, 23000);
        settle(&flick, direction * swipe_pitch);

        swipe_t reverse = {0};
        swipe_begin(&reverse, 0);
        swipe_drag(&reverse, direction * 470, 200000);
        swipe_drag(&reverse, direction * 380, 225000);
        swipe_release(&reverse, 233000);
        settle(&reverse, 0);

        swipe_t resume = {0};
        swipe_begin(&resume, 0);
        swipe_drag(&resume, direction * 320, 210000);
        swipe_release(&resume, 220000);
        swipe_animate(&resume, 260000);
        const int halfway = resume.offset;
        assert(abs(halfway) > 320 && abs(halfway) < swipe_pitch);
        swipe_begin(&resume, 270000);
        swipe_drag(&resume, 0, 360000);
        assert(resume.offset == halfway);
        swipe_drag(&resume, -halfway, 450000);
        swipe_release(&resume, 470000);
        settle(&resume, 0);
    }
}

static void test_scanlines(void)
{
    enum { rows = 20, bytes = swipe_width * rows * sizeof(uint16_t) };
    uint16_t *center = malloc(bytes);
    uint16_t *adjacent = malloc(bytes);
    uint16_t *frame = malloc(bytes);
    assert(center && adjacent && frame);
    for (unsigned i = 0; i < rows * swipe_width; ++i) {
        center[i] = i + 1;
        adjacent[i] = i + 20001;
    }
    for (int dx = -swipe_pitch; dx <= swipe_pitch; ++dx) {
        swipe_frame_t layout = swipe_frame(center, adjacent, dx);
        for (int y = 0; y < rows; y += 10) {
            swipe_copy_rows(&layout, frame + y * swipe_width, y * swipe_width, 10 * swipe_width);
        }
        for (int i = 0; i < rows * swipe_width; ++i) {
            int src = i % swipe_width - dx;
            uint16_t expected = 0;
            if (src >= 0 && src < swipe_width) {
                expected = center[i - dx];
            } else if (src >= swipe_pitch) {
                expected = adjacent[i - dx - swipe_pitch];
            } else if (src < -swipe_gap) {
                expected = adjacent[i - dx + swipe_pitch];
            }
            assert(frame[i] == expected);
        }
    }
    free(frame);
    free(adjacent);
    free(center);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (strcmp(argv[1], "gestures") == 0) {
        test_gestures();
    } else {
        assert(!strcmp(argv[1], "scanlines"));
        test_scanlines();
    }
    return 0;
}

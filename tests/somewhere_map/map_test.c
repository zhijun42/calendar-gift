#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "calendar_assets.h"
#include "somewhere_map.h"

static const somewhere_place_t malibu = {34.036768, -118.676166, "Malibu Pier"};
static const char expected[] = "https://maps.apple.com/place?coordinate=34.036768,-118.676166"
                               "&name=Malibu%20Pier&map=hybrid";

static void check_urls(void)
{
    char url[256];
    assert(somewhere_map_url(malibu, url, sizeof(expected)) == ESP_OK);
    assert(!strcmp(url, expected));
    assert(somewhere_map_url(malibu, url, sizeof(expected) - 1) == ESP_ERR_INVALID_SIZE);
    assert(!url[0]);
    assert(somewhere_map_url(malibu, url, 8) == ESP_ERR_INVALID_SIZE);
    assert(!url[0]);
    assert(somewhere_map_url(malibu, NULL, sizeof(url)) == ESP_ERR_INVALID_ARG);
    assert(somewhere_map_url(malibu, url, 0) == ESP_ERR_INVALID_ARG);

    somewhere_place_t place = {-90, 180, "京都 & #%+"};
    assert(somewhere_map_url(place, url, sizeof(url)) == ESP_OK);
    assert(!strcmp(url, "https://maps.apple.com/place?coordinate=-90.000000,180.000000"
                        "&name=%E4%BA%AC%E9%83%BD%20%26%20%23%25%2B&map=hybrid"));
    place = (somewhere_place_t){90, -180, NULL};
    assert(somewhere_map_url(place, url, sizeof(url)) == ESP_OK);
    assert(!strcmp(url, "https://maps.apple.com/place?coordinate=90.000000,-180.000000&map=hybrid"));
    place = (somewhere_place_t){0, 0, ""};
    assert(somewhere_map_url(place, url, sizeof(url)) == ESP_OK);
    assert(!strcmp(url, "https://maps.apple.com/place?coordinate=0.000000,0.000000&map=hybrid"));
    const somewhere_place_t invalid[] = {
        {90.000001, 0, NULL}, {0, -180.000001, NULL}, {NAN, 1, NULL}, {1, INFINITY, NULL},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(somewhere_map_url(invalid[i], url, sizeof(url)) == ESP_ERR_INVALID_ARG);
        assert(!url[0]);
    }
}

static void check_render(int side, int margin, int quiet, const char *filename)
{
    enum { width = 800, height = 480, background = 0x546a };
    const int left = width - margin - side;
    const int top = height - margin - side;
    static uint16_t pixels[height * width];
    for (size_t i = 0; i < width * height; ++i) {
        pixels[i] = background;
    }
    assert(somewhere_map_draw_qr(malibu, pixels, width, height, width - side + 1, 0, side) == ESP_ERR_INVALID_ARG);
    assert(somewhere_map_draw_qr(malibu, pixels, width, height, 0, height - side + 1, side) == ESP_ERR_INVALID_ARG);
    assert(somewhere_map_draw_qr(malibu, pixels, width, height, 0, 0, 32) == ESP_ERR_INVALID_SIZE);
    char long_name[256];
    memset(long_name, 'A', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    somewhere_place_t place = malibu;
    place.name = long_name;
    assert(somewhere_map_draw_qr(place, pixels, width, height, 0, 0, side) == ESP_ERR_INVALID_SIZE);
    assert(somewhere_map_draw_qr(malibu, pixels, width, height, left, top, side) == ESP_OK);

    FILE *preview = fopen(filename, "wb");
    assert(preview);
    fprintf(preview, "P5\n%d %d\n255\n", side, side);
    int black = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint16_t pixel = pixels[y * width + x];
            const int u = x - left, v = y - top;
            if (u < 0 || v < 0 || u >= side || v >= side) {
                assert(pixel == background);
                continue;
            }
            assert(pixel == 0 || pixel == 0xffff);
            if (u < quiet || u >= side - quiet || v < quiet || v >= side - quiet) {
                assert(pixel == 0xffff);
            }
            black += pixel == 0;
            assert(fputc(pixel & 255, preview) != EOF);
        }
    }
    assert(black > 0);
    if (side == 86) {
        // A one-pixel pitch would leave over 20 pixels of blank space on each side.
        assert(pixels[(top + quiet) * width + left + quiet] == 0);
        assert(pixels[(top + quiet) * width + left + side - quiet - 1] == 0);
    }
    assert(fclose(preview) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "urls")) {
        check_urls();
    } else {
        assert(!strcmp(argv[1], "render"));
        check_render(152, 16, 12, "malibu.pgm");
        check_render(SOMEWHERE_MAP_SIDE, SOMEWHERE_MAP_MARGIN, 8, "screen.pgm");
    }
    return 0;
}

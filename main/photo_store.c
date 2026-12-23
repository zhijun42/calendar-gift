#include "photo_store.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "jpeg_decoder.h"

typedef struct {
    uint32_t magic;
    uint32_t size;
    uint32_t crc;
    uint32_t header_crc;
} photo_header_t;

enum { photo_magic = 0x50484f31 };
_Static_assert(sizeof(photo_header_t) + photo_max_bytes == 1024 * 1024, "Photo slot size");

static const esp_partition_t *slot_partition(unsigned slot)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x41, slot == 1 ? "photo_a" : "photo_b");
}

static uint16_t read_be16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

// Reject malformed segment lengths and excessive allocations before invoking the ROM decoder.
static bool jpeg_dimensions(const uint8_t *data, size_t size, unsigned *width, unsigned *height)
{
    if (size < 4 || size > photo_max_bytes || read_be16(data) != 0xffd8 ||
        read_be16(data + size - 2) != 0xffd9) {
        return false;
    }
    bool found = false;
    for (size_t pos = 2; pos + 4 <= size;) {
        if (data[pos++] != 0xff) {
            return false;
        }
        while (pos < size && data[pos] == 0xff) {
            ++pos;
        }
        if (pos + 3 > size) {
            return false;
        }
        uint8_t marker = data[pos++];
        unsigned length = read_be16(data + pos);
        if (length < 2 || length > size - pos) {
            return false;
        }
        if (marker == 0xc0) {
            if (found || length < 8 || data[pos + 2] != 8 || length != 8 + 3 * data[pos + 7]) {
                return false;
            }
            *height = read_be16(data + pos + 3);
            *width = read_be16(data + pos + 5);
            if (!*width || !*height || *width > 2400 || *height > 2400 || *width * *height > 1500000) {
                return false;
            }
            found = true;
        } else if (marker == 0xda) {
            return found && length >= 6 && pos + length < size - 2;
        } else if (marker != 0xc4 && marker != 0xdb && marker != 0xdd &&
                   marker != 0xfe && (marker < 0xe0 || marker > 0xef)) {
            return false;
        }
        pos += length;
    }
    return false;
}

static esp_err_t decode_photo(uint8_t *jpeg, size_t size, uint16_t **source, unsigned *width, unsigned *height)
{
    if (!jpeg_dimensions(jpeg, size, width, height)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t bytes = *width * *height * sizeof(uint16_t);
    uint16_t *buffer = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buffer) {
        return ESP_ERR_NO_MEM;
    }
    esp_jpeg_image_cfg_t config = {
        .indata = jpeg, .indata_size = size,
        .outbuf = (uint8_t *)buffer, .outbuf_size = bytes,
        .out_format = JPEG_IMAGE_FORMAT_RGB565, .out_scale = JPEG_IMAGE_SCALE_0,
    };
    esp_jpeg_image_output_t output;
    if (esp_jpeg_decode(&config, &output) != ESP_OK || output.width != *width || output.height != *height) {
        free(buffer);
        return ESP_ERR_INVALID_ARG;
    }
    *source = buffer;
    return ESP_OK;
}

static uint16_t mix_pixels(uint16_t a, uint16_t b, unsigned weight)
{
    unsigned inverse = 256 - weight;
    unsigned red = ((a >> 11) * inverse + (b >> 11) * weight + 128) >> 8;
    unsigned green = (((a >> 5) & 63) * inverse + ((b >> 5) & 63) * weight + 128) >> 8;
    unsigned blue = ((a & 31) * inverse + (b & 31) * weight + 128) >> 8;
    return (red << 11) | (green << 5) | blue;
}

static void fit_photo(const uint16_t *src, unsigned width, unsigned height, uint16_t *dst)
{
    unsigned w = screen_width;
    unsigned h = height * screen_width / width;
    if (h > screen_height) {
        h = screen_height;
        w = width * screen_height / height;
    }
    if (!w) {
        w = 1;
    }
    if (!h) {
        h = 1;
    }
    memset(dst, 0, screen_width * screen_height * sizeof(*dst));
    dst += (screen_height - h) / 2 * screen_width + (screen_width - w) / 2;
    // Fractional source coordinates avoid jagged diagonals when fitting a portrait to 480 rows.
    for (unsigned y = 0; y < h; ++y) {
        unsigned sy = h > 1 ? (height - 1) * y * 256 / (h - 1) : 0;
        unsigned top = sy >> 8;
        const uint16_t *row = src + top * width;
        const uint16_t *next = top + 1 < height ? row + width : row;
        for (unsigned x = 0; x < w; ++x) {
            unsigned sx = w > 1 ? (width - 1) * x * 256 / (w - 1) : 0;
            unsigned left = sx >> 8;
            unsigned right = left + 1 < width ? left + 1 : left;
            uint16_t a = mix_pixels(row[left], row[right], sx & 255);
            uint16_t b = mix_pixels(next[left], next[right], sx & 255);
            dst[x] = mix_pixels(a, b, sy & 255);
        }
        dst += screen_width;
    }
}

static bool valid_header(const photo_header_t *header)
{
    return header->magic == photo_magic && header->size > 0 && header->size <= photo_max_bytes &&
           header->header_crc == esp_crc32_le(0, (const uint8_t *)header, offsetof(photo_header_t, header_crc));
}

static bool load_slot(unsigned slot, uint16_t *pixels)
{
    const esp_partition_t *part = slot_partition(slot);
    photo_header_t header;
    if (!part || esp_partition_read(part, 0, &header, sizeof(header)) != ESP_OK || !valid_header(&header)) {
        return false;
    }
    uint8_t *jpeg = heap_caps_malloc(header.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg) {
        return false;
    }
    uint16_t *source = NULL;
    unsigned width, height;
    bool ok = esp_partition_read(part, sizeof(header), jpeg, header.size) == ESP_OK &&
              header.crc == esp_crc32_le(0, jpeg, header.size) &&
              decode_photo(jpeg, header.size, &source, &width, &height) == ESP_OK;
    free(jpeg);
    if (ok) {
        fit_photo(source, width, height, pixels);
        free(source);
        ESP_LOGI("photo", "Restored slot %u, %ux%u, crc=%08" PRIx32, slot, width, height, header.crc);
    }
    return ok;
}

// Original firmware stored 1 or 2 for a pinned photo. Keep slot and display choice in a single NVS commit.
enum { calendar_flag = 0x80 };

static esp_err_t read_selection(nvs_handle_t settings, uint8_t *selection)
{
    esp_err_t err = nvs_get_u8(settings, "photo_slot", selection);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *selection = 0;
        return ESP_OK;
    }
    return err;
}

bool photo_saved(nvs_handle_t settings)
{
    uint8_t selection;
    if (read_selection(settings, &selection) != ESP_OK) {
        return false;
    }
    uint8_t slot = selection & ~calendar_flag;
    return slot == 1 || slot == 2;
}

bool photo_is_pinned(nvs_handle_t settings)
{
    uint8_t selection;
    return read_selection(settings, &selection) == ESP_OK && (selection == 1 || selection == 2);
}

static esp_err_t select_slot(nvs_handle_t settings, uint8_t slot)
{
    esp_err_t err = nvs_set_u8(settings, "photo_slot", slot);
    return err == ESP_OK ? nvs_commit(settings) : err;
}

esp_err_t photo_unpin(nvs_handle_t settings)
{
    uint8_t selection;
    esp_err_t err = read_selection(settings, &selection);
    if (err != ESP_OK || !selection || (selection & calendar_flag)) {
        return err;
    }
    return select_slot(settings, selection | calendar_flag);
}

bool photo_restore(nvs_handle_t settings, uint16_t *pixels)
{
    uint8_t selection;
    if (read_selection(settings, &selection) != ESP_OK) {
        return false;
    }
    uint8_t slot = selection & ~calendar_flag;
    if (slot != 1 && slot != 2) {
        return false;
    }
    if (!load_slot(slot, pixels)) {
        ESP_LOGW("photo", "Unreadable slot %u, checking previous photo", slot);
        slot = 3 - slot;
        if (!load_slot(slot, pixels)) {
            return false;
        }
    }
    return selection == slot || select_slot(settings, slot) == ESP_OK;
}

static esp_err_t save_jpeg(nvs_handle_t settings, uint8_t *jpeg, size_t size)
{
    uint8_t current = 0;
    esp_err_t err = read_selection(settings, &current);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t slot = (current & ~calendar_flag) == 1 ? 2 : 1;
    const esp_partition_t *part = slot_partition(slot);
    if (!part || part->size < size + sizeof(photo_header_t)) {
        return ESP_ERR_NOT_FOUND;
    }
    photo_header_t header = {
        .magic = photo_magic, .size = size, .crc = esp_crc32_le(0, jpeg, size),
    };
    header.header_crc = esp_crc32_le(0, (const uint8_t *)&header, offsetof(photo_header_t, header_crc));

    // The NVS selector stays on the previous photo until both writes survive read-back.
    size_t erase = (sizeof(header) + size + part->erase_size - 1) / part->erase_size * part->erase_size;
    err = esp_partition_erase_range(part, 0, erase);
    if (err == ESP_OK) {
        err = esp_partition_write(part, sizeof(header), jpeg, size);
    }
    if (err == ESP_OK) {
        err = esp_partition_read(part, sizeof(header), jpeg, size);
    }
    if (err != ESP_OK || esp_crc32_le(0, jpeg, size) != header.crc) {
        return ESP_FAIL;
    }
    err = esp_partition_write(part, 0, &header, sizeof(header));
    photo_header_t check;
    if (err != ESP_OK || esp_partition_read(part, 0, &check, sizeof(check)) != ESP_OK ||
        memcmp(&header, &check, sizeof(header)) != 0) {
        return ESP_FAIL;
    }
    return select_slot(settings, slot);
}

esp_err_t photo_replace(nvs_handle_t settings, uint8_t *jpeg, size_t size, uint16_t *pixels)
{
    uint16_t *source = NULL;
    unsigned width, height;
    esp_err_t err = decode_photo(jpeg, size, &source, &width, &height);
    if (err == ESP_OK) {
        err = save_jpeg(settings, jpeg, size);
        if (err == ESP_OK) {
            fit_photo(source, width, height, pixels);
        }
        free(source);
    }
    return err;
}

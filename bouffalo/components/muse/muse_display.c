#include "muse_board.h"
#include "muse_display.h"
#include "muse_platform.h"
#include "muse_http.h"
#include "muse_audio.h"
#include "task.h"
#include "font.h"
#include "muse_font_cjk.h"
#include "tjpgd.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/platform_util.h"
#include <stdlib.h>
#include <string.h>

#define W MUSE_SCREEN_WIDTH
#define H MUSE_SCREEN_HEIGHT
#define PSRAM __attribute__((section(".psram_noinit"), aligned(64)))
/* Body text: native 16 px glyphs on small panels, doubled on large ones. */
#define BODY_SCALE (W < 640 ? 1 : 2)
#define TEXT_HEIGHT ((int)MUSE_FONT_CJK_HEIGHT)
#define TEXT_LINE_STEP (TEXT_HEIGHT + 2)
static uint16_t pixels[2][W * H] PSRAM;
static StackType_t ui_stack[3072] PSRAM, fetch_stack[8192] PSRAM;
static StaticTask_t ui_tcb, fetch_tcb;
static SemaphoreHandle_t display_lock, fetch_gate;
static TaskHandle_t fetch_task_handle;
static volatile bool ready;
static volatile uint32_t refresh_frames;
static unsigned front, presentations;
static uint32_t scene_generation, static_crc, image_scene;
static uint32_t audio_scene;
static bool pairing_confirmation;
static int64_t audio_started, audio_finish;
static muse_audio_timer_t audio_timer;
static char audio_text[128];
static char reply_text[2049] PSRAM;
static uint16_t reply_ends[MUSE_DISPLAY_MAX_PAGES];
static unsigned reply_pages, reply_page;
static uint32_t reply_scene;
static const char *mode = "animation";
static int image_width, image_height, image_scale;
typedef struct {
    char url[2048], id[128];
    int row;
    uint32_t session, scene;
    uint16_t *target;
    const char *old_mode;
    const uint8_t *data;
    size_t length, offset;
    int x, y;
} image_job_t;
static image_job_t *pending_job;

static cJSON *failure(const char *code, const char *message)
{
    cJSON *r = cJSON_CreateObject(), *e = cJSON_CreateObject();
    if (!r || !e) {
        cJSON_Delete(r);
        cJSON_Delete(e);
        return NULL;
    }
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(e, "code", code);
    cJSON_AddStringToObject(e, "message", message);
    cJSON_AddItemToObject(r, "error", e);
    return r;
}
static uint16_t native_color(uint32_t rgb)
{
    /* DPI_DATA_FORMAT_RGB565 consumes native 16-bit R5:G6:B5 values.
     * BL618DG is little-endian; the SPI panel RGB() byte-swap macro does
     * not apply to this DPI framebuffer. */
    return ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x001f);
}
static bool color_param(cJSON *params, const char *key, uint32_t fallback, uint32_t *value)
{
    cJSON *c = cJSON_GetObjectItemCaseSensitive(params, key);
    *value = fallback;
    if (!c)
        return true;
    if (!cJSON_IsString(c) || !c->valuestring || strlen(c->valuestring) != 7 ||
        c->valuestring[0] != '#')
        return false;
    char *end;
    unsigned long parsed = strtoul(c->valuestring + 1, &end, 16);
    if (*end)
        return false;
    *value = parsed;
    return true;
}
static void rectangle(uint16_t *buf, int x, int y, int w, int h, uint32_t rgb)
{
    uint16_t c = native_color(rgb);
    int x1 = x < 0 ? 0 : x, y1 = y < 0 ? 0 : y, x2 = x + w > W ? W : x + w,
        y2 = y + h > H ? H : y + h;
    for (int j = y1; j < y2; j++)
        for (int i = x1; i < x2; i++)
            buf[j * W + i] = c;
}
static void ellipse(uint16_t *buf, int cx, int cy, int rx, int ry, uint32_t rgb)
{
    for (int y = -ry; y <= ry; y++)
        for (int x = -rx; x <= rx; x++)
            if ((int64_t)x * x * ry * ry + (int64_t)y * y * rx * rx <= (int64_t)rx * rx * ry * ry)
                rectangle(buf, cx + x, cy + y, 1, 1, rgb);
}
static uint32_t utf8_next(const unsigned char **cursor)
{
    const unsigned char *p = *cursor;
    uint32_t c = *p++;
    unsigned extra;
    if (c < 128) {
        *cursor = p;
        return c;
    }
    if ((c & 0xe0) == 0xc0) {
        c &= 31;
        extra = 1;
    } else if ((c & 0xf0) == 0xe0) {
        c &= 15;
        extra = 2;
    } else if ((c & 0xf8) == 0xf0) {
        c &= 7;
        extra = 3;
    } else {
        *cursor = p;
        return '?';
    }
    for (unsigned n = 0; n < extra; n++) {
        if (!*p || (*p & 0xc0) != 0x80) {
            *cursor = p;
            return '?';
        }
        c = (c << 6) | (*p++ & 63);
    }
    *cursor = p;
    return c;
}
/* All rendering holds display_lock, including this single-block cache. */
static uint8_t cjk_cache[MUSE_FONT_CJK_BLOCK_BYTES] PSRAM;
static unsigned cjk_cached_block = ~0U;
static const uint8_t *cjk_glyph(uint32_t code)
{
    unsigned low = 0, high = muse_font_cjk_count;
    while (low < high) {
        unsigned mid = (low + high) / 2;
        if (muse_font_cjk_codes[mid] < code)
            low = mid + 1;
        else
            high = mid;
    }
    if (low >= muse_font_cjk_count || muse_font_cjk_codes[low] != code)
        return NULL;
    unsigned block = low / MUSE_FONT_CJK_BLOCK_GLYPHS;
    if (block != cjk_cached_block) {
        cjk_cached_block = ~0U;
        if (!muse_font_cjk_decode_block(block, cjk_cache, sizeof(cjk_cache)))
            return NULL;
        cjk_cached_block = block;
    }
    return cjk_cache + (low % MUSE_FONT_CJK_BLOCK_GLYPHS) * MUSE_FONT_CJK_GLYPH_BYTES;
}
static size_t text_layout(uint16_t *buf, int x, int y, const char *str, int scale, uint32_t rgb,
                          int bottom, int *end_y)
{
    int start = x;
    const unsigned char *p = (const unsigned char *)str;
    while (p && *p) {
        const unsigned char *before = p;
        uint32_t c = utf8_next(&p);
        /* Monochrome glyphs have no text/emoji presentation variants. */
        if (c == 0xfe0e || c == 0xfe0f)
            continue;
        if (c == '\n') {
            x = start;
            y += TEXT_LINE_STEP * scale;
            continue;
        }
        const uint8_t *glyph;
        int width = 8, height = 16;
        if (c >= 32 && c <= 126)
            glyph = font_ascii_16x8 + (c - 32) * 16;
        else {
            glyph = muse_font_symbol_glyph(c);
            if (glyph) {
                width = 16;
            } else if ((glyph = cjk_glyph(c))) {
                width = 16;
                height = TEXT_HEIGHT;
            } else {
                glyph = font_ascii_16x8 + ('?' - 32) * 16;
            }
        }
        if (x + width * scale > W - 32) {
            x = start;
            y += TEXT_LINE_STEP * scale;
        }
        if (y + TEXT_HEIGHT * scale > bottom) {
            if (end_y)
                *end_y = y - 2 * scale;
            return (size_t)(before - (const unsigned char *)str);
        }
        if (buf)
            for (int row = 0; row < height; row++)
                for (int col = 0; col < width; col++)
                    if (glyph[row * (width / 8) + col / 8] & (0x80 >> (col % 8)))
                        rectangle(buf, x + col * scale, y + row * scale, scale, scale, rgb);
        x += width * scale;
    }
    if (end_y)
        *end_y = y + TEXT_HEIGHT * scale;
    return p ? (size_t)(p - (const unsigned char *)str) : 0;
}
static size_t text(uint16_t *buf, int x, int y, const char *str, int scale, uint32_t rgb,
                   int bottom)
{
    return text_layout(buf, x, y, str, scale, rgb, bottom, NULL);
}
static uint32_t crc32(const uint8_t *data, size_t size)
{
    uint32_t c = 0xffffffff;
    while (size--) {
        c ^= *data++;
        for (unsigned n = 0; n < 8; n++)
            c = (c >> 1) ^ (0xedb88320U & (0 - (c & 1)));
    }
    return ~c;
}
static bool present(unsigned index, bool checksum)
{
    uint32_t next_crc =
        checksum ? crc32((const uint8_t *)pixels[index], sizeof(pixels[index])) : static_crc;
    if (muse_board_display_submit(pixels[index]))
        return false;
    int64_t deadline = esp_timer_get_time() + 300000;
    while (muse_board_display_active() != pixels[index]) {
        if (esp_timer_get_time() > deadline) {
            printf("MUSE DISPLAY_SWAP_TIMEOUT frames=%u\r\n", refresh_frames);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    front = index;
    presentations++;
    static_crc = next_crc;
    return true;
}
static void frame_cycle(void)
{
    refresh_frames++;
}
static void dashboard(uint16_t *buf, unsigned tick)
{
    const bool compact = W < 640;
    const int margin = compact ? 16 : 42;
    rectangle(buf, 0, 0, W, H, 0x081321);
    text(buf, margin, 26, "Muse Gadget", compact ? 2 : 3, 0xf5f8ff, H);
    text(buf, margin, compact ? 76 : 92, muse_device_name, compact ? 1 : 2, 0x86b5cd, H);
    if (muse_clock_ready()) {
        uint64_t clock = (uint64_t)mbedtls_time(NULL);
        char label[24];
        snprintf(label, sizeof(label), "%02u:%02u:%02u UTC", (unsigned)(clock / 3600 % 24),
                 (unsigned)(clock / 60 % 60), (unsigned)(clock % 60));
        text(buf, compact ? margin : 700, compact ? 116 : 38, label, compact ? 2 : 3,
             0xb7d6eb, H);
    }
    int blink = tick % 60 >= 56;
    int rx = compact ? 25 : 66;
    int ry = blink ? 6 : (compact ? 30 : 56) + ((tick / 4) % 5);
    int left = compact ? W / 3 : 390, right = compact ? W * 2 / 3 : 634;
    int cy = compact ? H / 2 : 292;
    ellipse(buf, left, cy, rx, ry, 0x3bcce8);
    ellipse(buf, right, cy, rx, ry, 0x3bcce8);
    ellipse(buf, left - 10, cy - 18, compact ? 6 : 12, blink ? 2 : 10, 0xd3fbff);
    ellipse(buf, right - 10, cy - 18, compact ? 6 : 12, blink ? 2 : 10, 0xd3fbff);
    text(buf, margin, compact ? H - 110 : 452,
         muse_noise_connected ? "Muse connected"
         : muse_wifi_ready    ? "Connecting to Muse"
                              : "Wi-Fi disconnected",
         compact ? 1 : 2, muse_noise_connected ? 0x71e4b0 : 0xffcf80, H);
    char wifi[64];
    snprintf(wifi, sizeof(wifi), "Wi-Fi: %s", muse_wifi_ready ? "connected" : "disconnected");
    text(buf, margin, compact ? H - 60 : 518, wifi, compact ? 1 : 2, 0x86b5cd, H);
}
static void ui_task(void *unused)
{
    (void)unused;
    unsigned tick = 0;
    for (;;) {
        xSemaphoreTake(display_lock, portMAX_DELAY);
        if (audio_scene && audio_scene == scene_generation) {
            int64_t now = esp_timer_get_time();
            if (audio_finish && now >= audio_finish) {
                audio_scene = 0;
                audio_finish = 0;
                scene_generation++;
                mode = "animation";
                static_crc = 0;
            } else {
                unsigned next = front ^ 1;
                rectangle(pixels[next], 0, 0, W, H, 0x081321);
                int caption_bottom;
                /* Reserve room for the timer and activity indicator after wrapped captions. */
                text_layout(pixels[next], 32, 32, audio_text, BODY_SCALE, 0xffffff, H - 130,
                            &caption_bottom);
                int timer_y = caption_bottom + 14;
                if (timer_y < 110)
                    timer_y = 110;
                if (!audio_finish) {
                    if (audio_timer != MUSE_AUDIO_TIMER_OFF) {
                        unsigned seconds = audio_timer == MUSE_AUDIO_TIMER_RECORDING
                                               ? muse_audio_recorded_ms() / 1000
                                               : (unsigned)((now - audio_started) / 1000000);
                        char elapsed[24];
                        snprintf(elapsed, sizeof(elapsed), "%02u:%02u", seconds / 60, seconds % 60);
                        text(pixels[next], 32, timer_y, elapsed, BODY_SCALE, 0x86b5cd, H);
                    }
                    for (unsigned dot = 0; dot < 3; dot++)
                        ellipse(pixels[next], 48 + dot * 28, timer_y + 70, 6, 6,
                                dot == tick % 3 ? 0x3bcce8 : 0x284456);
                }
                tick++;
                present(next, false);
            }
        }
        if (!strcmp(mode, "animation")) {
            unsigned next = front ^ 1;
            dashboard(pixels[next], tick++);
            present(next, false);
        }
        xSemaphoreGive(display_lock);
        vTaskDelay(pdMS_TO_TICKS(160));
    }
}
bool muse_display_ready(void)
{
    return ready;
}
uint32_t muse_display_audio_caption(const char *message, uint32_t owner, uint32_t finish_ms,
                                    bool force)
{
    return muse_display_audio_caption_timed(message, owner, finish_ms, force,
                                            MUSE_AUDIO_TIMER_ELAPSED);
}
/* Use the renderer itself to measure pages, including ASCII/fallback glyph
 * widths and UTF-8 boundaries. The footer has its own reserved row. */
static bool reply_page_locked(unsigned page)
{
    if (page >= reply_pages)
        return false;
    size_t begin = page ? reply_ends[page - 1] : 0;
    unsigned next = front ^ 1;
    rectangle(pixels[next], 0, 0, W, H, 0x081321);
    text(pixels[next], 32, 32, reply_text + begin, BODY_SCALE, 0xffffff, H - 48);
    if (reply_pages > 1) {
        char footer[48];
        snprintf(footer, sizeof(footer), "%u / %u", page + 1, reply_pages);
        text(pixels[next], W - 144, H - 32, footer, 1, 0x86b5cd, H);
    }
    if (!present(next, true))
        return false;
    mode = "text";
    reply_page = page;
    printf("MUSE DISPLAY_REPLY_PAGE page=%u pages=%u\r\n", page + 1, reply_pages);
    return true;
}
uint32_t muse_display_reply(const char *value)
{
    if (!ready || !value || strlen(value) > 2048)
        return 0;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    if (pairing_confirmation) {
        xSemaphoreGive(display_lock);
        return 0;
    }
    strcpy(reply_text, value);
    reply_pages = 0;
    size_t offset = 0, length = strlen(value);
    while (offset < length && reply_pages < MUSE_DISPLAY_MAX_PAGES) {
        size_t used = text(NULL, 32, 32, value + offset, BODY_SCALE, 0xffffff, H - 48);
        if (!used)
            break;
        offset += used;
        reply_ends[reply_pages++] = offset;
    }
    if (!reply_pages) {
        reply_pages = 1;
        reply_ends[0] = length;
    }
    reply_scene = ++scene_generation;
    audio_scene = image_scene = 0;
    uint32_t owner = reply_page_locked(0) ? reply_scene : 0;
    xSemaphoreGive(display_lock);
    return owner;
}
unsigned muse_display_reply_breaks(uint32_t owner, const char *value, uint16_t *ends)
{
    if (!ready || !owner || !value || !ends)
        return 0;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    unsigned count = owner == reply_scene && owner == scene_generation && !strcmp(reply_text, value)
                         ? reply_pages
                         : 0;
    if (count)
        memcpy(ends, reply_ends, count * sizeof(*ends));
    xSemaphoreGive(display_lock);
    return count;
}
void muse_display_reply_page(uint32_t owner, unsigned page)
{
    if (!ready || !owner)
        return;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    if (!pairing_confirmation && owner == reply_scene && owner == scene_generation &&
        !strcmp(mode, "text") && page != reply_page)
        reply_page_locked(page);
    xSemaphoreGive(display_lock);
}
static uint32_t caption_locked(const char *message, uint32_t owner, uint32_t finish_ms, bool force,
                               muse_audio_timer_t timer)
{
    if ((owner && owner != scene_generation) ||
        (!owner && !force &&
         ((image_scene && image_scene == scene_generation) ||
          (strcmp(mode, "animation") && audio_scene != scene_generation)))) {
        return 0;
    }
    if (!owner)
        owner = ++scene_generation;
    snprintf(audio_text, sizeof(audio_text), "%s", message);
    audio_started = esp_timer_get_time();
    audio_timer = timer;
    audio_finish = finish_ms ? audio_started + (int64_t)finish_ms * 1000 : 0;
    audio_scene = owner;
    unsigned next = front ^ 1;
    rectangle(pixels[next], 0, 0, W, H, 0x081321);
    text(pixels[next], 32, 32, audio_text, 2, 0xffffff, H - 24);
    bool shown = present(next, true);
    if (shown)
        mode = "text";
    else {
        audio_scene = 0;
        audio_finish = 0;
        owner = 0;
    }
    return owner;
}
uint32_t muse_display_audio_caption_timed(const char *message, uint32_t owner, uint32_t finish_ms,
                                          bool force, muse_audio_timer_t timer)
{
    if (!ready || !message ||
        (timer != MUSE_AUDIO_TIMER_ELAPSED && timer != MUSE_AUDIO_TIMER_OFF &&
         timer != MUSE_AUDIO_TIMER_RECORDING))
        return 0;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    uint32_t result =
        pairing_confirmation ? 0 : caption_locked(message, owner, finish_ms, force, timer);
    xSemaphoreGive(display_lock);
    return result;
}
uint32_t muse_display_pairing_caption(const char *message, uint32_t owner, bool waiting)
{
    if (!ready || !message)
        return 0;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    uint32_t result =
        caption_locked(message, owner, waiting ? 0 : 2500, true, MUSE_AUDIO_TIMER_OFF);
    if (result)
        pairing_confirmation = waiting;
    xSemaphoreGive(display_lock);
    return result;
}
cJSON *muse_display_status(void)
{
    cJSON *r = cJSON_CreateObject();
    if (!r)
        return NULL;
    cJSON_AddBoolToObject(r, "ready", ready);
    cJSON_AddNumberToObject(r, "width", W);
    cJSON_AddNumberToObject(r, "height", H);
    cJSON_AddNumberToObject(r, "bits_per_pixel", 16);
    cJSON_AddStringToObject(r, "framebuffer_format", "rgb565_le");
    cJSON_AddStringToObject(r, "raw_input_format", "rgb565_be");
    if (!ready)
        return r;
    uint32_t pixel_clock, frame_pixels;
    muse_board_display_timing(&pixel_clock, &frame_pixels);
    cJSON_AddNumberToObject(r, "pixel_clock_hz", pixel_clock);
    cJSON_AddNumberToObject(r, "refresh_hz", (double)pixel_clock / frame_pixels);
    xSemaphoreTake(display_lock, portMAX_DELAY);
    cJSON_AddBoolToObject(r, "pairing_confirmation", pairing_confirmation);
    cJSON_AddStringToObject(r, "mode", mode);
    cJSON_AddNumberToObject(r, "refresh_frames", refresh_frames);
    cJSON_AddNumberToObject(r, "presentations", presentations);
    bool following = reply_scene && reply_scene == scene_generation && !strcmp(mode, "text");
    cJSON_AddNumberToObject(r, "reply_page", following ? reply_page + 1 : 0);
    cJSON_AddNumberToObject(r, "reply_pages", following ? reply_pages : 0);
    bool active = audio_scene && audio_scene == scene_generation;
    cJSON_AddBoolToObject(r, "operation_status", active);
    cJSON_AddNumberToObject(r, "operation_generation", active ? audio_scene : 0);
    cJSON_AddStringToObject(r, "operation_message", active ? audio_text : "");
    cJSON_AddStringToObject(r, "operation_timer",
                            !active || audio_timer == MUSE_AUDIO_TIMER_OFF ? "off"
                            : audio_timer == MUSE_AUDIO_TIMER_RECORDING    ? "recording"
                                                                           : "elapsed");
    cJSON_AddBoolToObject(r, "operation_timer_visible",
                          active && !audio_finish && audio_timer != MUSE_AUDIO_TIMER_OFF);
    cJSON_AddNumberToObject(r, "operation_elapsed_ms",
                            !active || audio_timer == MUSE_AUDIO_TIMER_OFF ? 0
                            : audio_timer == MUSE_AUDIO_TIMER_RECORDING
                                ? muse_audio_recorded_ms()
                                : (esp_timer_get_time() - audio_started) / 1000);
    char crc[9];
    snprintf(crc, sizeof(crc), "%08x", static_crc);
    cJSON_AddStringToObject(r, "frame_crc32", crc);
    cJSON_AddNumberToObject(r, "image_width", image_width);
    cJSON_AddNumberToObject(r, "image_height", image_height);
    cJSON_AddNumberToObject(r, "image_scale", image_scale);
    xSemaphoreGive(display_lock);
    return r;
}
static cJSON *success(void)
{
    cJSON *r = cJSON_CreateObject();
    if (r) {
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddItemToObject(r, "payload", muse_display_status());
    }
    return r;
}
static bool job_current(image_job_t *job)
{
    return job->scene == scene_generation &&
           (!job->session || muse_noise_session_current(job->session));
}
static size_t jpeg_input(JDEC *decoder, uint8_t *out, size_t requested)
{
    image_job_t *job = decoder->device;
    size_t left = job->length - job->offset;
    if (requested > left)
        requested = left;
    if (out)
        memcpy(out, job->data + job->offset, requested);
    job->offset += requested;
    return requested;
}
static int jpeg_output(JDEC *decoder, void *bitmap, JRECT *area)
{
    image_job_t *job = decoder->device;
    const uint8_t *rgb = bitmap;
    int left = job->x + area->left, right = job->x + area->right;
    int top = job->y + area->top, bottom = job->y + area->bottom;
    if (left < 0 || top < 0 || right < left || bottom < top || right >= W || bottom >= H)
        return 0;
    xSemaphoreTake(display_lock, portMAX_DELAY);
    if (!job_current(job)) {
        xSemaphoreGive(display_lock);
        return 0;
    }
    for (int y = top; y <= bottom; y++)
        for (int x = left; x <= right; x++, rgb += 3)
            job->target[y * W + x] =
                native_color(((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2]);
    xSemaphoreGive(display_lock);
    return 1;
}
static cJSON *render_download(image_job_t *job, uint8_t *data, size_t length, int ms)
{
    bool jpeg = length >= 2 && data[0] == 0xff && data[1] == 0xd8;
    int width = W, height = 0, scale = 0;
    JDEC decoder = {0};
    void *pool = NULL;
    JRESULT rc = JDR_OK;
    job->data = data;
    job->length = length;
    job->offset = 0;
    if (jpeg) {
        pool = malloc(32768);
        if (!pool)
            return failure("out_of_memory", "JPEG decoder allocation failed");
        rc = jd_prepare(&decoder, jpeg_input, pool, 32768, job);
        if (rc != JDR_OK) {
            free(pool);
            return failure("invalid_image", "Use a baseline JPEG or whole RGB565 rows");
        }
        int available = H - (job->row < 0 ? 0 : job->row);
        while (scale < 3 && ((decoder.width >> scale) > W || (decoder.height >> scale) > available))
            scale++;
        width = decoder.width >> scale;
        height = decoder.height >> scale;
        if (!width || !height || width > W || height > available) {
            free(pool);
            return failure("image_too_large", "JPEG cannot fit at 1/8 scale");
        }
        job->x = (W - width) / 2;
        job->y = job->row < 0 ? (H - height) / 2 : job->row;
    } else {
        if (!length || length % (W * 2)) {
            return failure("invalid_image", "Raw RGB565 must contain whole 2048-byte rows");
        }
        height = length / (W * 2);
        job->x = 0;
        job->y = job->row < 0 ? 0 : job->row;
        if (height > H - job->y)
            return failure("image_too_large", "Raw image exceeds the screen");
    }
    xSemaphoreTake(display_lock, portMAX_DELAY);
    if (!job_current(job)) {
        xSemaphoreGive(display_lock);
        free(pool);
        return failure("cancelled", "A newer display command replaced this image");
    }
    job->old_mode = mode;
    mode = "loading";
    job->target = pixels[front ^ 1];
    rectangle(job->target, 0, 0, W, H, 0);
    if (!jpeg) {
        /* The download contract follows ESP32: high byte first. Convert
         * that wire representation to native DPI pixels explicitly. */
        uint16_t *target = job->target + job->y * W;
        for (size_t i = 0; i < length / 2; i++)
            target[i] = ((uint16_t)data[2 * i] << 8) | data[2 * i + 1];
    }
    xSemaphoreGive(display_lock);
    if (jpeg)
        rc = jd_decomp(&decoder, jpeg_output, scale);
    free(pool);
    xSemaphoreTake(display_lock, portMAX_DELAY);
    bool current = job_current(job), shown = false;
    if (current && rc == JDR_OK) {
        shown = present(job->target == pixels[0] ? 0 : 1, true);
        if (shown) {
            mode = "image";
            image_width = width;
            image_height = height;
            image_scale = jpeg ? (1 << scale) : 1;
        }
    }
    if (current && !shown)
        mode = job->old_mode;
    xSemaphoreGive(display_lock);
    if (!current)
        return failure("cancelled", "A newer display command replaced this image");
    if (rc != JDR_OK)
        return failure("invalid_image", "Image decoding failed; use baseline JPEG");
    if (!shown)
        return failure("display_error", "Framebuffer swap did not complete");
    cJSON *result = success(), *payload = cJSON_GetObjectItemCaseSensitive(result, "payload");
    cJSON_AddStringToObject(payload, "format", jpeg ? "jpeg" : "rgb565");
    cJSON_AddNumberToObject(payload, "bytes", length);
    cJSON_AddNumberToObject(payload, "ms", ms);
    printf("MUSE DISPLAY_IMAGE_DRAWN format=%s width=%d height=%d bytes=%u\r\n",
           jpeg ? "jpeg" : "rgb565", width, height, (unsigned)length);
    return result;
}
static void fetch_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        image_job_t *job = pending_job;
        pending_job = NULL;
        if (!job)
            continue;
        uint8_t *data = NULL;
        size_t length = 0;
        int64_t start = esp_timer_get_time();
        int rc = muse_download_image(job->url, &data, &length);
        const char *error_code = rc == MUSE_IMAGE_LIMIT      ? "image_too_large"
                                 : rc == MUSE_IMAGE_HEADERS  ? "http_headers_invalid"
                                 : rc == MUSE_IMAGE_ENCODING ? "http_encoding_unsupported"
                                 : rc == MUSE_IMAGE_TIMEOUT  ? "download_timeout"
                                                             : "download_failed";
        const char *message =
            rc == MUSE_IMAGE_LIMIT     ? "Image download exceeds 2 MiB; use a smaller baseline JPEG"
            : rc == MUSE_IMAGE_HEADERS ? "HTTP response header is invalid or too large"
            : rc == MUSE_IMAGE_ENCODING ? "Image server returned an unsupported HTTP encoding"
            : rc == MUSE_IMAGE_STATUS   ? "Could not read an HTTP response status line"
            : rc == MUSE_IMAGE_CONNECT  ? "Could not establish the image connection"
            : rc == MUSE_IMAGE_TIMEOUT  ? "Image download exceeded its time limit"
                                        : "Image download failed";
        cJSON *result =
            rc ? failure(error_code, message)
               : render_download(job, data, length, (esp_timer_get_time() - start) / 1000);
        if (rc)
            printf("MUSE IMAGE_FETCH_FAILED code=%d category=%s\r\n", rc, error_code);
        else if (result && !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "ok"))) {
            cJSON *error = cJSON_GetObjectItemCaseSensitive(result, "error"),
                  *code = cJSON_GetObjectItemCaseSensitive(error, "code");
            printf("MUSE IMAGE_DECODE_FAILED category=%s\r\n",
                   cJSON_IsString(code) ? code->valuestring : "unknown");
        }
        free(data);
        xSemaphoreTake(display_lock, portMAX_DELAY);
        if (image_scene == job->scene)
            image_scene = 0;
        xSemaphoreGive(display_lock);
        if (job->session)
            muse_noise_queue_result(job->session, job->id, result);
        else {
            printf("MUSE DISPLAY_JOB_RESULT ok=%d\r\n",
                   cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "ok")));
            cJSON_Delete(result);
        }
        mbedtls_platform_zeroize(job, sizeof(*job));
        free(job);
        xSemaphoreGive(fetch_gate);
    }
}
void muse_display_init(void)
{
    display_lock = xSemaphoreCreateMutex();
    fetch_gate = xSemaphoreCreateBinary();
    if (!display_lock || !fetch_gate)
        return;
    xSemaphoreGive(fetch_gate);
    rectangle(pixels[0], 0, 0, W, H, 0x081321);
    int rc = muse_board_display_init(pixels[0], frame_cycle);
    if (rc) {
        printf("MUSE DISPLAY_INIT_FAILED %d\r\n", rc);
        return;
    }
    int64_t deadline = esp_timer_get_time() + 300000;
    while (refresh_frames < 2 && esp_timer_get_time() < deadline)
        vTaskDelay(pdMS_TO_TICKS(2));
    if (refresh_frames < 2) {
        printf("MUSE DISPLAY_INIT_FAILED no_frame_completion\r\n");
        return;
    }
    ready = true;
    fetch_task_handle =
        xTaskCreateStatic(fetch_task, "muse_image", 8192, NULL, 5, fetch_stack, &fetch_tcb);
    TaskHandle_t ui = xTaskCreateStatic(ui_task, "muse_display", 3072, NULL, 3, ui_stack, &ui_tcb);
    configASSERT(fetch_task_handle && ui);
    printf("MUSE DISPLAY_READY panel=%s width=%d height=%d framebuffer=rgb565_le "
           "raw_input=rgb565_be\r\n",
           muse_board_display_name(), W, H);
}
cJSON *muse_display_command(const char *command, cJSON *params, const char *request_id,
                            uint32_t generation)
{
    if (!ready)
        return failure("no_display", "Display is not ready");
    if (!strcmp(command, "display.status"))
        return success();
    xSemaphoreTake(display_lock, portMAX_DELAY);
    bool pairing = pairing_confirmation;
    xSemaphoreGive(display_lock);
    if (pairing)
        return failure("pairing_busy",
                       "Confirm pairing using the BOOT button before changing the screen");
    if (!strcmp(command, "display.draw_url")) {
        cJSON *url = cJSON_GetObjectItemCaseSensitive(params, "url"),
              *row = cJSON_GetObjectItemCaseSensitive(params, "row");
        int y = row ? row->valueint : -1;
        if (!muse_media_https_url(cJSON_GetStringValue(url)) ||
            (row && (!cJSON_IsNumber(row) || row->valuedouble != row->valueint)) || y < -1 ||
            y >= H)
            return failure("invalid_params", "A valid HTTPS URL and row -1..599 are required");
        if (generation && (!request_id || strlen(request_id) > 127))
            return failure("invalid_params", "Request id is too long");
        if (xSemaphoreTake(fetch_gate, 0) != pdTRUE)
            return failure("busy", "An image download is already running");
        image_job_t *job = calloc(1, sizeof(*job));
        if (!job) {
            xSemaphoreGive(fetch_gate);
            return failure("out_of_memory", "Image job allocation failed");
        }
        strcpy(job->url, url->valuestring);
        if (request_id)
            snprintf(job->id, sizeof(job->id), "%s", request_id);
        job->row = y;
        job->session = generation;
        xSemaphoreTake(display_lock, portMAX_DELAY);
        if (pairing_confirmation) {
            xSemaphoreGive(display_lock);
            free(job);
            xSemaphoreGive(fetch_gate);
            return failure("pairing_busy",
                           "Confirm pairing using the BOOT button before changing the screen");
        }
        job->scene = ++scene_generation;
        image_scene = job->scene;
        xSemaphoreGive(display_lock);
        cJSON *accepted = cJSON_CreateObject();
        if (!accepted || !cJSON_AddBoolToObject(accepted, "_async", true)) {
            cJSON_Delete(accepted);
            free(job);
            xSemaphoreGive(fetch_gate);
            return failure("out_of_memory", "Could not allocate async result");
        }
        pending_job = job;
        xTaskNotifyGive(fetch_task_handle);
        return accepted;
    }
    uint32_t color;
    if (!color_param(params, "color", !strcmp(command, "display.clear") ? 0 : 0xffffff, &color))
        return failure("invalid_params", "Color must be #RRGGBB");
    cJSON *value = cJSON_GetObjectItemCaseSensitive(params, "text");
    if (!strcmp(command, "display.show_text") &&
        (!cJSON_IsString(value) || !value->valuestring || strlen(value->valuestring) > 2048))
        return failure("invalid_params", "Text must be a UTF-8 string of at most 2048 bytes");
    if (strcmp(command, "display.show_animation") && strcmp(command, "display.clear") &&
        strcmp(command, "display.show_text") && strcmp(command, "display.test_pattern"))
        return failure("unsupported_command", "Unknown display command");
    xSemaphoreTake(display_lock, portMAX_DELAY);
    if (pairing_confirmation) {
        xSemaphoreGive(display_lock);
        return failure("pairing_busy",
                       "Confirm pairing using the BOOT button before changing the screen");
    }
    scene_generation++;
    unsigned next = front ^ 1;
    const char *next_mode = "animation";
    if (!strcmp(command, "display.show_text")) {
        next_mode = "text";
        rectangle(pixels[next], 0, 0, W, H, 0x081321);
        text(pixels[next], 32, 32, value->valuestring, 2, color, H - 24);
    } else if (!strcmp(command, "display.clear")) {
        next_mode = "clear";
        rectangle(pixels[next], 0, 0, W, H, color);
    } else if (!strcmp(command, "display.test_pattern")) {
        next_mode = "test";
        const uint32_t colors[] = {0xff0000, 0x00ff00, 0x0000ff, 0xffff00,
                                   0x00ffff, 0xff00ff, 0xffffff, 0x000000};
        const char *labels[] = {"RED",  "GREEN",   "BLUE",  "YELLOW",
                                "CYAN", "MAGENTA", "WHITE", "BLACK"};
        for (unsigned i = 0; i < 8; i++) {
            rectangle(pixels[next], i * 128, 0, 128, H, colors[i]);
            text(pixels[next], i * 128 + 8, 550, labels[i], 2,
                 (i == 2 || i == 7) ? 0xffffff : 0x000000, H);
        }
    } else
        dashboard(pixels[next], 0);
    bool shown = present(next, true);
    if (shown)
        mode = next_mode;
    xSemaphoreGive(display_lock);
    if (!shown)
        return failure("display_error", "Framebuffer swap did not complete");
    return success();
}

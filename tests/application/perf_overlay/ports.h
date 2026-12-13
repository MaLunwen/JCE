/* Typed boundaries for the complete private overlay owner, not a renderer. */
#ifndef JCE_TEST_PERF_OVERLAY_PORTS_H
#define JCE_TEST_PERF_OVERLAY_PORTS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "os/core/jce_machine_hud_stats.h"

#ifndef JCE_PLATFORM_WEB
#define JCE_PLATFORM_WEB 0
#endif
#define JCE_VERSION_STR "fixture"

typedef struct JceRenderer { unsigned fixture; } JceRenderer;
typedef struct JceFont { unsigned fixture; } JceFont;
typedef struct JceWindow {
    uint32_t width, height, points, point_height;
} JceWindow;

uint64_t jce_time_perf_counter(void);
double jce_time_perf_to_ms(uint64_t start, uint64_t end);
uint32_t jce_rgba(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha);
void jce_draw_filled_rect(const JceRenderer *renderer, float x, float y,
                          float width, float height, uint32_t color);
void jce_draw_polyline(const JceRenderer *renderer, const float *xy,
                       int count, uint32_t color);
const char *jce_renderer_get_gpu_name(const JceRenderer *renderer);
const char *jce_renderer_get_backend_name(const JceRenderer *renderer);
JceFont *jce_font_open_mem_ex(const void *bytes, size_t count, const char *label,
                             float size, const uint32_t *extra, int extra_count);
void jce_text_draw_scaled(const JceRenderer *renderer, JceFont *font,
                          float x, float y, float scale,
                          const char *text, uint32_t color);
void jce_text_measure(const JceFont *font, const char *text,
                      float *width, float *height);
void jce_window_get_size(JceWindow *window, uint32_t *width, uint32_t *height);
void jce_window_get_point_size(const JceWindow *window, uint32_t *width,
                              uint32_t *height);

#if JCE_PLATFORM_WEB
/* Emscripten supplies these bodies in a real Web build. Their exact JS bodies
 * have a separate browser/JS test; these ports observe the C bridge arguments. */
#define EM_JS(result, name, arguments, ...) result name arguments
size_t emscripten_get_heap_size(void);
#endif
#endif

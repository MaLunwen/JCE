/* SDL's real event queue drives the same callback adapter used by Engine.
 * Event payloads are injected. No desktop/window-manager gesture is simulated. */
#include "os/platform/jce_window_internal.h"
#include <stdio.h>
#include <jce/os/core/jce_allocator.h>
#include <stddef.h>
#include <string.h>

/* This same fixture runs independently after an Editor build, including when
 * the build intentionally excluded the repository's test frameworks. */
static unsigned failures;
#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
        return; \
    } \
} while (0)

static bool equal_text(const char *a, const char *b)
{
    return a == b || (a && b && strcmp(a, b) == 0);
}

static void test_existing_event_layout_and_tags(void)
{
    CHECK(sizeof(JceEvent) == 68);
    CHECK(offsetof(JceEvent, key) == 4);
    CHECK(offsetof(JceEvent, text) == 4);
    CHECK(offsetof(JceEvent, drop) == 4);
    CHECK(JCE_EVENT_OTHER == 14);
    CHECK(jce_event_drop_data(NULL) == NULL);
}

typedef struct DropCase {
    SDL_EventType sdl;
    JceEventType tag;
    uint32_t window;
    float x, y;
    const char *input, *expected;
} DropCase;

typedef struct DropObservation {
    const DropCase *item;
    unsigned calls;
} DropObservation;

static void observe_drop(const JceEvent *event, void *user)
{
    DropObservation *observation = user;
    const DropCase *item = observation->item;
    ++observation->calls;
    CHECK(event->type == item->tag);
    CHECK(event->drop.window_id == item->window);
    CHECK(event->drop.x == (item->tag == JCE_EVENT_DROP_BEGIN ? 0 : item->x));
    CHECK(event->drop.y == (item->tag == JCE_EVENT_DROP_BEGIN ? 0 : item->y));
    CHECK(equal_text(item->expected, jce_event_drop_data(event)));
}

static void test_queue_preserves_gesture_order_window_points_and_payload_kinds(void)
{
    const char *path = "/dir with spaces/\xe5\x9b\xbd\xe8\xaf\xad/model.glb";
    const DropCase items[] = {
        {SDL_EVENT_DROP_BEGIN, JCE_EVENT_DROP_BEGIN, 4, 99, 98, "unused", NULL},
        {SDL_EVENT_DROP_POSITION, JCE_EVENT_DROP_POSITION, 4, -1.5f, 15.25f, "unused", NULL},
        {SDL_EVENT_DROP_FILE, JCE_EVENT_DROP_FILE, 4, 40.5f, 30.25f, path, path},
        {SDL_EVENT_DROP_FILE, JCE_EVENT_DROP_FILE, 4, 40.5f, 30.25f, "/b/c.png", "/b/c.png"},
        {SDL_EVENT_DROP_TEXT, JCE_EVENT_DROP_TEXT, 5, 2, 3, "literal.file", "literal.file"},
        {SDL_EVENT_DROP_COMPLETE, JCE_EVENT_DROP_COMPLETE, 4, 40.5f, 30.25f, "unused", NULL},
        {SDL_EVENT_DROP_FILE, JCE_EVENT_DROP_FILE, 0, 0, 0, NULL, NULL},
        {SDL_EVENT_DROP_TEXT, JCE_EVENT_DROP_TEXT, 4, 0, 0, "", ""},
    };
    const size_t count = sizeof items / sizeof *items;
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    for (size_t i = 0; i < count; ++i) {
        SDL_Event raw = {0};
        raw.type = items[i].sdl;
        raw.drop.windowID = items[i].window;
        raw.drop.x = items[i].x;
        raw.drop.y = items[i].y;
        raw.drop.data = items[i].input;
        CHECK(SDL_PushEvent(&raw));
    }
    for (size_t i = 0; i < count; ++i) {
        SDL_Event next;
        CHECK(SDL_PeepEvents(&next, 1, SDL_GETEVENT, SDL_EVENT_DROP_FILE,
                                               SDL_EVENT_DROP_POSITION) == 1);
        DropObservation observation = {&items[i], 0};
        jce_window_dispatch_sdl_drop(&next, observe_drop, &observation);
        CHECK(observation.calls == 1);
    }
}

typedef struct NestedDrop {
    char source[4096];
    char retained[4096];
    const char *outer;
    unsigned calls;
} NestedDrop;

static void observe_nested(const JceEvent *event, void *user)
{
    NestedDrop *drop = user;
    ++drop->calls;
    CHECK(event->type == JCE_EVENT_DROP_TEXT);
    CHECK(equal_text("nested", jce_event_drop_data(event)));
    CHECK(equal_text(drop->retained, drop->outer));
}

static void observe_outer(const JceEvent *event, void *user)
{
    NestedDrop *drop = user;
    const char *data = jce_event_drop_data(event);
    ++drop->calls;
    CHECK(data != NULL);
    CHECK(equal_text(drop->source, data));
    memcpy(drop->retained, data, sizeof drop->retained);
    memset(drop->source, 0, sizeof drop->source);
    drop->outer = data;
    SDL_Event next = {0};
    next.type = SDL_EVENT_DROP_TEXT;
    next.drop.data = "nested";
    jce_window_dispatch_sdl_drop(&next, observe_nested, drop);
    CHECK(equal_text(drop->retained, jce_event_drop_data(event)));
    drop->outer = NULL;
}

static void test_long_path_survives_source_reuse_and_nested_dispatch(void)
{
    NestedDrop drop = {0};
    memset(drop.source, 'a', sizeof drop.source - 1);
    SDL_Event raw = {0};
    raw.type = SDL_EVENT_DROP_FILE;
    raw.drop.data = drop.source;
    JceAllocTrack before, after;
    const bool tracked = jce_alloc_track_snapshot(&before);
    jce_window_dispatch_sdl_drop(&raw, observe_outer, &drop);
    if (tracked) {
        CHECK(jce_alloc_track_snapshot(&after));
        CHECK(after.live_count == before.live_count);
        CHECK(after.live_bytes == before.live_bytes);
    }
    CHECK(drop.calls == 2);
    CHECK(strlen(drop.retained) == sizeof drop.source - 1);
}

static void count_event(const JceEvent *event, void *user)
{
    (void)event;
    ++*(unsigned *)user;
}

static void test_missing_callback_and_non_drop_passthrough(void)
{
    SDL_Event event = {0};
    unsigned calls = 0;
    event.type = SDL_EVENT_DROP_FILE;
    CHECK(jce_window_dispatch_sdl_drop(&event, NULL, &calls));
    event.type = SDL_EVENT_MOUSE_MOTION;
    CHECK(!jce_window_dispatch_sdl_drop(&event, count_event, &calls));
    CHECK(calls == 0);
}

int main(void)
{
    const struct { const char *name; void (*run)(void); } cases[] = {
        {"layout", test_existing_event_layout_and_tags},
        {"queue", test_queue_preserves_gesture_order_window_points_and_payload_kinds},
        {"lifetime", test_long_path_survives_source_reuse_and_nested_dispatch},
        {"motion", test_missing_callback_and_non_drop_passthrough},
    };
    unsigned failed_cases = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const unsigned before = failures;
        cases[i].run();
        SDL_Quit();
        if (before != failures) ++failed_cases;
        printf("%s %s\n", cases[i].name, before == failures ? "PASS" : "FAIL");
    }
    return (int)failed_cases;
}

/* Runtime's independent nonblocking text-store transport. No filesystem IO. */
#include "jce_rt_script_store.h"
#include "jce_rt_internal.h"
#include <jce/application/jce_host_store.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_json.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define STORE_ENVELOPE_BYTES 128u

static const char *store_status_name(JceHostStoreStatus status)
{
    switch (status) {
    case JCE_HOST_STORE_OK: return "accepted";
    case JCE_HOST_STORE_INVALID_ARGUMENT: return "invalid_argument";
    case JCE_HOST_STORE_BUSY: return "busy";
    case JCE_HOST_STORE_UNAVAILABLE: return "unavailable";
    case JCE_HOST_STORE_NO_MEMORY: return "no_memory";
    case JCE_HOST_STORE_LIMIT: return "limit";
    case JCE_HOST_STORE_IO_ERROR: return "io_error";
    case JCE_HOST_STORE_TIMED_OUT: return "timed_out";
    case JCE_HOST_STORE_CLEANUP_REQUIRED: return "cleanup_required";
    case JCE_HOST_STORE_WRONG_THREAD: return "wrong_thread";
    default: return "unavailable";
    }
}

static const char *text_status_name(JcePlatformTextStatus status)
{
    switch (status) {
    case JCE_PLATFORM_TEXT_OK: return "ok";
    case JCE_PLATFORM_TEXT_NOT_FOUND: return "not_found";
    case JCE_PLATFORM_TEXT_EXISTS: return "exists";
    case JCE_PLATFORM_TEXT_UNAVAILABLE: return "unavailable";
    case JCE_PLATFORM_TEXT_INVALID_ARGUMENT: return "invalid_argument";
    case JCE_PLATFORM_TEXT_TOO_LARGE: return "too_large";
    case JCE_PLATFORM_TEXT_INVALID_TEXT: return "invalid_text";
    case JCE_PLATFORM_TEXT_IO_ERROR: return "io_error";
    case JCE_PLATFORM_TEXT_NO_MEMORY: return "no_memory";
    default: return "unavailable";
    }
}

/* VM adapters refuse embedded NUL using actual lengths. Native C callers owe
 * valid C strings; this bound avoids an unlimited scan of a large VM string. */
static bool bounded_string_size(const char *text, size_t limit, size_t *out)
{
    if (!text) return false;
    for (size_t i = 0; i <= limit; ++i) {
        if (!text[i]) { *out = i; return true; }
    }
    return false;
}

static JceHostStoreRequest parse_request(const char *text)
{
    if (!text) return 0;
    uint64_t id = 0;
    for (size_t i = 0; i < 16u; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (!c) return 0;
        uint64_t digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10u;
        else return 0;
        id = (id << 4u) | digit;
    }
    return text[16] == '\0' ? id : 0;
}

static char *admission_envelope(char *out, JceHostStoreStatus status,
                                JceHostStoreRequest request)
{
    /* Only fixed literals and a fixed-width integer enter this buffer. It was
     * allocated BEFORE submission; no allocation failure hides accepted IO. */
    if (status == JCE_HOST_STORE_OK)
        (void)snprintf(out, STORE_ENVELOPE_BYTES,
            "{\"status\":\"accepted\",\"request\":\"%016" PRIx64 "\"}", request);
    else
        (void)snprintf(out, STORE_ENVELOPE_BYTES,
            "{\"status\":\"%s\",\"request\":null}", store_status_name(status));
    return out;
}

bool rt_script_store_available(void *user)
{
    JceRuntime *rt = user;
    return rt && rt->host_store;
}

char *rt_script_store_read(void *user, const char *key)
{
    char *out = jce_malloc(STORE_ENVELOPE_BYTES);
    if (!out) return NULL;
    JceRuntime *rt = user;
    JceHostStoreRequest request = 0;
    size_t key_size = 0;
    JceHostStoreStatus status = JCE_HOST_STORE_UNAVAILABLE;
    if (rt && rt->host_store) {
        status = JCE_HOST_STORE_INVALID_ARGUMENT;
        if (bounded_string_size(key, JCE_PLATFORM_TEXT_KEY_MAX_BYTES, &key_size))
            status = jce_host_store_read(rt->host_store, key, key_size, &request);
    }
    return admission_envelope(out, status, request);
}

char *rt_script_store_write(void *user, const char *key, const char *text,
                            bool create_new)
{
    char *out = jce_malloc(STORE_ENVELOPE_BYTES);
    if (!out) return NULL;
    JceRuntime *rt = user;
    JceHostStoreRequest request = 0;
    size_t key_size = 0, text_size = 0;
    JceHostStoreStatus status = JCE_HOST_STORE_UNAVAILABLE;
    if (rt && rt->host_store) {
        status = JCE_HOST_STORE_INVALID_ARGUMENT;
        if (bounded_string_size(key, JCE_PLATFORM_TEXT_KEY_MAX_BYTES, &key_size)
            && bounded_string_size(text, JCE_PLATFORM_TEXT_MAX_BYTES, &text_size))
            status = jce_host_store_write(rt->host_store, key, key_size, text,
                text_size, create_new ? JCE_PLATFORM_TEXT_CREATE_NEW
                                      : JCE_PLATFORM_TEXT_REPLACE, &request);
    }
    return admission_envelope(out, status, request);
}

char *rt_script_store_poll(void *user, const char *request)
{
    JceRuntime *rt = user;
    JceHostStoreRequest token = parse_request(request);
    JcePlatformTextStatus result = JCE_PLATFORM_TEXT_UNAVAILABLE;
    const char *text = NULL;
    size_t text_size = 0;
    JceHostStoreRequestOutcome outcome = JCE_HOST_STORE_REQUEST_INVALID;
    if (rt && rt->host_store && token)
        outcome = jce_host_store_poll(rt->host_store, token, &result, &text, &text_size);
    const char *status = "invalid";
    if (outcome == JCE_HOST_STORE_REQUEST_PENDING) status = "pending";
    else if (outcome == JCE_HOST_STORE_REQUEST_COMPLETED) status = "completed";
    else if (outcome == JCE_HOST_STORE_REQUEST_CANCELLED) status = "cancelled";

    /* JSON quoting belongs to the existing Core implementation. Core read
     * results have an extra NUL; retain exact declared bytes before encoding.
     * Escaping can exceed the raw1MiB cap. This result remains pollable if any
     * allocation below fails. A write/non-OK result carries text:null. */
    JceJson *node = NULL;
    char *quoted = NULL;
    if (outcome == JCE_HOST_STORE_REQUEST_COMPLETED && result == JCE_PLATFORM_TEXT_OK && text) {
        if (text_size > JCE_PLATFORM_TEXT_MAX_BYTES || text[text_size] != '\0'
            || memchr(text, '\0', text_size)) return NULL;
        node = jce_json_string(text);
        if (!node) return NULL;
        quoted = jce_json_print(node, false);
        jce_json_free(node);
        if (!quoted) return NULL;
    }
    size_t quoted_size = quoted ? strlen(quoted) : 4u;
    size_t capacity = quoted_size + STORE_ENVELOPE_BYTES;
    char *out = jce_malloc(capacity);
    if (out) {
        if (outcome == JCE_HOST_STORE_REQUEST_COMPLETED)
            (void)snprintf(out, capacity,
                "{\"status\":\"%s\",\"result\":\"%s\",\"text\":%s}",
                status, text_status_name(result), quoted ? quoted : "null");
        else
            (void)snprintf(out, capacity,
                "{\"status\":\"%s\",\"result\":null,\"text\":null}", status);
    }
    jce_json_free_string(quoted);
    return out;
}

bool rt_script_store_cancel(void *user, const char *request)
{
    JceRuntime *rt = user;
    JceHostStoreRequest token = parse_request(request);
    return rt && rt->host_store && token
        && jce_host_store_cancel(rt->host_store, token);
}

bool rt_script_store_release(void *user, const char *request)
{
    JceRuntime *rt = user;
    JceHostStoreRequest token = parse_request(request);
    return rt && rt->host_store && token
        && jce_host_store_release(rt->host_store, token);
}

void rt_script_store_text_free(void *user, char *text)
{
    (void)user;
    jce_free(text);
}

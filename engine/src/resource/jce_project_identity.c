#include <jce/resource/jce_project_identity.h>
#include <jce/os/core/jce_json.h>
#include <stdbool.h>
#include <string.h>

static bool identity_bytes_valid(const char *id, size_t size)
{
    bool nonzero = false;
    if (!id || size != JCE_PROJECT_IDENTITY_HEX_BYTES) return false;
    for (size_t i = 0; i < size; ++i) {
        const unsigned char c = (unsigned char)id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
        if (c != '0') nonzero = true;
    }
    return nonzero;
}

/* The JSON facade exposes decoded strings as C strings. Reject bytes it could
 * otherwise truncate before calling the existing strict parser. This is the
 * same active-escape admission used by project save, not another JSON parser. */
static bool identity_json_bytes_admitted(const char *json, size_t size)
{
    if (memchr(json, '\0', size)) return false;
    for (size_t i = 0; i < size; ++i) {
        if (json[i] != '\\') continue;
        if (size - i >= 6u && !memcmp(json + i, "\\u0000", 6u))
            return false;
        if (i + 1u < size) ++i;
    }
    return true;
}

JceProjectIdentityStatus JCE_CALL jce_project_identity_parse_json(
    const char *json, size_t json_size, char *out, size_t capacity)
{
    JceProjectIdentityStatus status = JCE_PROJECT_IDENTITY_INVALID;
    JceJson *root = NULL;
    const JceJson *identity = NULL;
    char copy[JCE_PROJECT_IDENTITY_CAPACITY];
    if (!out || capacity < JCE_PROJECT_IDENTITY_CAPACITY || !json ||
        !json_size || json_size > JCE_PROJECT_IDENTITY_JSON_MAX_BYTES)
        goto done;
    if (!identity_json_bytes_admitted(json, json_size)) goto done;
    root = jce_json_parse_strict(json, json_size);
    if (!jce_json_is_object(root)) goto done;
    for (JceJson *node = jce_json_first_child(root); node;
         node = jce_json_next_sibling(node)) {
        const char *key = jce_json_member_key(node);
        if (!key || strcmp(key, "project_id")) continue;
        if (identity) goto done;
        identity = node;
    }
    if (!identity) {
        status = JCE_PROJECT_IDENTITY_ABSENT;
        goto done;
    }
    if (!jce_json_is_string(identity)) goto done;
    {
        const char *value = jce_json_string_value(identity, NULL);
        size_t length = 0;
        if (!value) goto done;
        while (length < JCE_PROJECT_IDENTITY_CAPACITY && value[length]) ++length;
        if (!identity_bytes_valid(value, length)) goto done;
        memcpy(copy, value, JCE_PROJECT_IDENTITY_HEX_BYTES);
        copy[JCE_PROJECT_IDENTITY_HEX_BYTES] = '\0';
    }
    status = JCE_PROJECT_IDENTITY_VALID;
done:
    jce_json_free(root);
    /* Publish only after decoding and retirement: overlapping input/output
     * cannot corrupt parsing, including when a refusal clears the output. */
    if (out && capacity) {
        if (status == JCE_PROJECT_IDENTITY_VALID)
            memcpy(out, copy, sizeof copy);
        else out[0] = '\0';
    }
    return status;
}

JceProjectIdentityStatus JCE_CALL jce_project_identity_compare(
    const char *first, size_t first_size,
    const char *second, size_t second_size)
{
    const bool first_absent = !first && !first_size;
    const bool second_absent = !second && !second_size;
    if ((!first_absent && !identity_bytes_valid(first, first_size)) ||
        (!second_absent && !identity_bytes_valid(second, second_size)))
        return JCE_PROJECT_IDENTITY_INVALID;
    if (first_absent || second_absent) return JCE_PROJECT_IDENTITY_ABSENT;
    return memcmp(first, second, JCE_PROJECT_IDENTITY_HEX_BYTES) == 0
        ? JCE_PROJECT_IDENTITY_VALID : JCE_PROJECT_IDENTITY_CONFLICT;
}

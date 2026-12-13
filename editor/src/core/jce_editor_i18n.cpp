/*
 * jce_editor_i18n.cpp  Internationalisation implementation.
 *
 * Parses the JSON string tables under the PAK i18n directory.
 *
 * The set of locales is *discovered* at startup by walking the PAK
 * archive for i18n/<code>.json or i18n/preview/<code>.json. Adding a new
 * translation therefore needs no code change at all — drop the JSON
 * into editor/resources/assets/i18n/, rebuild (CMake GLOB picks it up
 * and packs it into the editor PAK), and the locale appears in the
 * language picker automatically.
 *
 * Convention:
 *   - filename stem == ISO-ish locale code (``en``, ``zh_cn``, ``ko`` …)
 *   - optional ``"_meta.nativeName"`` key supplies the picker label
 *     in its own language; missing values fall back to uppercased code.
 *   - ``en`` is mandatory and is always index 0 (universal fallback).
 */

#include "jce_editor_i18n.h"

#include "jce_editor_alloc.h"
#include "../text/jce_editor_arabic_label.h"

#include <initializer_list>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include <jce/os/core/jce_json.h>
#include <jce/os/core/jce_log.h>
#include <jce/resource/jce_pak_loader.h>
}

#define LOG_TAG       "i18n"
#define MAX_STRINGS   16384
#define MAX_KEY_LEN   128
#define MAX_EXPAND_LEN 8192
#define MAX_EXPAND_DEPTH 6
#define EXPAND_RING_SIZE 8
#define MAX_CODE_LEN  16
#define MAX_NATIVE_LEN 64
#define I18N_DIR_PREFIX "i18n/"
#define I18N_PREVIEW_PREFIX "i18n/preview/"
#define I18N_FILE_SUFFIX ".json"
#define I18N_META_KEY "_meta.nativeName"
/* The catalog stores only admitted strings and an index sized for the
 * locale's actual entry count. One allocation owns all three regions. */
struct I18nEntry {
    uint32_t key;
    uint32_t value;
};

struct I18nTable {
    I18nEntry *entries;
    uint16_t *index;
    char *strings;
    uint32_t index_mask;
    uint32_t count;
};

static uint32_t i18n_key_hash(const char *key)
{
    uint32_t h = 2166136261u;               /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *)key; *p; ++p)
        h = (h ^ *p) * 16777619u;
    return h;
}

/* Reverse insertion preserves the first value for duplicate keys. */
static void i18n_table_index(I18nTable *table, uint32_t count)
{
    for (uint32_t i = count; i > 0; --i) {
        const char *key = table->strings + table->entries[i - 1].key;
        uint32_t h = i18n_key_hash(key) & table->index_mask;
        while (table->index[h] &&
               strcmp(table->strings + table->entries[table->index[h] - 1].key, key) != 0)
            h = (h + 1) & table->index_mask;
        table->index[h] = (uint16_t)i;
    }
}

struct LocaleSlot {
    char code[MAX_CODE_LEN];
    char native_name[MAX_NATIVE_LEN];
    char fallback_code[MAX_CODE_LEN];
    JceLocale fallback;
    bool preview;
    int coverage;
    char path[MAX_CODE_LEN + sizeof(I18N_PREVIEW_PREFIX) + sizeof(I18N_FILE_SUFFIX)];
    I18nTable table;
};

/* ── State ─────────────────────────────────────────────────────────── */

static struct {
    LocaleSlot            slots[JCE_MAX_LOCALES];
    int                   count;
    JceLocale             active;
    bool                  initialized;
} s_i18n;

static char s_expand_ring[EXPAND_RING_SIZE][MAX_EXPAND_LEN];
static int  s_expand_ring_index;

namespace {
template<size_t InlineCapacity>
struct TextScratch {
    char local[InlineCapacity];
    char *expanded;
    size_t capacity;
    size_t size;

    char *data() { return expanded ? expanded : local; }
    void clear() { size = 0; data()[0] = 0; }
    void release() {
        if (expanded) ED_FREE(expanded);
        expanded = nullptr;
        capacity = 0;
        clear();
    }
    bool append(const char *bytes, size_t n) {
        if (n > SIZE_MAX - size - 1) return false;
        const size_t needed = size + n + 1;
        const size_t current = expanded ? capacity : InlineCapacity;
        if (needed > current) {
            const size_t reserve = current <= SIZE_MAX / 2 && current * 2 > needed
                                 ? current * 2 : needed;
            const bool was_local = !expanded;
            char *p = static_cast<char *>(ED_REALLOC(expanded, reserve));
            if (!p) return false;
            if (was_local) memcpy(p, local, size);
            expanded = p;
            capacity = reserve;
        }
        memcpy(data() + size, bytes, n);
        size += n;
        data()[size] = 0;
        return true;
    }
};

constexpr unsigned LABEL_ID_RING = 16;
constexpr unsigned COMBO_RING = 8;
TextScratch<192> s_label_id_ring[LABEL_ID_RING] = {};
TextScratch<1024> s_combo_ring[COMBO_RING] = {};
unsigned s_label_id_idx = 0;
unsigned s_combo_idx = 0;
}

/* ── JSON parser ──────────────────────────────────────────────────── */

static uint32_t pack_string(char *strings, uint32_t *offset, const char *text)
{
    const uint32_t start = *offset;
    const size_t bytes = strlen(text) + 1;
    memcpy(strings + start, text, bytes);
    *offset += (uint32_t)bytes;
    return start;
}

static bool i18n_is_metadata_key(const char *key)
{
    return strncmp(key, "_meta.", sizeof("_meta.") - 1) == 0;
}

static void parse_locale(const char *json, LocaleSlot *slot)
{
    JceJson *root = jce_json_parse(json, 0);
    if (!root || !jce_json_is_object(root)) {
        jce_json_free(root);
        return;
    }

    uint32_t count = 0;
    uint32_t metadata_count = 0;
    int overflow = 0;
    uint64_t bytes = 0;
    bool has_native_name = false;
    for (JceJson *item = jce_json_first_child(root); item;
         item = jce_json_next_sibling(item)) {
        const char *key = jce_json_member_key(item);
        if (count >= MAX_STRINGS) ++overflow;
        if (!key || !jce_json_is_string(item)) continue;

        const char *value = jce_json_string_value(item, "");
        if (!has_native_name && strcmp(key, I18N_META_KEY) == 0) {
            snprintf(slot->native_name, sizeof(slot->native_name), "%s", value);
            has_native_name = true;
        }
        if (!slot->fallback_code[0] && strcmp(key, "_meta.fallback") == 0 &&
            strlen(value) < sizeof(slot->fallback_code))
            snprintf(slot->fallback_code, sizeof(slot->fallback_code), "%s", value);
        if (count >= MAX_STRINGS) continue;
        if (i18n_is_metadata_key(key)) ++metadata_count;
        bytes += (uint64_t)strlen(key) + strlen(value) + 2;
        ++count;
    }
    if (overflow > 0)
        LOG_WARN(LOG_TAG, "i18n table overflow: %d keys dropped (raise MAX_STRINGS)", overflow);

    if (count) {
        uint32_t capacity = 1;
        while (capacity < count * 2) capacity *= 2;
        const size_t index_bytes = capacity * sizeof(uint16_t);
        const uint64_t allocation = count * sizeof(I18nEntry) + index_bytes + bytes;
        if (allocation > UINT32_MAX) {
            LOG_WARN(LOG_TAG, "catalog is too large for 32-bit string offsets: %s", slot->path);
            jce_json_free(root);
            return;
        }
        auto *entries = (I18nEntry *)ED_MALLOC((size_t)allocation);
        if (entries) {
            auto *index = (uint16_t *)(entries + count);
            char *strings = (char *)(index + capacity);
            memset(index, 0, index_bytes);

            uint32_t i = 0;
            uint32_t offset = 0;
            for (JceJson *item = jce_json_first_child(root); item && i < count;
                 item = jce_json_next_sibling(item)) {
                const char *key = jce_json_member_key(item);
                if (!key || !jce_json_is_string(item)) continue;
                entries[i].key = pack_string(strings, &offset, key);
                entries[i].value = pack_string(strings, &offset,
                    jce_json_string_value(item, ""));
                ++i;
            }
            slot->table = {entries, index, strings, capacity - 1, count};
            i18n_table_index(&slot->table, count);
            LOG_DEBUG(LOG_TAG, "loaded %s (UI keys=%u, metadata fields=%u)",
                     slot->path, count - metadata_count, metadata_count);
        }
    }
    jce_json_free(root);
}

static const char *lookup_in_table(const I18nTable *table, const char *key, uint32_t hash)
{
    if (!table || !table->index) return nullptr;

    uint32_t h = hash & table->index_mask;
    while (table->index[h]) {
        const I18nEntry &entry = table->entries[table->index[h] - 1];
        if (strcmp(table->strings + entry.key, key) == 0)
            return table->strings + entry.value;
        h = (h + 1) & table->index_mask;
    }
    return nullptr;
}

static bool locale_in_range(JceLocale locale)
{
    return locale >= 0 && locale < s_i18n.count;
}

static const I18nTable *locale_table(JceLocale locale)
{
    return locale_in_range(locale) ? &s_i18n.slots[locale].table : nullptr;
}

static const char *lookup_raw_value(JceLocale locale, const char *key, bool *out_found)
{
    if (out_found) *out_found = false;
    if (!key) return "";

    const uint32_t hash = i18n_key_hash(key);
    const char *value = lookup_in_table(locale_table(locale), key, hash);
    if (!value && locale_in_range(locale) && s_i18n.slots[locale].fallback != JCE_LOCALE_EN)
        value = lookup_in_table(locale_table(s_i18n.slots[locale].fallback), key, hash);
    if (!value && locale != JCE_LOCALE_EN)
        value = lookup_in_table(locale_table(JCE_LOCALE_EN), key, hash);
    if (value && out_found) *out_found = true;
    return value ? value : key;
}

/* Each substitution writes straight into the caller's buffer, so nested
   substitutions do not reserve a second expansion buffer on the stack. */
static bool append_text(char *dst, size_t cap, size_t &pos, const char *text, size_t length)
{
    const size_t space = cap - pos - 1;
    size_t bytes = length < space ? length : space;
    if (bytes < length) {
        while (bytes && ((unsigned char)text[bytes] & 0xc0) == 0x80) --bytes;
    }
    memcpy(dst + pos, text, bytes);
    pos += bytes;
    return bytes == length;
}

static bool expand_into(JceLocale locale, const char *src, char *dst, size_t cap, size_t &pos, int depth)
{
    while (*src) {
        const char *open = strchr(src, '{');
        if (!open) return append_text(dst, cap, pos, src, strlen(src));
        if (!append_text(dst, cap, pos, src, (size_t)(open - src))) return false;
        const char *end = strchr(open + 1, '}');
        if (!end) return append_text(dst, cap, pos, open, strlen(open));

        const size_t n = (size_t)(end - open - 1);
        bool found = false;
        const char *replacement = nullptr;
        if (n && n < MAX_KEY_LEN && depth < MAX_EXPAND_DEPTH) {
            char key[MAX_KEY_LEN];
            memcpy(key, open + 1, n);
            key[n] = '\0';
            replacement = lookup_raw_value(locale, key, &found);
        }
        if (found) {
            if (!expand_into(locale, replacement, dst, cap, pos, depth + 1)) return false;
        } else if (!append_text(dst, cap, pos, open, n + 2)) {
            return false;
        }
        src = end + 1;
    }
    return true;
}

static void expand_placeholders(JceLocale locale, const char *src, char *dst, size_t cap)
{
    size_t pos = 0;
    expand_into(locale, src, dst, cap, pos, 0);
    dst[pos] = '\0';
}

/* ── Locale discovery (PAK scan) ────────────────────────────────────── */

/* Match direct JSON files in one of the two editor catalog directories. */
static bool match_locale_path(const char *path, const char *prefix, char out_code[MAX_CODE_LEN])
{
    if (!path) return false;
    const size_t prefix_len = strlen(prefix);
    if (strncmp(path, prefix, prefix_len) != 0) return false;
    const char *stem = path + prefix_len;
    /* Reject nested paths like i18n/sub/foo.json — locales live flat. */
    if (strchr(stem, '/') || strchr(stem, '\\')) return false;
    size_t n = strlen(stem);
    const size_t suffix_len = sizeof(I18N_FILE_SUFFIX) - 1;
    if (n <= suffix_len) return false;
    if (strcmp(stem + n - suffix_len, I18N_FILE_SUFFIX) != 0) return false;
    size_t stem_len = n - suffix_len;
    if (stem_len == 0 || stem_len >= MAX_CODE_LEN) return false;
    for (size_t i = 0; i < stem_len; i++) {
        char c = stem[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                  || c == '_' || c == '-';
        if (!ok) return false;
    }
    memcpy(out_code, stem, stem_len);
    out_code[stem_len] = '\0';
    return true;
}

static char locale_char(char c)
{
    if (c == '-') return '_';
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static bool same_code(const char *a, const char *b)
{
    while (*a && *b && locale_char(*a) == locale_char(*b)) { ++a; ++b; }
    return *a == *b;
}

static int find_slot_by_code(const char *code)
{
    for (int i = 0; i < s_i18n.count; i++) {
        if (same_code(s_i18n.slots[i].code, code)) return i;
    }
    return -1;
}

/* Read locale metadata and fall back to the uppercased code for its name. */
static void resolve_locale(const JcePakArchive *pak, LocaleSlot *slot)
{
    slot->native_name[0] = '\0';

    if (pak) {
        const JcePakAsset *asset = jce_pak_find(pak, slot->path);
        if (asset && asset->original_size < SIZE_MAX) {
            char *buf = (char *)ED_MALLOC((size_t)asset->original_size + 1);
            if (buf) {
                size_t n = jce_pak_decompress(asset, buf, (size_t)asset->original_size);
                if (n > 0) {
                    buf[n] = '\0';
                    parse_locale(buf, slot);
                }
                ED_FREE(buf);
            }
        }
    }

    if (slot->native_name[0] == '\0') {
        /* English is special: most files omit _meta.nativeName, but the
           historical label is "English". */
        if (strcmp(slot->code, "en") == 0) {
            strncpy(slot->native_name, "English", sizeof(slot->native_name) - 1);
            slot->native_name[sizeof(slot->native_name) - 1] = '\0';
        } else {
            size_t i = 0;
            for (; slot->code[i] && i + 1 < sizeof(slot->native_name); i++)
                slot->native_name[i] = (char)toupper((unsigned char)slot->code[i]);
            slot->native_name[i] = '\0';
        }
    }
}

static int compare_slots(const void *a, const void *b)
{
    const LocaleSlot *sa = (const LocaleSlot *)a;
    const LocaleSlot *sb = (const LocaleSlot *)b;
    return strcmp(sa->code, sb->code);
}

static void discover_locales(const JcePakArchive *pak)
{
    /* Reserve the fallback even when an oversized PAK lists English last. */
    s_i18n.count = 1;
    strcpy(s_i18n.slots[0].code, "en");
    strcpy(s_i18n.slots[0].path, "i18n/en.json");
    if (!pak) return;

    const uint32_t n = jce_pak_count(pak);
    int skipped = 0;
    /* Full catalogs win name collisions and capacity slots, regardless of
       the archive's hash order. en.json always occupies the first slot. */
    for (const char *prefix : {I18N_DIR_PREFIX, I18N_PREVIEW_PREFIX}) {
        const bool preview = strcmp(prefix, I18N_PREVIEW_PREFIX) == 0;
        for (uint32_t i = 0; i < n; ++i) {
            const JcePakAsset *asset = jce_pak_get(pak, i);
            char code[MAX_CODE_LEN];
            if (!asset || !match_locale_path(asset->path, prefix, code)) continue;
            if (find_slot_by_code(code) >= 0) continue;
            if (s_i18n.count == JCE_MAX_LOCALES) {
                ++skipped;
                continue;
            }

            LocaleSlot &slot = s_i18n.slots[s_i18n.count++];
            snprintf(slot.code, sizeof(slot.code), "%s", code);
            snprintf(slot.path, sizeof(slot.path), "%s", asset->path);
            slot.preview = preview;
        }
    }
    if (skipped)
        LOG_WARN(LOG_TAG, "locale limit %d: %d additional catalogs skipped", JCE_MAX_LOCALES, skipped);
    if (s_i18n.count > 2)
        qsort(s_i18n.slots + 1, (size_t)s_i18n.count - 1, sizeof(LocaleSlot), compare_slots);
}

/* ── Public API ────────────────────────────────────────────────────── */

const char *jce_editor_i18n_locale_code(JceLocale locale)
{
    if (!locale_in_range(locale)) return "en";
    return s_i18n.slots[locale].code;
}

JceLocale jce_editor_i18n_locale_from_code(const char *code)
{
    if (!code) return JCE_LOCALE_EN;
    const int exact = find_slot_by_code(code);
    if (exact >= 0) return exact;

    /* Some settings use BCP 47 tags, others use SDL-style underscores. */
    char tag[64];
    const size_t length = strlen(code);
    if (length == 0 || length >= sizeof(tag)) return JCE_LOCALE_EN;
    for (size_t i = 0; i <= length; ++i) {
        const char c = locale_char(code[i]);
        if (c && c != '_' && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9'))
            return JCE_LOCALE_EN;
        tag[i] = c;
    }

    /* Script/region choices where simply stripping the region would select
       the wrong installed translation. Preserve explicit Hant/Hans. */
    char *rest = strchr(tag, '_');
    if (rest) {
        *rest++ = '\0';
        const char *script = "";
        const char *region = "";
        for (char *part = rest; part && *part; ) {
            char *next = strchr(part, '_');
            if (next) *next++ = '\0';
            const size_t n = strlen(part);
            if (n <= 1) break; // extension or private-use sequence
            if (n == 4 && !*script) script = part;
            if ((n == 2 || (n == 3 && part[0] >= '0' && part[0] <= '9')) && !*region)
                region = part;
            part = next;
        }
        /* A regional entry can still match a tag with a script or extension,
           for example pt-BR-u-nu-latn. Chinese script takes precedence. */
        if (*region && !(strcmp(tag, "zh") == 0 && *script)) {
            char candidate[64];
            const int n = snprintf(candidate, sizeof(candidate), "%s_%s", tag, region);
            if (n >= 0 && (size_t)n < sizeof(candidate)) {
                const int regional = find_slot_by_code(candidate);
                if (regional >= 0) return regional;
            }
        }
        if (strcmp(tag, "zh") == 0) {
            const bool traditional = *script ? strcmp(script, "hant") == 0 :
                strcmp(region, "hk") == 0 || strcmp(region, "mo") == 0 || strcmp(region, "tw") == 0;
            const int zh = find_slot_by_code(traditional ? "zh_tw" : "zh_cn");
            if (zh >= 0) return zh;
        }
        if (strcmp(tag, "es") == 0 && strlen(region) == 2) {
            static const char *const latam_regions[] = {
                "ar", "bo", "cl", "co", "cr", "cu", "do", "ec", "gt", "hn", "mx",
                "ni", "pa", "pe", "pr", "py", "sv", "us", "uy", "ve"
            };
            for (const char *r : latam_regions) {
                if (strcmp(region, r) == 0) {
                    const int latam = find_slot_by_code("es_419");
                    if (latam >= 0) return latam;
                    break;
                }
            }
        }
        const int base = find_slot_by_code(tag);
        if (base >= 0) return base;
    }
    const char *alias = nullptr;
    if (strcmp(tag, "nb") == 0) alias = "no";
    else if (strcmp(tag, "zh") == 0) alias = "zh_cn";
    else if (strcmp(tag, "pt") == 0) alias = "pt_br";
    if (alias) {
        const int match = find_slot_by_code(alias);
        if (match >= 0) return match;
    }
    return JCE_LOCALE_EN;
}

const char *jce_editor_i18n_locale_native_name(JceLocale locale)
{
    if (!locale_in_range(locale)) return "English";
    return s_i18n.slots[locale].native_name;
}

int jce_editor_i18n_locale_preview_percent(JceLocale locale)
{
    if (!locale_in_range(locale) || !s_i18n.slots[locale].preview) return -1;
    return s_i18n.slots[locale].coverage;
}

bool jce_editor_i18n_init(const JcePakArchive *pak)
{
    jce_editor_i18n_shutdown();
    s_i18n.active = JCE_LOCALE_EN;

    discover_locales(pak);

    if (!pak || !jce_pak_find(pak, s_i18n.slots[0].path))
        LOG_WARN(LOG_TAG, "no en.json found in editor PAK; falling back to keys");
    for (int i = 0; i < s_i18n.count; ++i)
        resolve_locale(pak, &s_i18n.slots[i]);

    /* One direct parent, then English. The chain is bounded even if a
       third-party pair of catalogs declares a cycle. */
    for (int i = 1; i < s_i18n.count; ++i) {
        LocaleSlot &slot = s_i18n.slots[i];
        if (!slot.fallback_code[0]) {
            const size_t length = strcspn(slot.code, "-_");
            if (slot.code[length])
                snprintf(slot.fallback_code, sizeof(slot.fallback_code), "%.*s",
                         (int)length, slot.code);
        }
        const int parent = find_slot_by_code(slot.fallback_code);
        slot.fallback = parent >= 0 && parent != i ? parent : JCE_LOCALE_EN;
    }

    const I18nTable &english = s_i18n.slots[JCE_LOCALE_EN].table;
    for (int i = 1; i < s_i18n.count; ++i) {
        LocaleSlot &slot = s_i18n.slots[i];
        if (!slot.preview) continue;
        unsigned total = 0, translated = 0;
        for (uint32_t j = 0; j < english.count; ++j) {
            const char *key = english.strings + english.entries[j].key;
            if (i18n_is_metadata_key(key)) continue;
            ++total;
            const char *value = lookup_in_table(&slot.table, key, i18n_key_hash(key));
            if (value && *value) ++translated;
        }
        slot.coverage = total ? (int)(100u * translated / total) : 0;
    }
    LOG_INFO(LOG_TAG, "discovered %d locale(s)", s_i18n.count);
    s_i18n.initialized = true;
    return true;
}

void jce_editor_i18n_shutdown(void)
{
    for (int i = 0; i < s_i18n.count; ++i)
        ED_FREE(s_i18n.slots[i].table.entries);
    memset(&s_i18n, 0, sizeof(s_i18n));
    s_expand_ring_index = 0;
    for (auto &slot : s_label_id_ring) slot.release();
    for (auto &slot : s_combo_ring) slot.release();
    s_label_id_idx = 0;
    s_combo_idx = 0;
}

void jce_editor_i18n_set_locale(JceLocale locale)
{
    if (!locale_in_range(locale)) return;
    s_i18n.active = locale;
}

JceLocale jce_editor_i18n_get_locale(void)
{
    return s_i18n.active;
}

const char *jce_editor_i18n(const char *key)
{
    if (!s_i18n.initialized || !key) return key ? key : "";

    bool found = false;
    const char *raw = lookup_raw_value(s_i18n.active, key, &found);
    if (!strchr(raw, '{'))
        return raw;

    char *expanded = s_expand_ring[s_expand_ring_index % EXPAND_RING_SIZE];
    s_expand_ring_index = (s_expand_ring_index + 1) % EXPAND_RING_SIZE;
    expand_placeholders(s_i18n.active, raw, expanded, MAX_EXPAND_LEN);
    return expanded;
}

const char *jce_editor_i18n_or(const char *key, const char *fallback)
{
    if (!s_i18n.initialized || !key) return fallback ? fallback : "";
    bool found = false;
    const char *raw = lookup_raw_value(s_i18n.active, key, &found);
    if (!found) return fallback ? fallback : key;
    if (!strchr(raw, '{'))
        return raw;
    char *expanded = s_expand_ring[s_expand_ring_index % EXPAND_RING_SIZE];
    s_expand_ring_index = (s_expand_ring_index + 1) % EXPAND_RING_SIZE;
    expand_placeholders(s_i18n.active, raw, expanded, MAX_EXPAND_LEN);
    return expanded;
}

const char *jce_editor_i18n_lookup_locale(JceLocale locale, const char *key)
{
    if (!s_i18n.initialized || !key) return nullptr;
    return lookup_in_table(locale_table(locale), key, i18n_key_hash(key));
}

static char search_ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool search_starts_with(const char *text, const char *query)
{
    while (*query && *text && search_ascii_lower(*text) == search_ascii_lower(*query)) {
        ++text;
        ++query;
    }
    return !*query;
}

static bool search_contains(const char *text, const char *query)
{
    if (!text) return false;
    for (const char *start = text; *start; ++start) {
        if (search_starts_with(start, query)) return true;
    }
    return false;
}

static bool search_key_matches(const char *key, const char *query)
{
    if (!key) return false;
    const char *separator = strrchr(key, '.');
    const char *leaf = separator ? separator + 1 : key;
    if (search_contains(leaf, query)) return true;

    const char *query_separator = strrchr(query, '.');
    if (!query_separator || !query_separator[1]) return false;
    const size_t prefix = (size_t)(query_separator + 1 - query);
    /* Match only if the qualified query reaches the key's leaf. */
    return (size_t)(leaf - key) >= prefix && search_starts_with(leaf - prefix, query);
}

static bool search_label_matches(JceLocale locale, const char *label, const char *query)
{
    if (!label) return false;
    if (search_contains(label, query)) return true;
    if (!strchr(label, '{')) return false;
    char expanded[MAX_EXPAND_LEN];
    expand_placeholders(locale, label, expanded, sizeof(expanded));
    return search_contains(expanded, query);
}

bool jce_editor_i18n_search_match(const char *key, const char *fallback, const char *query,
                                 JceLocale *matched_locale)
{
    if (matched_locale) *matched_locale = JCE_LOCALE_INVALID;
    if (!query || !*query || search_key_matches(key, query) || search_contains(fallback, query))
        return true;
    if (!s_i18n.initialized || !key) return false;

    const uint32_t hash = i18n_key_hash(key);
    const JceLocale active = s_i18n.active;
    const char *label = lookup_in_table(locale_table(active), key, hash);
    if (search_label_matches(active, label, query)) {
        if (matched_locale) *matched_locale = active;
        return true;
    }
    for (JceLocale locale = 0; locale < s_i18n.count; ++locale) {
        if (locale == active) continue;
        label = lookup_in_table(locale_table(locale), key, hash);
        if (search_label_matches(locale, label, query)) {
            if (matched_locale) *matched_locale = locale;
            return true;
        }
    }
    return false;
}

int jce_editor_i18n_locale_count(void)
{
    return s_i18n.count;
}

/* The API supports multiple outstanding labels within one UI submission.
 * The common case fits in the local buffers. A long translation grows the
 * individual slot on demand; later frames reuse its capacity. */
const char *jce_editor_i18n_text(const char *key, const char *fallback)
{
    const char *logical = jce_editor_i18n_or(key, fallback);
    // printf directives must reach the formatter in logical order.
    if (strchr(logical, '%')) return logical;
    char shaped[256];
    const char *display = jce_editor_text::arabic_short_label(logical, shaped, sizeof(shaped));
    if (display == logical) return logical;

    auto &buffer = s_label_id_ring[s_label_id_idx++ % LABEL_ID_RING];
    buffer.clear();
    return buffer.append(display, strlen(display)) ? buffer.data() : logical;
}

const char *jce_editor_i18n_id(const char *key, const char *id_suffix)
{
    auto &buffer = s_label_id_ring[s_label_id_idx++ % LABEL_ID_RING];
    buffer.clear();
    char shaped[256];
    const char *label = jce_editor_text::arabic_short_label(jce_editor_i18n(key), shaped, sizeof(shaped));
    if (!buffer.append(label, strlen(label))) return key ? key : "";

    const bool has_key = key && *key;
    const bool has_suffix = id_suffix && *id_suffix;
    if (has_key || has_suffix) {
        if (!buffer.append("###", 3) ||
            (has_suffix && !buffer.append(id_suffix, strlen(id_suffix))) ||
            (has_suffix && has_key && !buffer.append(".", 1)) ||
            (has_key && !buffer.append(key, strlen(key))))
            return has_key ? key : id_suffix;
    }
    return buffer.data();
}

const char *jce_editor_i18n_combo(const char *const *keys, int count)
{
    if (!keys || count <= 0) return "\0";
    auto &buffer = s_combo_ring[s_combo_idx++ % COMBO_RING];
    buffer.clear();
    for (int i = 0; i < count; ++i) {
        char shaped[256];
        const char *item = jce_editor_text::arabic_short_label(jce_editor_i18n(keys[i]), shaped, sizeof(shaped));
        /* append includes the item's terminator. The buffer supplies one
         * further terminator for ImGui's double-NUL list. */
        if (!buffer.append(item, strlen(item) + 1)) return "\0";
    }
    return buffer.data();
}

/*
 * jce_path.c  Implementation of the cross-platform path-string utilities
 * declared in jce/os/core/jce_path.h.
 *
 * String-only operations: no syscalls. normalize snapshots rare forward
 * overlap through the JCE allocator; ordinary/in-place/backward paths do not
 * allocate.
 * Canonical separator is '/'; '\\' is accepted on read.
 */

#include "jce/os/core/jce_path.h"
#include <jce/os/core/jce_alloc.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static bool s_empty(const char *s) { return !s || !*s; }

static bool s_is_sep(char c) { return c == '/' || c == '\\'; }

/* Find offset of last separator in `path`; returns SIZE_MAX if none. */
static size_t s_last_sep(const char *path)
{
    size_t last = (size_t)-1;
    for (size_t i = 0; path[i]; ++i) {
        if (s_is_sep(path[i])) last = i;
    }
    return last;
}

/* Find offset of last '.' that comes after the last separator.
   Returns SIZE_MAX if no extension. */
static size_t s_ext_dot(const char *path)
{
    size_t last_sep = s_last_sep(path);
    size_t last_dot = (size_t)-1;
    for (size_t i = (last_sep == (size_t)-1) ? 0 : last_sep + 1; path[i]; ++i) {
        if (path[i] == '.') last_dot = i;
    }
    /* "." and ".." are not extensions. */
    if (last_dot == (size_t)-1) return (size_t)-1;
    size_t base_start = (last_sep == (size_t)-1) ? 0 : last_sep + 1;
    if (last_dot == base_start) return (size_t)-1; /* leading dot */
    return last_dot;
}

static bool s_copy_n(char *out, size_t out_size, const char *src, size_t n)
{
    if (!out || out_size == 0) return false;
    if (n + 1 > out_size) { out[0] = '\0'; return false; }
    if (n > 0) memmove(out, src, n);
    out[n] = '\0';
    return true;
}

/* ------------------------------------------------------------------ */
/* Canonical form                                                     */
/* ------------------------------------------------------------------ */

bool jce_path_to_canonical(char *out, size_t out_size, const char *path)
{
    if (!out || out_size == 0) return false;
    if (!path) { out[0] = '\0'; return true; }
    size_t n = strlen(path);
    if (n + 1 > out_size) { out[0] = '\0'; return false; }
    for (size_t i = 0; i < n; ++i) {
        char c = path[i];
        out[i] = (c == '\\') ? '/' : c;
    }
    out[n] = '\0';
    return true;
}

void jce_path_canonicalise_inplace(char *s)
{
    if (!s) return;
    for (char *c = s; *c; ++c)
        if (*c == '\\') *c = '/';
}

bool jce_path_is_canonical(const char *path)
{
    if (!path) return true;
    for (size_t i = 0; path[i]; ++i) {
        if (path[i] == '\\') return false;
    }
    return true;
}

bool jce_path_is_absolute(const char *path)
{
    if (s_empty(path)) return false;
    if (s_is_sep(path[0])) return true;
    /* C: and C:file are drive-relative, not rooted absolute paths. */
    if (((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && s_is_sep(path[2]))
        return true;
    return false;
}

/* ------------------------------------------------------------------ */
/* Asset keys                                                         */
/* ------------------------------------------------------------------ */

/* Layout markers, in priority order.  Anything after one of these is
 * already the PAK key. */
static const char *const s_asset_markers[] = {
    "resources/assets/", "resources/_cooked/", NULL
};

/* Fallback: a path that does not carry a marker but does pass through a
 * known top-level asset folder.  The key starts AT the folder name, so the
 * leading '/' is skipped (see the `p + 1` below). */
static const char *const s_asset_tops[] = {
    "/models/", "/scenes/", "/shaders/", "/fonts/",
    "/i18n/", "/audio/", "/prefabs/", "/anim/",
    "/textures/", NULL
};

const char *jce_path_asset_key(const char *path, char *buf, size_t buf_size)
{
    if (!path || !buf || buf_size == 0) return NULL;

    /* Canonicalise into the caller's buffer.  Using the shared converter
     * rather than an open-coded '\\'->'/' loop is the point of this helper:
     * it also does the overflow check, which the hand-rolled copies in the
     * glTF loader and the scene deserialiser each had to repeat. */
    if (!jce_path_to_canonical(buf, buf_size, path)) return NULL;

    for (int mi = 0; s_asset_markers[mi]; mi++) {
        const char *p = strstr(buf, s_asset_markers[mi]);
        if (p) {
            const char *rel = p + strlen(s_asset_markers[mi]);
            return rel[0] ? rel : NULL;
        }
    }
    for (int ti = 0; s_asset_tops[ti]; ti++) {
        const char *p = strstr(buf, s_asset_tops[ti]);
        if (p) {
            const char *rel = p + 1;   /* skip the leading '/' */
            return rel[0] ? rel : NULL;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Decomposition                                                      */
/* ------------------------------------------------------------------ */

/* ALIASING.  Every function below reads `path` to completion BEFORE the first
 * write to `out`, because the header promises the two may be the same buffer
 * and all four used to open with `out[0] = '\0';`.  Under an aliased call that
 * truncated the INPUT, so the very next line saw an empty path: parent and
 * extension returned false, and basename and stem returned TRUE with an empty
 * result -- a success code carrying nothing.
 *
 * It had a live victim.  resolve_project_root_path()
 * (editor/src/dialogs/jce_dialog_project.cpp) does
 *
 *     if (jce_fs_host_exists_file(current))
 *         jce_path_parent(current, sizeof(current), current);
 *
 * to step from a picked FILE up to its directory, and then walks upward
 * looking for jce_project.json.  With `current` blanked, the walk loop
 * (`while (current[0] != '\0')`) never ran once and the dialog reported that a
 * real project was not a project -- whenever the user picked the project BY
 * ITS FILE rather than by its folder.
 *
 * s_copy_n uses memmove, so the forward-overlapping copies (basename, stem and
 * extension all copy from inside `path`) are defined. */

bool jce_path_parent(char *out, size_t out_size, const char *path)
{
    if (!out || out_size == 0) return false;
    if (s_empty(path)) { out[0] = '\0'; return false; }
    const size_t last = s_last_sep(path);
    if (last == (size_t)-1) { out[0] = '\0'; return false; }
    /* Preserve root: "/" or "C:/" */
    if (last == 0) return s_copy_n(out, out_size, path, 1);
    return s_copy_n(out, out_size, path, last);
}

bool jce_path_basename(char *out, size_t out_size, const char *path)
{
    if (!out || out_size == 0) return false;
    if (s_empty(path)) { out[0] = '\0'; return true; }
    const size_t last = s_last_sep(path);
    const char *base = (last == (size_t)-1) ? path : path + last + 1;
    return s_copy_n(out, out_size, base, strlen(base));
}

bool jce_path_stem(char *out, size_t out_size, const char *path)
{
    if (!out || out_size == 0) return false;
    if (s_empty(path)) { out[0] = '\0'; return true; }
    const size_t last_sep = s_last_sep(path);
    const size_t base_start = (last_sep == (size_t)-1) ? 0 : last_sep + 1;
    const size_t dot = s_ext_dot(path);
    size_t end = (dot == (size_t)-1) ? strlen(path) : dot;
    if (end < base_start) end = base_start;
    return s_copy_n(out, out_size, path + base_start, end - base_start);
}

bool jce_path_extension(char *out, size_t out_size, const char *path)
{
    if (!out || out_size == 0) return false;
    if (s_empty(path)) { out[0] = '\0'; return false; }
    const size_t dot = s_ext_dot(path);
    if (dot == (size_t)-1) { out[0] = '\0'; return false; }
    return s_copy_n(out, out_size, path + dot, strlen(path + dot));
}

/* ------------------------------------------------------------------ */
/* Composition                                                        */
/* ------------------------------------------------------------------ */

bool jce_path_join(char *out, size_t out_size, const char *a, const char *b)
{
    if (!out || out_size == 0) return false;
    out[0] = '\0';
    bool ea = s_empty(a), eb = s_empty(b);
    if (ea && eb) return true;
    if (ea) return jce_path_to_canonical(out, out_size, b);
    if (eb) return jce_path_to_canonical(out, out_size, a);

    /* If b is absolute, it replaces a entirely. */
    if (jce_path_is_absolute(b))
        return jce_path_to_canonical(out, out_size, b);

    size_t na = strlen(a);
    size_t nb = strlen(b);

    /* Drop trailing sep from a; drop leading sep from b. */
    while (na > 0 && s_is_sep(a[na - 1])) --na;
    size_t b_off = 0;
    while (b[b_off] && s_is_sep(b[b_off])) ++b_off;
    nb -= b_off;

    if (na + 1 + nb + 1 > out_size) return false;
    for (size_t i = 0; i < na; ++i) out[i] = (a[i] == '\\') ? '/' : a[i];
    out[na] = '/';
    for (size_t i = 0; i < nb; ++i) {
        char c = b[b_off + i];
        out[na + 1 + i] = (c == '\\') ? '/' : c;
    }
    out[na + 1 + nb] = '\0';
    return true;
}

bool jce_path_replace_extension(char *out, size_t out_size,
                                const char *path, const char *ext)
{
    if (!out || out_size == 0) return false;
    out[0] = '\0';
    if (s_empty(path)) return false;

    size_t dot = s_ext_dot(path);
    size_t base_len = (dot == (size_t)-1) ? strlen(path) : dot;

    bool need_dot = false;
    size_t ext_len = 0;
    if (!s_empty(ext)) {
        if (ext[0] != '.') need_dot = true;
        ext_len = strlen(ext);
    }

    size_t total = base_len + (need_dot ? 1 : 0) + ext_len;
    if (total + 1 > out_size) return false;

    /* Use memmove since out and path may alias. */
    memmove(out, path, base_len);
    /* Canonicalize separators in the kept prefix. */
    for (size_t i = 0; i < base_len; ++i) if (out[i] == '\\') out[i] = '/';

    size_t off = base_len;
    if (need_dot) out[off++] = '.';
    if (ext_len) memmove(out + off, ext, ext_len);
    out[total] = '\0';
    return true;
}

static bool s_path_normalize(char *out, size_t out_size, const char *path,
                             size_t native_root)
{
    if (!out || out_size == 0) return false;
    if (s_empty(path)) { out[0] = '\0'; return true; }

    /* Normalization only contracts its input. In-place and backward overlap
     * can stream safely; forward overlap must preserve future source bytes. */
    char *source_copy = NULL;
    const size_t input_len = strlen(path);
    const uintptr_t output_address = (uintptr_t)(void *)out;
    const uintptr_t input_address = (uintptr_t)(const void *)path;
    if (output_address > input_address &&
        output_address - input_address <= input_len) {
        if (input_len == SIZE_MAX) return false;
        source_copy = (char *)jce_malloc(input_len + 1);
        if (!source_copy) return false; /* Borrowed input is still intact. */
        if (!s_copy_n(source_copy, input_len + 1, path, input_len)) {
            jce_free(source_copy);
            return false;
        }
        path = source_copy;
    }
    bool succeeded = false;

    /* A qualified native root is protected as one prefix. Ordinary normalize
     * retains its existing cross-platform drive/absolute-prefix conventions. */
    size_t prefix = native_root;
    bool absolute = native_root != 0;
    if (!native_root) {
        if (((path[0] >= 'A' && path[0] <= 'Z') ||
             (path[0] >= 'a' && path[0] <= 'z')) &&
            path[1] == ':') {
            prefix = 2;
            absolute = true;
        }
        if (s_is_sep(path[prefix])) {
            ++prefix;
            absolute = true;
        }
    }

    size_t out_len = 0;
    if (prefix >= out_size) goto cleanup;
    for (size_t i = 0; i < prefix; ++i)
        out[out_len++] = (path[i] == '\\') ? '/' : path[i];
    const size_t seg_start = out_len;

    size_t i = prefix;
    while (path[i]) {
        while (path[i] && s_is_sep(path[i])) ++i;
        if (!path[i]) break;
        const size_t start = i;
        while (path[i] && !s_is_sep(path[i])) ++i;
        const size_t seg_len = i - start;

        if (seg_len == 1 && path[start] == '.') continue;
        if (seg_len == 2 && path[start] == '.' && path[start + 1] == '.') {
            /* Inspect only already-written bytes. No depth cap or second
             * segment registry is needed, and every ordinary segment pops once. */
            size_t last = out_len;
            while (last > seg_start && !s_is_sep(out[last - 1])) --last;
            const size_t last_len = out_len - last;
            const bool last_is_parent = last_len == 2 &&
                                       out[last] == '.' && out[last + 1] == '.';
            if (out_len > seg_start && !last_is_parent) {
                out_len = last > seg_start ? last - 1 : seg_start;
                continue;
            }
            if (absolute) goto cleanup;
            /* Relative leading '..' remains a parent; it cannot cancel '..'. */
        }

        if (out_len > seg_start ||
            (native_root && !s_is_sep(out[out_len - 1]))) {
            if (out_len + 1 >= out_size) goto cleanup;
            out[out_len++] = '/';
        }
        if (seg_len >= out_size - out_len) goto cleanup;
        for (size_t k = 0; k < seg_len; ++k)
            out[out_len + k] = (path[start + k] == '\\') ? '/' : path[start + k];
        out_len += seg_len;
    }

    if (out_len == 0) {
        if (out_size < 2) goto cleanup;
        out[out_len++] = absolute ? '/' : '.';
    }
    out[out_len] = '\0';
    succeeded = true;
cleanup:
    if (!succeeded && native_root) out[0] = '\0';
    if (source_copy) jce_free(source_copy);
    return succeeded;
}

bool jce_path_normalize(char *out, size_t out_size, const char *path)
{
    return s_path_normalize(out, out_size, path, 0);
}

#if JCE_PLATFORM_WINDOWS
/* UNC qualification only: segment reduction remains with s_path_normalize. */
static bool s_host_root_component(const char *component, size_t length)
{
    if (!length || (length == 1 && component[0] == '.') ||
        (length == 2 && component[0] == '.' && component[1] == '.'))
        return false;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)component[i];
        if (c < 32 || c == ':' || c == '?' || c == '*' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            return false;
    }
    return true;
}
#endif

bool jce_path_normalize_host_absolute(char *out, size_t out_size,
                                      const char *path)
{
    if (!out || !out_size) return false;
    size_t root = 0;
    if (!jce_path_is_absolute(path)) goto invalid;
#if JCE_PLATFORM_WINDOWS
    if (((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':') {
        root = 3; /* is_absolute already required the drive root separator. */
    } else {
        if (!s_is_sep(path[0]) || !s_is_sep(path[1])) goto invalid;
        size_t server_end = 2;
        while (path[server_end] && !s_is_sep(path[server_end])) ++server_end;
        if (!s_host_root_component(path + 2, server_end - 2) ||
            !path[server_end])
            goto invalid;
        const size_t share_start = server_end + 1;
        root = share_start;
        while (path[root] && !s_is_sep(path[root])) ++root;
        if (!s_host_root_component(path + share_start, root - share_start))
            goto invalid;
    }
#else
    if (path[0] != '/') goto invalid;
    root = 1;
#endif
    return s_path_normalize(out, out_size, path, root);
invalid:
    out[0] = '\0';
    return false;
}

/* Compare two path characters for prefix matching.
 *
 * Case matters on Linux and macOS-with-a-case-sensitive-volume, and does
 * NOT matter on Windows.  A byte-exact comparison there is not merely
 * pedantic — it produces WRONG OUTPUT: Windows APIs disagree about the case
 * of the same path (drive letters especially, and a file dialog returns what
 * the user typed while GetCurrentDirectory returns what the shell recorded),
 * so "D:/Proj/Game" and "d:/proj/game" name one directory and compared byte
 * for byte share no prefix at all.
 *
 * jce_path_relative then finds no common root and fails, and its callers
 * fall back to storing the ABSOLUTE path — which is how a machine-specific
 * path ends up inside a scene file that is supposed to be portable
 * (audit C2-SCENE-ABS-PATH).
 *
 * Case folding is ASCII-only on purpose: path components here are already
 * canonicalised UTF-8, and locale-dependent folding would make the result
 * depend on the process locale, which is worse than under-folding a
 * non-ASCII name that Windows would have matched. */
static bool s_path_char_eq(char a, char b)
{
#if JCE_PLATFORM_WINDOWS
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
#endif
    return a == b;
}

bool jce_path_relative(char *out, size_t out_size,
                       const char *path, const char *base)
{
    if (!out || out_size == 0) return false;
    out[0] = '\0';
    if (s_empty(path) || s_empty(base)) return false;

    /* Normalize both inputs into temporary buffers. */
    char np[1024], nb[1024];
    if (!jce_path_normalize(np, sizeof(np), path)) return false;
    if (!jce_path_normalize(nb, sizeof(nb), base)) return false;

    /* Find the longest matching directory prefix. */
    size_t common = 0;
    size_t i = 0;
    while (np[i] && nb[i] && s_path_char_eq(np[i], nb[i])) {
        if (np[i] == '/') common = i + 1;
        ++i;
    }
    /* Whole base matches up to a '/' or end. */
    if (!nb[i] && (np[i] == '/' || !np[i])) common = i + (np[i] == '/' ? 1 : 0);

    /* Count '/' segments remaining in base after `common` -> that many "../".
     * `common` is an index into np that may also legitimately equal
     * strlen(nb)+1 when nb was fully consumed (post-loop +1 to skip the
     * separator in np).  Indexing nb with that value reads past its
     * null terminator (UB → phantom "../" prefixes), so cap to nb's
     * length here. */
    size_t nblen = strlen(nb);
    size_t cstart = (common <= nblen) ? common : nblen;
    size_t up = 0;
    for (size_t j = cstart; j < nblen; ++j) if (nb[j] == '/') ++up;
    /* If there's still un-matched text in nb past `cstart`, that's an
     * extra segment to climb out of (preserves the original semantics
     * of "++up for the leftover segment").  The cstart<nblen guard
     * makes the safety against reading past nb's terminator explicit,
     * which the old code lacked when common was set to strlen(nb)+1
     * after fully consuming nb. */
    if (cstart < nblen) ++up;

    size_t need = up * 3;                   /* "../" per up step */
    size_t tail_off = (common < strlen(np) && np[common] == '/') ? common + 1 : common;
    if (tail_off > strlen(np)) tail_off = strlen(np);
    size_t tail_len = strlen(np + tail_off);
    if (need + tail_len + 1 > out_size) return false;
    if (need == 0 && tail_len == 0) {
        out[0] = '.'; out[1] = '\0'; return true;
    }
    size_t off = 0;
    for (size_t k = 0; k < up; ++k) {
        out[off++] = '.'; out[off++] = '.'; out[off++] = '/';
    }
    if (tail_len) {
        memmove(out + off, np + tail_off, tail_len);
        off += tail_len;
    } else if (off > 0) {
        --off; /* trim trailing '/' */
    }
    out[off] = '\0';
    return true;
}

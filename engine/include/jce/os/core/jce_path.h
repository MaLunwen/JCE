/*
 * jce_path.h  Cross-platform path-string utilities.
 *
 * Pure string operations — no filesystem access.  All functions are
 * separator-agnostic on read (accept '/' or '\\') and emit '/' on
 * write (canonical form).  Buffer sizes are caller-provided; functions
 * return false if the result would not fit (NUL byte included).
 *
 * Companion to jce_filesystem.h: this header replaces std::filesystem::path
 * arithmetic for client / editor / engine code that wants to stay in C99
 * and avoid pulling in a C++20 STL dependency.
 */

#ifndef JCE_PATH_H
#define JCE_PATH_H

#include <jce/os/core/jce_defs.h>

#include <stdbool.h>
#include <stddef.h>

JCE_EXTERN_C_BEGIN

/* ------------------------------------------------------------------ */
/* Canonical form: forward slashes everywhere.                        */
/* ------------------------------------------------------------------ */

/* Convert any '\\' separators in `path` to '/' and write to `out`.
   `path` and `out` may alias.  Returns false on buffer overflow. */
JCE_API bool jce_path_to_canonical(char *out, size_t out_size,
                                   const char *path);

/* In-place form of the above: rewrite '\\' to '/' inside `s`.
 *
 * Exists because the copying form can FAIL (buffer overflow) while callers that
 * already own a mutable buffer cannot fail and should not have to check.  That
 * mismatch is why several modules hand-rolled `for (; *s; ++s) if (*s=='\\')
 * *s='/';` instead of calling jce_path_to_canonical.  NULL is a no-op. */
JCE_API void JCE_CALL jce_path_canonicalise_inplace(char *s);

/* True if `path` already uses only '/' separators. */
JCE_API bool JCE_CALL jce_path_is_canonical(const char *path);

/* True for a rooted path (POSIX '/', Windows drive plus root separator,
   or a leading path separator). Windows C: and C:file are drive-relative and
   return false. Empty / NULL is false. This is a lexical path predicate;
   callers requiring a native fully-qualified Windows path must also reject
   paths rooted on an unspecified current drive. */
JCE_API bool JCE_CALL jce_path_is_absolute(const char *path);

/* ------------------------------------------------------------------ */
/* Asset keys: host path -> PAK-relative lookup key                    */
/* ------------------------------------------------------------------ */

/* Derive the PAK-relative, forward-slash asset key from an absolute or
 * mixed-separator host path — e.g.
 *   "D:/proj/resources/assets\models\city\building-b.glb"
 *     -> "models/city/building-b.glb"
 *
 * Writes a canonicalised copy of `path` into `buf`, then returns a pointer
 * INTO `buf` at the start of the relative remainder, or NULL when no safe
 * key can be derived (unrecognised layout, empty remainder, or `buf` too
 * small).  The returned pointer is valid for as long as `buf` is.
 *
 * Recognition is by layout marker: everything after "resources/assets/" or
 * "resources/_cooked/", else everything from a known top-level asset folder
 * ("/models/", "/scenes/", ...) onward.  Deliberately a cheap string scan
 * with no allocation and no filesystem access — call it on the PAK-miss
 * path, not per frame.
 *
 * Single authority on purpose (audit: C2-DUP-KEY-DERIVE): this scan used to
 * exist as two byte-identical copies of the marker tables, in the glTF
 * loader and the scene component deserialiser.  Two copies of an asset-key
 * rule silently disagree the moment one grows a folder the other lacks, and
 * the symptom is "this asset loads from the editor but not from the PAK". */
JCE_API const char *jce_path_asset_key(const char *path,
                                       char *buf, size_t buf_size);

/* ------------------------------------------------------------------ */
/* Decomposition: parent / filename / stem / extension                */
/* ------------------------------------------------------------------ */

/* Write the parent directory of `path` into `out` (no trailing
   separator).  Returns false if path has no separator (a single
   component) or on buffer overflow.

   THE ROOT IS A FIXED POINT, not a false: "/" and "C:/" return true and
   yield themselves, which is what the implementation has always done
   ("Preserve root") and what this text used to deny.  An upward walk
   therefore terminates on `strcmp(parent, current) == 0`, not on the return
   value; both walkers in the tree already do exactly that
   (editor/src/dialogs/jce_dialog_project.cpp, editor/src/io/
   jce_editor_scene_serial.cpp).

   `path` and `out` may alias -- this holds for the whole decomposition
   family below, and it is TESTED (tests/os/core/test_jce_path.c).  It did
   not hold when it was first written here: all four cleared `out` before
   reading `path`, so an aliased call read an empty string, and the two that
   report an empty result as SUCCESS (basename, stem) hid it completely. */
JCE_API bool jce_path_parent(char *out, size_t out_size, const char *path);

/* Write the last path component (filename or directory name) into
   `out`.  Returns false on buffer overflow.  Empty path -> empty out. */
JCE_API bool jce_path_basename(char *out, size_t out_size,
                               const char *path);

/* Write the filename without its extension into `out`. */
JCE_API bool jce_path_stem(char *out, size_t out_size, const char *path);

/* Write the file extension (including the leading dot, e.g. ".png")
   into `out`.  Returns false if no extension or buffer overflow. */
JCE_API bool jce_path_extension(char *out, size_t out_size,
                                const char *path);

/* ------------------------------------------------------------------ */
/* Composition: join, replace, normalize                              */
/* ------------------------------------------------------------------ */

/* Join two path fragments with a single '/'.  Skips the separator if
   `a` ends with one or `b` starts with one.  Either may be NULL/empty
   (the other is copied verbatim).  Returns false on buffer overflow. */
JCE_API bool jce_path_join(char *out, size_t out_size,
                           const char *a, const char *b);

/* Replace the extension of `path` with `ext` (may be passed with or
   without leading dot; pass "" or NULL to strip the extension).
   `out` and `path` may alias. */
JCE_API bool jce_path_replace_extension(char *out, size_t out_size,
                                        const char *path, const char *ext);

/* Collapse "." and ".." segments and duplicate separators; emit
   canonical ('/') form.  Returns false on buffer overflow or
   underflow ('..' that would escape root).  `out` and `path` may alias.
   When out starts inside path at a higher address, a temporary JCE allocation
   preserves unread input; allocation failure returns false without overwriting
   that input. Ordinary, in-place and backward-overlap calls do not allocate. */
JCE_API bool jce_path_normalize(char *out, size_t out_size,
                                const char *path);

/** Normalize a fully qualified native host path into canonical '/' form.
 * Windows requires a drive plus root separator or a complete //server/share;
 * drive-relative/current-drive roots, device namespaces and invalid UNC roots
 * are refused. POSIX requires leading '/' and permits colons in names. Dot
 * segments and duplicate child separators follow jce_path_normalize; '..'
 * cannot remove a native root or UNC server/share. A UNC root has no trailing
 * slash, while '/' and drive roots retain theirs. The caller's output capacity
 * is the only length bound; normalization uses no filesystem/symlink lookup and
 * establishes no containment or sandbox guarantee. Thread-safe with independent
 * caller storage.
 *
 * out and path may alias, with the same allocation behavior as normalize.
 * Returns false on invalid/empty input, root underflow, insufficient capacity
 * or allocation failure. A valid nonzero output buffer is cleared on failure,
 * except forward-overlap allocation failure preserves all borrowed input bytes.
 * NULL output or zero capacity returns false without writing. */
JCE_API bool jce_path_normalize_host_absolute(char *out, size_t out_size,
                                              const char *path);

/* Make `path` relative to `base` (both should be absolute, or both
   relative to the same root).  Returns false if no common prefix or
   buffer overflow.  Output uses '/' separators. */
JCE_API bool jce_path_relative(char *out, size_t out_size,
                               const char *path, const char *base);

JCE_EXTERN_C_END

#endif /* JCE_PATH_H */

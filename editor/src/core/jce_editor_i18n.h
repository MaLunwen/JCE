/*
 * jce_editor_i18n.h  Editor internationalisation.
 *
 * Loads JSON string tables from the PAK and provides
 * a simple lookup function for translated strings.
 */

#ifndef JCE_EDITOR_I18N_H
#define JCE_EDITOR_I18N_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <jce/resource/jce_pak_loader.h>

/* Locale handle.
 *
 * The set of available locales is discovered at runtime by scanning
 * the i18n directory in the editor PAK for JSON files — there is no compile-time
 * enum any more.  A ``JceLocale`` is just an index into the locale
 * registry; valid values are ``0 .. jce_editor_i18n_locale_count()-1``.
 *
 * Index 0 is always English (``en.json``); it is the universal fallback
 * and the only locale guaranteed to exist.  Adding a new translation
 * is purely a content change: drop ``editor/resources/assets/i18n/<code>.json``
 * into the tree, rebuild, and it appears in the language picker.
 *
 * To advertise a human-readable label for the language picker the JSON
 * file may include a meta entry:
 *
 *     "_meta.nativeName": "한국어"
 *
 * Catalogs may set "_meta.fallback" to another installed code. Regional
 * codes implicitly use their base language when no parent is specified.
 * Missing values are looked up in that parent once, then in English.
 *
 * If the native name is absent, the uppercased filename stem is used (``"ko"`` -> ``"KO"``). */
typedef int JceLocale;

#define JCE_LOCALE_INVALID ((JceLocale)-1)
#define JCE_LOCALE_EN      ((JceLocale)0)

/* Hard cap on the number of installed locales.  Stack arrays sized by
   this constant remain bounded for callers that build language
   pickers without heap allocation. */
#define JCE_MAX_LOCALES    128

/* Stable identifier code for a locale (matches the JSON filename stem and
   the value persisted to JceEditorConfig.language).  Returns "en" for any
   out-of-range input so callers can use it as a safe default. */
const char *jce_editor_i18n_locale_code(JceLocale locale);

/* Match a stored code or language tag, with ASCII case and '-'/'_'
   treated equivalently. Prefer the exact installed locale, then regional
   matching (e.g. es-MX -> es_419) and the installed base language.
   Returns JCE_LOCALE_EN when the code is unknown or NULL. */
JceLocale   jce_editor_i18n_locale_from_code(const char *code);

/* Native display name of a locale (UTF-8, written in that language) for
   use in language pickers.  Returns "English" for unknown locales. */
const char *jce_editor_i18n_locale_native_name(JceLocale locale);

/* Directly supplied nonempty UI keys as a percentage of the English
   catalog for i18n/preview/<code>.json. Returns -1 for a complete-tier
   catalog or an invalid handle. A full catalog takes precedence over a
   preview of the same code. The denominator excludes _meta.* fields. */
int jce_editor_i18n_locale_preview_percent(JceLocale locale);

/* Initialize the i18n system and load all locale files from PAK. */
bool jce_editor_i18n_init(const JcePakArchive *pak);

/* Shut down and free all string tables. */
void jce_editor_i18n_shutdown(void);

/* Set the active locale. */
void jce_editor_i18n_set_locale(JceLocale locale);

/* Get the active locale. */
JceLocale jce_editor_i18n_get_locale(void);

/* Look up a translated string by key.
   Returns the key itself if not found. */
const char *jce_editor_i18n(const char *key);

/* Look up a translated string by key, returning `fallback` (not the key)
   when no translation is registered. Useful for opportunistic
   translation of strings that already have a sensible English literal
   in code (e.g. reflection field labels). */
const char *jce_editor_i18n_or(const char *key, const char *fallback);

/* Look up a translated string in a SPECIFIC locale (not the active one).
   Used for cross-locale searches such as the Inspector "Add Component"
   filter that should match queries typed in any installed language.
   Returns NULL when the key is not registered in that locale.
   The returned pointer is valid for the lifetime of the i18n system. */
const char *jce_editor_i18n_lookup_locale(JceLocale locale, const char *key);

/* Match a filter against the key leaf, a qualified key including its leaf,
   the literal fallback, or a label in any installed locale. ASCII case is
   ignored and UTF-8 text is matched byte-exactly. An empty filter accepts
   every entry. matched_locale may be NULL; it reports the actual matching
   label's locale (active first), or INVALID for non-label matches. */
bool jce_editor_i18n_search_match(const char *key, const char *fallback, const char *query,
                                 JceLocale *matched_locale);

/* Number of discovered locales. */
int jce_editor_i18n_locale_count(void);

/* Display-only text for a read-only ImGui item or tooltip. Applies the
   current label shaping to supported text. The result contains no widget ID. */
const char *jce_editor_i18n_text(const char *key, const char *fallback);

/* Format "<label>###<suffix>.<key>" for an ImGui control. The ID remains
   stable when the visible translation changes. Sixteen alternating UI-thread
   buffers accommodate long UTF-8 translations without shortening the ID. */
const char *jce_editor_i18n_id(const char *key, const char *id_suffix);

/* Build a NUL-separated combo string from i18n keys.
   Result: "<txt0>\0<txt1>\0...\0<txtN-1>\0\0" suitable for ImGui::Combo
   (immediate-mode array form). Returns a pointer into a rotating
   UI-thread buffer pool (8 slots). Slots grow to fit the complete list. */
const char *jce_editor_i18n_combo(const char *const *keys, int count);

#ifdef __cplusplus
}
#endif

#endif /* JCE_EDITOR_I18N_H */

#ifndef JCE_EDITOR_ARABIC_LABEL_H
#define JCE_EDITOR_ARABIC_LABEL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Present a short Arabic label to a left-to-right, codepoint-based widget.
 * Keep document content, user input and lookup/search strings in logical order. */
namespace jce_editor_text {

/* Arabic Presentation Forms from UnicodeData.txt (Unicode 15.0.0), indexed by the original
 * character starting at U+0621. Use standard Arabic hamza and terminal
 * alef maksura as in ICU Arabic shaping (Unicode Presentation Forms-B).
 * A zero entry has no contextual form in this repertoire. */
struct Forms { uint16_t isolated, final, initial, medial; };
inline constexpr Forms alphabet[] = {
    {0x0621, 0, 0, 0},                  /* U+0621 */
    {0xFE81, 0xFE82, 0, 0},             /* U+0622 */
    {0xFE83, 0xFE84, 0, 0},             /* U+0623 */
    {0xFE85, 0xFE86, 0, 0},             /* U+0624 */
    {0xFE87, 0xFE88, 0, 0},             /* U+0625 */
    {0xFE89, 0xFE8A, 0xFE8B, 0xFE8C},   /* U+0626 */
    {0xFE8D, 0xFE8E, 0, 0},             /* U+0627 */
    {0xFE8F, 0xFE90, 0xFE91, 0xFE92},   /* U+0628 */
    {0xFE93, 0xFE94, 0, 0},             /* U+0629 */
    {0xFE95, 0xFE96, 0xFE97, 0xFE98},   /* U+062A */
    {0xFE99, 0xFE9A, 0xFE9B, 0xFE9C},   /* U+062B */
    {0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0},   /* U+062C */
    {0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4},   /* U+062D */
    {0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8},   /* U+062E */
    {0xFEA9, 0xFEAA, 0, 0},             /* U+062F */
    {0xFEAB, 0xFEAC, 0, 0},             /* U+0630 */
    {0xFEAD, 0xFEAE, 0, 0},             /* U+0631 */
    {0xFEAF, 0xFEB0, 0, 0},             /* U+0632 */
    {0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4},   /* U+0633 */
    {0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8},   /* U+0634 */
    {0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC},   /* U+0635 */
    {0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0},   /* U+0636 */
    {0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4},   /* U+0637 */
    {0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8},   /* U+0638 */
    {0xFEC9, 0xFECA, 0xFECB, 0xFECC},   /* U+0639 */
    {0xFECD, 0xFECE, 0xFECF, 0xFED0},   /* U+063A */
    {0, 0, 0, 0},                       /* U+063B */
    {0, 0, 0, 0},                       /* U+063C */
    {0, 0, 0, 0},                       /* U+063D */
    {0, 0, 0, 0},                       /* U+063E */
    {0, 0, 0, 0},                       /* U+063F */
    {0x0640, 0x0640, 0x0640, 0x0640},   /* U+0640 */
    {0xFED1, 0xFED2, 0xFED3, 0xFED4},   /* U+0641 */
    {0xFED5, 0xFED6, 0xFED7, 0xFED8},   /* U+0642 */
    {0xFED9, 0xFEDA, 0xFEDB, 0xFEDC},   /* U+0643 */
    {0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0},   /* U+0644 */
    {0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4},   /* U+0645 */
    {0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8},   /* U+0646 */
    {0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC},   /* U+0647 */
    {0xFEED, 0xFEEE, 0, 0},             /* U+0648 */
    {0xFEEF, 0xFEF0, 0, 0},   /* U+0649 */
    {0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4},   /* U+064A */
};

inline constexpr Forms space = { ' ', 0, 0, 0 };
inline constexpr Forms lam_alef[] = {
    { 0xFEF5, 0xFEF6, 0, 0 }, /* lam + alef with madda above */
    { 0xFEF7, 0xFEF8, 0, 0 }, /* lam + alef with hamza above */
    { 0xFEF9, 0xFEFA, 0, 0 }, /* lam + alef with hamza below */
    { 0xFEFB, 0xFEFC, 0, 0 }, /* lam + alef */
};
inline const Forms *lam_alef_form(unsigned alef)
{
    switch (alef) {
    case 0x0622: return &lam_alef[0];
    case 0x0623: return &lam_alef[1];
    case 0x0625: return &lam_alef[2];
    case 0x0627: return &lam_alef[3];
    default: return nullptr;
    }
}

inline const char *arabic_word_forms(const char *logical, char *display, size_t capacity)
{
    if (!logical || !display) return logical;
    const auto *p = reinterpret_cast<const unsigned char *>(logical);
    if (*p != 0xD8 && *p != 0xD9) return logical;
    const Forms *units[64];
    size_t n = 0;
    const char *ellipsis = nullptr;
    while (*p) {
        if (n == sizeof(units) / sizeof(units[0])) return logical;
        if (*p == '.' || *p == 0xE2) {
            const char *suffix = reinterpret_cast<const char *>(p);
            if (strcmp(suffix, "...") && strcmp(suffix, "\xE2\x80\xA6")) return logical;
            ellipsis = suffix;
            break;
        }
        if (*p == ' ') {
            units[n++] = &space;
            ++p;
            continue;
        }
        if ((*p != 0xD8 && *p != 0xD9) || (p[1] & 0xC0) != 0x80) return logical;
        const unsigned cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        if (cp < 0x0621 || cp > 0x064A || !alphabet[cp - 0x0621].isolated)
            return logical;
        p += 2;
        if (n > 0 && units[n - 1] == &alphabet[0x0644 - 0x0621]) {
            if (const Forms *ligature = lam_alef_form(cp)) {
                units[n - 1] = ligature;
                continue;
            }
        }
        units[n++] = &alphabet[cp - 0x0621];
    }

    /* All strong characters accepted above are Arabic. Intervening spaces
     * resolve to the same RTL run. Choose forms using logical neighbours,
     * then emit the single run for ImGui's left-to-right glyph renderer. */
    if (capacity < 3 * n + (ellipsis ? 4 : 1)) return logical;
    char *out = display;
    if (ellipsis) {
        // A trailing neutral ellipsis appears at the visual left of this run.
        memcpy(out, ellipsis, 3);
        out += 3;
    }
    for (size_t i = n; i-- > 0;) {
        const Forms &f = *units[i];
        const bool before = i > 0 && units[i - 1]->initial && f.final;
        const bool after = i + 1 < n && f.initial && units[i + 1]->final;
        const uint16_t glyph = before ? (after ? f.medial : f.final)
                                      : (after ? f.initial : f.isolated);
        if (glyph < 0x80) {
            *out++ = static_cast<char>(glyph);
        } else if (glyph < 0x800) {
            *out++ = static_cast<char>(0xC0 | (glyph >> 6));
            *out++ = static_cast<char>(0x80 | (glyph & 0x3F));
        } else {
            *out++ = static_cast<char>(0xE0 | (glyph >> 12));
            *out++ = static_cast<char>(0x80 | ((glyph >> 6) & 0x3F));
            *out++ = static_cast<char>(0x80 | (glyph & 0x3F));
        }
    }
    *out = 0;
    return display;
}

/* Literal read-only UI text. In an RTL paragraph, spaces and trailing
 * punctuation between an Arabic word and a single LTR identifier resolve
 * to the base direction. ASCII identifiers and decimal numbers retain
 * their internal order. Adjacent LTR words, paired brackets, joined mixed
 * words, marks and embeddings require extra UAX #9 rules and fall back.
 * A separate token state per paragraph enforces this grammar across wraps. */
inline int rtl_suffix_length(const unsigned char *p, const unsigned char *end)
{
    if (*p < 0x80)
        return strchr(".,!?;:", *p) ? 1 : 0;
    if (end - p >= 2 && *p == 0xD8 &&
        (p[1] == 0x8C || p[1] == 0x9B || p[1] == 0x9F)) return 2;
    if (end - p >= 3 && p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0xA6) return 3;
    return 0;
}

inline bool ascii_letter(unsigned c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

inline bool ascii_digit(unsigned c)
{
    return c >= '0' && c <= '9';
}

struct ArabicTokenState {
    bool previous_ltr = false;

    int shape(const char *begin, const char *end, char *out, size_t capacity)
    {
        if (begin >= end) return 0;
        auto p = reinterpret_cast<const unsigned char *>(begin);
        auto limit = reinterpret_cast<const unsigned char *>(end);
        auto first = p;
        const bool latin = ascii_letter(*p);
        const bool ltr = latin || ascii_digit(*p);
        if (ltr) {
            if (previous_ltr) return 0;
            ++p;
            while (p < limit) {
                if (ascii_digit(*p) || (latin && ascii_letter(*p))) { ++p; continue; }
                // Punctuation inside a filename or decimal, with alphanumeric neighbours.
                if ((*p == '.' || (latin && *p == '_')) && p + 1 < limit &&
                    (ascii_digit(p[1]) || (latin && ascii_letter(p[1])))) { p += 2; continue; }
                break;
            }
        } else {
            while (p < limit && !rtl_suffix_length(p, limit)) {
                if (limit - p < 2 || (*p != 0xD8 && *p != 0xD9)) return 0;
                p += 2;
            }
        }

        size_t body_bytes = static_cast<size_t>(p - first);
        const size_t suffix_bytes = static_cast<size_t>(limit - p);
        if (suffix_bytes >= capacity) return 0;
        char *body = out + suffix_bytes;
        if (body_bytes) {
            if (ltr) {
                if (body_bytes >= capacity - suffix_bytes) return 0;
                memcpy(body, first, body_bytes);
                body[body_bytes] = 0;
            } else {
                char logical_word[160];
                if (body_bytes >= sizeof(logical_word)) return 0;
                memcpy(logical_word, first, body_bytes);
                logical_word[body_bytes] = 0;
                if (arabic_word_forms(logical_word, body, capacity - suffix_bytes) != body) return 0;
                body_bytes = strlen(body);
            }
            previous_ltr = ltr;
        } else {
            *body = 0;
        }
        // RTL punctuation appears to the visual left of its word.
        char *backwards = body;
        while (p < limit) {
            int len = rtl_suffix_length(p, limit);
            if (!len) return 0;
            backwards -= len;
            memcpy(backwards, p, len);
            p += len;
        }
        return static_cast<int>(suffix_bytes + body_bytes);
    }
};

inline const char *arabic_short_label(const char *logical, char *out, size_t capacity)
{
    if (!logical || !out || !capacity) return logical;
    const unsigned first = static_cast<unsigned char>(*logical);
    if (first != 0xD8 && first != 0xD9) return logical;
    ArabicTokenState state;
    size_t at = capacity - 1;
    out[at] = 0;
    for (const char *p = logical; *p;) {
        if (*p == ' ') {
            if (!at) return logical;
            out[--at] = ' ';
            ++p;
            continue;
        }
        const char *end = p;
        while (*end && *end != ' ') ++end;
        char word[256];
        int bytes = state.shape(p, end, word, sizeof(word));
        if (!bytes || static_cast<size_t>(bytes) > at) return logical;
        at -= bytes;
        memcpy(out + at, word, bytes);
        p = end;
    }
    memmove(out, out + at, capacity - at);
    return out;
}

} // namespace jce_editor_text

#endif

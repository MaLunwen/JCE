#include "jce_editor_short_label.h"
#include "../text/jce_editor_arabic_label.h"

const char *ed_arabic_short_label(const char *logical, char *display, size_t capacity)
{
    return jce_editor_text::arabic_short_label(logical, display, capacity);
}

const char *ed_arabic_menu_label(const char *logical, char *display, size_t capacity)
{
    if (ed_arabic_short_label(logical, display, capacity) != display || !logical)
        return logical;
    size_t n = strlen(display);
    size_t suffix = strlen(logical) + 1;
    if (capacity - n < 3 + suffix) return logical;
    memcpy(display + n, "###", 3);
    memcpy(display + n + 3, logical, suffix);
    return display;
}

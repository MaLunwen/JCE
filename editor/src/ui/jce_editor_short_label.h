#ifndef JCE_EDITOR_SHORT_LABEL_H
#define JCE_EDITOR_SHORT_LABEL_H

#include <stddef.h>

/* Present an Arabic label containing supported letters and isolated ASCII
 * technical names or numbers. Format strings, complex directional runs and
 * text input remain in logical order. The return value selects the output. */
const char *ed_arabic_short_label(const char *logical, char *display, size_t capacity);

/* Keep the logical Dear ImGui ID for a displayed menu label. */
const char *ed_arabic_menu_label(const char *logical, char *display, size_t capacity);

#endif

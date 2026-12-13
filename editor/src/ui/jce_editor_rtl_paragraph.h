#ifndef JCE_EDITOR_RTL_PARAGRAPH_H
#define JCE_EDITOR_RTL_PARAGRAPH_H

/* Draw a read-only paragraph with Arabic base direction, using the
 * current font and available width. Returns false without submitting an
 * item for unsupported content. */
bool ed_draw_arabic_paragraph(const char *logical);

#endif

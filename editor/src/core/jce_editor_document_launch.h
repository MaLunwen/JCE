#ifndef JCE_EDITOR_DOCUMENT_LAUNCH_H
#define JCE_EDITOR_DOCUMENT_LAUNCH_H

/* The descriptor factory arms a one-shot positional-file receiver before
 * creation. Only a normal GUI owner consumes the collected documents. */
void jce_editor_document_launch_begin(bool active);
bool jce_editor_document_launch_requested();
void jce_editor_document_launch_open();
bool jce_editor_external_launch_forward(void *user);

#endif

#ifndef JCE_RT_SCRIPT_STORE_H
#define JCE_RT_SCRIPT_STORE_H
#include <stdbool.h>
bool rt_script_store_available(void *user);
char *rt_script_store_read(void *user, const char *key);
char *rt_script_store_write(void *user, const char *key, const char *text, bool create_new);
char *rt_script_store_poll(void *user, const char *request);
bool rt_script_store_cancel(void *user, const char *request);
bool rt_script_store_release(void *user, const char *request);
void rt_script_store_text_free(void *user, char *text);
#endif

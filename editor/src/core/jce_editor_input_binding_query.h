/* Private Input Manager KEY-query boundary; one owned action table. */
#ifndef JCE_EDITOR_INPUT_BINDING_QUERY_H
#define JCE_EDITOR_INPUT_BINDING_QUERY_H
#include <stdbool.h>
struct JceInput;
#ifdef __cplusplus
extern "C" {
#endif
bool jce_editor_input_action_key(const char *name, int fallback_scancode,
    bool pressed, const struct JceInput *raw_keyboard);
bool jce_editor_input_key(int scancode, bool pressed, const struct JceInput *raw_keyboard);
#ifdef __cplusplus
}
#endif
#endif

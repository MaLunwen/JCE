/* File routing exercises actual host I/O with capture disabled. Any attempt
 * to publish a trace after observing this port as disabled is a fixture error. */
#include "os/core/jce_trace_scope_internal.h"
#include <stdlib.h>

bool JCE_CALL jce_trace_enabled(void) { return false; }
uint64_t JCE_CALL jce_trace_next_id(void) { abort(); }
uint64_t JCE_CALL jce_trace_task_current_id(void) { abort(); }
void JCE_CALL jce_trace_task_restore_id(uint64_t id) { (void)id; abort(); }
void JCE_CALL jce_trace_task_submit(uint64_t id, uint64_t parent,
        JceTraceTaskKind kind, const char *name) {
    (void)id; (void)parent; (void)kind; (void)name; abort();
}
void JCE_CALL jce_trace_task_begin(uint64_t id, uint64_t task,
        const char *name, uint64_t time) {
    (void)id; (void)task; (void)name; (void)time; abort();
}
void JCE_CALL jce_trace_task_end(uint64_t id, uint64_t task,
        const char *name, JceTraceTaskState state, uint64_t time) {
    (void)id; (void)task; (void)name; (void)state; (void)time; abort();
}
void jce_trace_counter_ring_internal(JceTraceCategory category, const char *name,
        int64_t value, uint64_t id, uint64_t parent) {
    (void)category; (void)name; (void)value; (void)id; (void)parent; abort();
}

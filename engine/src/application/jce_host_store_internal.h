/* Application-only Runtime borrow seam. No public descriptor or userdata cast. */
#ifndef JCE_HOST_STORE_INTERNAL_H
#define JCE_HOST_STORE_INTERNAL_H

#include <jce/application/jce_host_store.h>

/* Creator thread only. Bind is side-effect-free on refusal and admits only a
 * ready nonclosing store with the exact same VALID copied identity. Runtime
 * retains this borrow through script on_destroy and VM destruction. Close
 * refuses BUSY until the last successful bind has its paired unbind. */
bool jce_host_store_bind_runtime_internal(JceHostStore *store,
    JceProjectIdentityStatus status, const char *project_id, size_t project_id_size);
void jce_host_store_unbind_runtime_internal(JceHostStore *store);

#endif

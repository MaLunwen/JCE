/* Independent multi-handle lease lifetime; native details stay in Platform. */
#include "jce_process_lease_native_internal.h"
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_path.h>
#include <string.h>

struct JceProcessLease {
    JceProcessLeaseNative native;
    JceProcessLeaseState state;
    uint32_t native_error;
};

JceProcessLeaseState JCE_CALL jce_process_lease_state(const JceProcessLease *owner)
{
    return owner ? owner->state : JCE_PROCESS_LEASE_STATE_INVALID;
}

JceProcessLeaseState JCE_CALL jce_process_lease_try_release(JceProcessLease **slot)
{
    if (!slot) return JCE_PROCESS_LEASE_STATE_INVALID;
    JceProcessLease *owner = *slot;
    if (!owner) return JCE_PROCESS_LEASE_STATE_RETIRED;
    if (owner->state != JCE_PROCESS_LEASE_STATE_OPEN) return owner->state;
    const JceProcessLeaseNativeClose result = jce__process_lease_native_close(
        &owner->native, &owner->native_error);
    if (result == JCE_LEASE_NATIVE_RETRY) return owner->state;
    if (result == JCE_LEASE_NATIVE_UNCERTAIN) {
        owner->state = JCE_PROCESS_LEASE_STATE_UNCERTAIN;
        return owner->state;
    }
    owner->state = JCE_PROCESS_LEASE_STATE_RETIRED;
    *slot = NULL;
    jce_free(owner);
    return JCE_PROCESS_LEASE_STATE_RETIRED;
}

JceProcessLeaseResult JCE_CALL jce_process_lease_try_acquire(
    const char *path, JceProcessLease **out_owner)
{
    if (!out_owner || *out_owner || !path || !path[0])
        return JCE_PROCESS_LEASE_INVALID;
    JceProcessLease *owner = (JceProcessLease *)jce_malloc(sizeof(*owner));
    if (!owner) return JCE_PROCESS_LEASE_UNAVAILABLE;
    memset(owner, 0, sizeof(*owner));
    owner->native.fd = -1;
    owner->state = JCE_PROCESS_LEASE_STATE_OPEN;
    const size_t size = strlen(path) + 1;
    char *absolute = (char *)jce_malloc(size);
    if (!absolute) { jce_free(owner); return JCE_PROCESS_LEASE_UNAVAILABLE; }
    if (!jce_path_normalize_host_absolute(absolute, size, path)) {
        jce_free(absolute); jce_free(owner);
        return JCE_PROCESS_LEASE_INVALID;
    }
    const JceProcessLeaseResult result = jce__process_lease_native_acquire(
        absolute, &owner->native, &owner->native_error);
    jce_free(absolute);
    if (result == JCE_PROCESS_LEASE_ACQUIRED) {
        *out_owner = owner;
        return result;
    }
    if (owner->native.opened) {
        /* A refused acquisition still owns any raw native cleanup obligation. */
        JceProcessLease *cleanup = owner;
        if (jce_process_lease_try_release(&cleanup) != JCE_PROCESS_LEASE_STATE_RETIRED) {
            *out_owner = cleanup;
            return JCE_PROCESS_LEASE_UNAVAILABLE;
        }
    } else jce_free(owner);
    return result;
}

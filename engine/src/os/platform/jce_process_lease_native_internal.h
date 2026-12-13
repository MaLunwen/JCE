/* Platform-only native ports for the independent lease owner. */
#ifndef JCE_PROCESS_LEASE_NATIVE_INTERNAL_H
#define JCE_PROCESS_LEASE_NATIVE_INTERNAL_H
#include <jce/os/platform/jce_single_instance.h>
#include <stdint.h>
typedef struct JceProcessLeaseNative {
    uintptr_t handle;
    int fd;
    bool opened;
} JceProcessLeaseNative;
typedef enum JceProcessLeaseNativeClose {
    JCE_LEASE_NATIVE_CLOSED,
    JCE_LEASE_NATIVE_RETRY,
    JCE_LEASE_NATIVE_UNCERTAIN
} JceProcessLeaseNativeClose;
JceProcessLeaseResult jce__process_lease_native_acquire(
    const char *path, JceProcessLeaseNative *native, uint32_t *error);
JceProcessLeaseNativeClose jce__process_lease_native_close(
    JceProcessLeaseNative *native, uint32_t *error);
#endif

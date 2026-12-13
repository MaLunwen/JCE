/*
 * jce_single_instance.h  Cross-platform process single-instance lock.
 *
 * Windows: named mutex in the local Terminal Services session.
 * Linux/macOS: non-blocking flock on a lock file in /tmp.
 */

#ifndef JCE_SINGLE_INSTANCE_H
#define JCE_SINGLE_INSTANCE_H


#include <jce/os/core/jce_defs.h>

#include <stdbool.h>

JCE_EXTERN_C_BEGIN

/* Acquire the global process lock for the given app name.
 * Returns true when lock is acquired, false when another instance is running
 * (or when lock acquisition fails). */
JCE_API bool jce_single_instance_lock(const char *app_name);

/* Release the global process lock if held by this process. */
JCE_API void jce_single_instance_unlock(void);

/* Query whether this process currently owns the lock. */
JCE_API bool jce_single_instance_is_locked(void);

/* Windows Local kernel objects are scoped by Terminal Services session.
 * Return that same scope for companion rendezvous files. POSIX process locks
 * have no Windows session namespace and return zero. Failure leaves out
 * untouched; never substitute a guessed scope. */
JCE_API bool JCE_CALL jce_single_instance_session_id(uint32_t *out);

/* Derive a printable lock name from an existing profile directory's physical
 * filesystem identity. Aliased paths to the same directory share a name.
 * The result needs 96 bytes. No file is created or modified. */
JCE_API bool JCE_CALL jce_single_instance_profile_identity(const char *directory, char *out, size_t cap);

/* Create or validate the leaf profile inbox directory before publishing peer requests.
 * POSIX requires a directory owned by this user and removes group/other access.
 * Windows retains the profile ACL and rejects a redirected directory. */
JCE_API bool JCE_CALL jce_single_instance_prepare_inbox(const char *path);

/* First instance: publish the main window's native handle (Win32 HWND)
 * once it exists, so a later second instance can activate it.  No-op on
 * platforms whose OS enforces the single-instance model itself. */
JCE_API void jce_single_instance_publish_window(void *native_window_handle);

/* Second instance (after jce_single_instance_lock returned false): bring
 * the existing instance's window to the user — restore if minimized, try
 * to foreground it, and flash its taskbar button until it gains focus
 * (the no-modal industry behavior; Windows may deny the foreground
 * switch to a background process, in which case the flash IS the
 * attention signal).  Returns true when a live window was found. */
JCE_API bool jce_single_instance_activate_existing(void);

/** Independent process lease. Never owns the legacy application lock or window.
 * Parents must be trusted and stable; this is not a hostile-path sandbox.
 * Independent owners may be used on different threads. Serialize every access
 * to the same owner, and finish all borrowers before releasing it. */
typedef struct JceProcessLease JceProcessLease;

typedef enum JceProcessLeaseResult {
    JCE_PROCESS_LEASE_ACQUIRED = 0,
    JCE_PROCESS_LEASE_BUSY = 1,
    JCE_PROCESS_LEASE_UNAVAILABLE = 2,
    JCE_PROCESS_LEASE_INVALID = 3
} JceProcessLeaseResult;

typedef enum JceProcessLeaseState {
    JCE_PROCESS_LEASE_STATE_INVALID = 0,
    JCE_PROCESS_LEASE_STATE_OPEN = 1,
    JCE_PROCESS_LEASE_STATE_RETIRED = 2,
    JCE_PROCESS_LEASE_STATE_UNCERTAIN = 3
} JceProcessLeaseState;

/** Acquire an independent, nonblocking lease on an absolute UTF-8 host path.
 * Creates only the regular non-symlink leaf, without truncation; never removes
 * it. The parent must already exist. Only ACQUIRED grants admission. INVALID
 * preserves an existing *out_owner. Other failures normally leave it NULL;
 * UNAVAILABLE can publish a cleanup-only owner if native cleanup failed.
 * OPEN alone does not mean acquisition succeeded. Unsupported hosts fail closed. */
JCE_API JceProcessLeaseResult JCE_CALL jce_process_lease_try_acquire(
    const char *absolute_lock_path, JceProcessLease **out_owner);

/** Retire and free an owner only after confirmed native close. Empty slots
 * return RETIRED; NULL slot arguments return INVALID. Windows close failure
 * retains OPEN for retry. A POSIX uncertain close retains UNCERTAIN forever:
 * repeated release performs no further native close, even if its fd was reused.
 * There is no force-clear or path-reopen confirmation. Failed owners remain
 * caller-owned and must not be mistaken for completed cleanup. */
JCE_API JceProcessLeaseState JCE_CALL jce_process_lease_try_release(
    JceProcessLease **owner);

/** Query retained state without changing ownership. NULL returns INVALID.
 * This is not an admission query; retain the acquire result separately. */
JCE_API JceProcessLeaseState JCE_CALL jce_process_lease_state(
    const JceProcessLease *owner);

JCE_EXTERN_C_END

#endif /* JCE_SINGLE_INSTANCE_H */

/* Host-owned bounded asynchronous text persistence. No Runtime or VM ownership. */
#ifndef JCE_HOST_STORE_H
#define JCE_HOST_STORE_H

#include <jce/os/core/jce_defs.h>
#include <jce/os/core/jce_platform_services.h>
#include <jce/resource/jce_project_identity.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

JCE_EXTERN_C_BEGIN

typedef struct JceHostStore JceHostStore;
typedef uint64_t JceHostStoreRequest; /* Zero is invalid; scoped to this owner. */

#define JCE_HOST_STORE_MAX_REQUESTS 64u
#define JCE_HOST_STORE_MAX_RETAINED_BYTES (64u * 1024u * 1024u)

/* Admission/lifecycle result, distinct from a request's Core text result. */
typedef enum JceHostStoreStatus {
    JCE_HOST_STORE_OK = 0,
    JCE_HOST_STORE_INVALID_ARGUMENT = 1,
    JCE_HOST_STORE_BUSY = 2,
    JCE_HOST_STORE_UNAVAILABLE = 3,
    JCE_HOST_STORE_NO_MEMORY = 4,
    JCE_HOST_STORE_LIMIT = 5,
    JCE_HOST_STORE_IO_ERROR = 6,
    JCE_HOST_STORE_TIMED_OUT = 7,
    JCE_HOST_STORE_CLEANUP_REQUIRED = 8,
    JCE_HOST_STORE_WRONG_THREAD = 9
} JceHostStoreStatus;

typedef enum JceHostStoreRequestOutcome {
    JCE_HOST_STORE_REQUEST_INVALID = 0,
    JCE_HOST_STORE_REQUEST_PENDING = 1,
    JCE_HOST_STORE_REQUEST_COMPLETED = 2,
    JCE_HOST_STORE_REQUEST_CANCELLED = 3
} JceHostStoreRequestOutcome;

typedef enum JceHostStoreCloseMode {
    JCE_HOST_STORE_DRAIN = 0,
    JCE_HOST_STORE_ABORT = 1
} JceHostStoreCloseMode;

typedef struct JceHostStoreConfig {
    uint32_t struct_size;
    const char *project_id; /* Exactly32 lowercase hex bytes, not all zero. */
    size_t project_id_size;
    uint32_t max_requests; /* 1..64; includes unreleased terminal requests. */
    uint64_t max_retained_bytes; /* 1..64MiB; see reservation contract below. */
    uint32_t open_timeout_ms; /* Finite; UINT32_MAX is refused. Zero polls. */
} JceHostStoreConfig;

/* Defaults:8 requests,4MiB retained reservations,1000ms explicit open wait.
 * project_id is intentionally absent until supplied by the trusted host. */
JCE_API void JCE_CALL jce_host_store_config_init(JceHostStoreConfig *config);

/* Owner-thread lifecycle entry. out_owner must address an empty slot.
 * Copies a strictly admitted identity; never generates or discovers one.
 * Fixed official org/app JCE/ProjectStore plus the exact ID selects the host
 * namespace. No CWD, executable, project-name or project-directory fallback.
 * Startup path/mkdir/lease IO may run here; lease ACQUIRED must precede Core
 * open. Core open/read/write/shutdown run on a privately owned existing
 * JceAsyncExecutor, verified THREADED with one worker, never the Engine default
 * or a cooperative fallback. Unsupported threaded hosts fail closed.
 *
 * OK publishes a ready owner. Any non-OK result may retain a non-NULL
 * cleanup-only owner: call try_close until confirmed retirement. This includes
 * timed-out Core open and an uncertain native lease close. Such an owner never
 * admits requests/binds, even if its underlying lease reports OPEN. Failure
 * never transfers cleanup responsibility to the Engine or a global registry.
 * Synchronous waiting is confined to this explicit finite lifecycle method. */
JCE_API JceHostStoreStatus JCE_CALL jce_host_store_open_owned(
    const JceHostStoreConfig *config, JceHostStore **out_owner);

/* Frozen copied declaration; cleanup-only owners still retain their ID.
 * capacity>=33 is required. Invalid arguments/thread clear a valid output and
 * return INVALID; otherwise returns VALID. This does not grant store admission. */
JCE_API JceProjectIdentityStatus JCE_CALL jce_host_store_project_identity(
    const JceHostStore *store, char *out, size_t capacity);

/* Nonblocking owner-thread admission. Outputs start at0. OK means queued,
 * never committed. Key and write bytes are copied before return; callers may
 * immediately change/free them. Core's exact key/UTF-8/1MiB policy remains its
 * authority and is reported after execution. Oversized writes are refused by
 * admission before copying. No file IO, task wait or cooperative work occurs
 * during admission/poll/cancel/release. A bounded owner pump only reaps tasks
 * without user callbacks and dispatches another bounded worker batch.
 *
 * Count includes released requests still used by workers and terminal results
 * not yet released. A write reserves text_size+1 bytes; each read conservatively
 * reserves TEXT_MAX_BYTES+1 until release/retirement. These reservations bound
 * retained payload/result storage, not total process memory: executor/task/slot
 * metadata, the Core context, bounded FS read staging and temporary read output
 * are separate. No transport/JSON envelope is produced or capped here.
 *
 * Requests execute serially in accepted order. Tokens monotonically advance
 * and never wrap/reuse within an owner; exhaustion returns LIMIT. Never use a
 * token with a different owner or after that owner has retired. */
JCE_API JceHostStoreStatus JCE_CALL jce_host_store_read(
    JceHostStore *store, const char *key, size_t key_size,
    JceHostStoreRequest *out_request);
JCE_API JceHostStoreStatus JCE_CALL jce_host_store_write(
    JceHostStore *store, const char *key, size_t key_size,
    const char *text, size_t text_size, JcePlatformTextWriteMode mode,
    JceHostStoreRequest *out_request);

/* Nonblocking, no filesystem IO or wait. Valid outputs are cleared first.
 * COMPLETED means Core returned; out_text_status contains its actual result,
 * including NOT_FOUND/EXISTS/IO_ERROR/INVALID_TEXT. Successful reads expose an
 * immutable store-owned view, including an extra NUL beyond out_size. Copy it
 * before same-owner release/close; never free it. Repeated poll does not consume
 * a result, and terminal unpumped results remain retained. PENDING/CANCELLED
 * have no Core result and leave text_status UNAVAILABLE. CANCELLED guarantees
 * this request did not enter Core. Cancellation after Core admission cannot
 * revoke IO or erase its actual completed result, including a committed write. */
JCE_API JceHostStoreRequestOutcome JCE_CALL jce_host_store_poll(
    JceHostStore *store, JceHostStoreRequest request,
    JcePlatformTextStatus *out_text_status, const char **out_text, size_t *out_size);

/* Cancel is best effort and leaves the token pollable. Queued cancellation is
 * observed before Core admission; an entered Core operation finishes truthfully.
 * Release invalidates the token immediately and requests queued cancellation;
 * internal storage remains until a running worker has relinquished it. */
JCE_API bool JCE_CALL jce_host_store_cancel(
    JceHostStore *store, JceHostStoreRequest request);
JCE_API bool JCE_CALL jce_host_store_release(
    JceHostStore *store, JceHostStoreRequest request);

/* Explicit owner-thread lifecycle wait, finite only (UINT32_MAX is refused).
 * Empty slots are already OK. A bound Runtime returns BUSY without closing
 * admission: destroy/unbind it first, allowing on_destroy final submissions.
 * Otherwise closes admission permanently. DRAIN executes accepted requests;
 * ABORT cancels requests not yet in Core and waits for entered Core operations.
 * A later ABORT may escalate a timed-out DRAIN; a retry cannot reopen admission.
 * No IO cancellation or power-loss durability is promised.
 *
 * Timeout retains owner/tasks/service/lease for retry. After workers and owned
 * executor retire, all retained results are freed, then the process lease is
 * released LAST. Native OPEN/UNCERTAIN release retains a cleanup-only owner and
 * returns CLEANUP_REQUIRED. Only confirmed complete retirement clears *owner.
 * All APIs require the creator thread, checked through Core thread wrappers. */
JCE_API JceHostStoreStatus JCE_CALL jce_host_store_try_close(
    JceHostStore **owner, JceHostStoreCloseMode mode, uint32_t timeout_ms);

JCE_EXTERN_C_END
#endif

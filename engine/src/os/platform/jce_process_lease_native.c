#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include "jce_process_lease_native_internal.h"
#include <jce/os/core/jce_alloc.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || \
    (defined(__APPLE__) && defined(TARGET_OS_IOS) && TARGET_OS_IOS)
JceProcessLeaseResult jce__process_lease_native_acquire(
    const char *path, JceProcessLeaseNative *native, uint32_t *error)
{ (void)path; (void)native; *error = 0; return JCE_PROCESS_LEASE_UNAVAILABLE; }
JceProcessLeaseNativeClose jce__process_lease_native_close(
    JceProcessLeaseNative *native, uint32_t *error)
{ (void)native; *error = 0; return JCE_LEASE_NATIVE_UNCERTAIN; }
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "jce_process_lease_windows.inc"
#elif defined(__unix__) || defined(__APPLE__)
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "jce_process_lease_posix.inc"
#else
JceProcessLeaseResult jce__process_lease_native_acquire(
    const char *path, JceProcessLeaseNative *native, uint32_t *error)
{ (void)path; (void)native; *error = 0; return JCE_PROCESS_LEASE_UNAVAILABLE; }
JceProcessLeaseNativeClose jce__process_lease_native_close(
    JceProcessLeaseNative *native, uint32_t *error)
{ (void)native; *error = 0; return JCE_LEASE_NATIVE_UNCERTAIN; }
#endif

/* Included only by the native adapter, or its exact-owner typed fault fixture. */
JceProcessLeaseResult jce__process_lease_native_acquire(
    const char *path, JceProcessLeaseNative *native, uint32_t *error)
{
#if defined(O_NOFOLLOW)
    int flags = O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK;
#if defined(O_CLOEXEC)
    flags |= O_CLOEXEC;
#endif
    const int fd = open(path, flags, 0600);
    if (fd < 0) { *error = (uint32_t)errno; return JCE_PROCESS_LEASE_UNAVAILABLE; }
    native->fd = fd;
    native->opened = true;
#if !defined(O_CLOEXEC)
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        *error = (uint32_t)errno; return JCE_PROCESS_LEASE_UNAVAILABLE;
    }
#endif
    struct stat info;
    if (fstat(fd, &info) != 0) {
        *error = (uint32_t)errno; return JCE_PROCESS_LEASE_UNAVAILABLE;
    }
    if (!S_ISREG(info.st_mode)) { *error = EINVAL; return JCE_PROCESS_LEASE_UNAVAILABLE; }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        *error = (uint32_t)errno;
        return errno == EWOULDBLOCK || errno == EAGAIN ? JCE_PROCESS_LEASE_BUSY
                                                     : JCE_PROCESS_LEASE_UNAVAILABLE;
    }
    *error = 0;
    return JCE_PROCESS_LEASE_ACQUIRED;
#else
    (void)path; (void)native;
    *error = ENOSYS;
    return JCE_PROCESS_LEASE_UNAVAILABLE;
#endif
}

JceProcessLeaseNativeClose jce__process_lease_native_close(
    JceProcessLeaseNative *native, uint32_t *error)
{
    const int fd = native->fd;
    /* Revoke the fd before close: on EINTR it may already have been reused.
     * No LOCK_UN, retry, unlink or future operation on this fd is permitted. */
    native->fd = -1;
    native->opened = false;
    if (close(fd) != 0) {
        *error = (uint32_t)errno; return JCE_LEASE_NATIVE_UNCERTAIN;
    }
    *error = 0;
    return JCE_LEASE_NATIVE_CLOSED;
}

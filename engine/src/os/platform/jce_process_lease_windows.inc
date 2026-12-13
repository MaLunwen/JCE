/* Included only by the native adapter, or its exact-owner typed fault fixture. */
JceProcessLeaseResult jce__process_lease_native_acquire(
    const char *path, JceProcessLeaseNative *native, uint32_t *error)
{
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                         path, -1, NULL, 0);
    if (count <= 0) { *error = GetLastError(); return JCE_PROCESS_LEASE_UNAVAILABLE; }
    wchar_t *wide = (wchar_t *)jce_malloc((size_t)count * sizeof(*wide));
    if (!wide) return JCE_PROCESS_LEASE_UNAVAILABLE;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, count)) {
        *error = GetLastError(); jce_free(wide);
        return JCE_PROCESS_LEASE_UNAVAILABLE;
    }
    HANDLE handle = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE, 0, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    *error = handle == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    jce_free(wide);
    if (handle == INVALID_HANDLE_VALUE)
        return *error == ERROR_SHARING_VIOLATION ? JCE_PROCESS_LEASE_BUSY
                                                : JCE_PROCESS_LEASE_UNAVAILABLE;
    native->handle = (uintptr_t)handle;
    native->opened = true;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(handle, &info)) {
        *error = GetLastError(); return JCE_PROCESS_LEASE_UNAVAILABLE;
    }
    if (GetFileType(handle) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        *error = ERROR_INVALID_DATA; return JCE_PROCESS_LEASE_UNAVAILABLE;
    }
    return JCE_PROCESS_LEASE_ACQUIRED;
}

JceProcessLeaseNativeClose jce__process_lease_native_close(
    JceProcessLeaseNative *native, uint32_t *error)
{
    if (!CloseHandle((HANDLE)native->handle)) {
        *error = GetLastError(); return JCE_LEASE_NATIVE_RETRY;
    }
    native->opened = false;
    native->handle = 0;
    *error = 0;
    return JCE_LEASE_NATIVE_CLOSED;
}

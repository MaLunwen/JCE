/* Application registration setter definitions, included by jce_engine.c. */
void jce_engine_set_duplicate_handler(JceDuplicateLaunchFn handler, void *user, const char *lock_name)
{
    if (!jce_thread_is_main() || g_engine_owner) return;
    g_app_registration.lock_name = handler ? lock_name : NULL;
    g_app_registration.deliver = handler;
    g_app_registration.user = user;
}

void jce_engine_set_app_desc_sized(const JceAppDesc *desc, size_t desc_size)
{
    if (!jce_thread_is_main() || g_engine_owner) return;
    if (!desc || desc_size == 0) {
        g_app_registration.desc_set = false;
        return;
    }
    /* Zero first so a SHORT descriptor (caller built against an older SDK,
     * before window_width/window_height or headless existed) leaves the
     * fields it never knew about at their documented defaults rather than
     * at whatever followed the caller's object in memory. */
    memset(&g_app_desc, 0, sizeof(g_app_desc));

    /* A LONGER descriptor (caller newer than this engine) is equally fine:
     * copy only what this engine understands and ignore the tail. */
    const size_t n = desc_size < sizeof(g_app_desc) ? desc_size
                                                    : sizeof(g_app_desc);
    memcpy(&g_app_desc, desc, n);
    g_app_registration.desc_set = true;
}

void jce_engine_set_app_desc(const JceAppDesc *desc)
{
    /* Legacy entry point — asserts the caller's layout equals ours, which is
     * exactly the assumption that breaks for an SDK consumer with older
     * headers.  Engine-internal callers are always in lockstep, and the
     * header's shim routes external code to the sized form. */
    jce_engine_set_app_desc_sized(desc, sizeof(JceAppDesc));
}

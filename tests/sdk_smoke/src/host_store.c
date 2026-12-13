/* Installed C99 save/lease linkage; invalid inputs never touch user storage. */
#include <jce/api.h>
#include <stdio.h>

#define REQUIRE(x) do { if (!(x)) { \
    printf("JCE_SMOKE: FAIL installed store linkage line %d\n", __LINE__); \
    return false; } } while (0)

bool jce_smoke_host_store(void)
{
    JceHostStoreConfig config;
    JceHostStore *owner = NULL;
    JceProcessLease *lease = NULL;
    JceHostStoreRequest request = 9;
    JcePlatformTextStatus text_status = JCE_PLATFORM_TEXT_OK;
    const char *view = "sentinel";
    char *text = NULL;
    size_t size = 9;
    char identity[JCE_PROJECT_IDENTITY_CAPACITY] = "sentinel";
    char folder[8] = "bad";

    jce_host_store_config_init(&config);
    REQUIRE(config.struct_size == sizeof config && !config.project_id);
    REQUIRE(jce_host_store_open_owned(&config, &owner) ==
        JCE_HOST_STORE_INVALID_ARGUMENT && !owner);
    REQUIRE(jce_host_store_project_identity(NULL, identity, sizeof identity) ==
        JCE_PROJECT_IDENTITY_INVALID && !identity[0]);
    REQUIRE(jce_host_store_read(NULL, "outing", 6, &request) ==
        JCE_HOST_STORE_INVALID_ARGUMENT && !request);
    request = 9;
    REQUIRE(jce_host_store_write(NULL, "outing", 6, "{}", 2,
        JCE_PLATFORM_TEXT_CREATE_NEW, &request) ==
        JCE_HOST_STORE_INVALID_ARGUMENT && !request);
    REQUIRE(jce_host_store_poll(NULL, 1, &text_status, &view, &size) ==
        JCE_HOST_STORE_REQUEST_INVALID && text_status ==
        JCE_PLATFORM_TEXT_UNAVAILABLE && !view && !size);
    REQUIRE(!jce_host_store_cancel(NULL, 1));
    REQUIRE(!jce_host_store_release(NULL, 1));
    REQUIRE(jce_host_store_try_close(&owner, JCE_HOST_STORE_DRAIN, 0) ==
        JCE_HOST_STORE_OK && !owner);
    REQUIRE(!jce_platform_init_local_saves(NULL));
    size = 9;
    REQUIRE(jce_platform_save_text_read(NULL, "outing", 6, &text, &size) ==
        JCE_PLATFORM_TEXT_UNAVAILABLE && !text && !size);
    REQUIRE(jce_platform_save_text_write(NULL, "outing", 6, "{}", 2,
        JCE_PLATFORM_TEXT_REPLACE) == JCE_PLATFORM_TEXT_UNAVAILABLE);
    REQUIRE(jce_process_lease_try_acquire(NULL, &lease) ==
        JCE_PROCESS_LEASE_INVALID && !lease);
    REQUIRE(jce_process_lease_state(NULL) == JCE_PROCESS_LEASE_STATE_INVALID);
    REQUIRE(jce_process_lease_try_release(&lease) ==
        JCE_PROCESS_LEASE_STATE_RETIRED && !lease);
    REQUIRE(!jce_host_get_app_data_folder(NULL, "smoke", folder, sizeof folder)
        && !folder[0]);
    REQUIRE(!jce_runtime_create_with_store(NULL, NULL, NULL, 0,
        JCE_PROJECT_IDENTITY_ABSENT, NULL, 0, NULL));
    return true;
}

#undef REQUIRE

// Actual Editor selector/mount-retirement and App/Play constructor call wires.
// Project identity uses the real explicit-file owner; Bundle/boot/constructor
// are typed dependency ports. This does not prove Runtime on_start ordering.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include <jce/application/jce_project.h>
#include <jce/application/jce_runtime.h>
#include <jce/application/jce_runtime_boot.h>
#include <jce/application/jce_runtime_stats_host.h>
#include <jce/resource/jce_bundle_loader.h>
#include <jce/os/core/jce_filesystem.h>
#include "jce_test_owned_directory.h"
#include <cstring>
#include <filesystem>
#include <string>
#include <type_traits>

static constexpr char identity_a[] = "11111111111111111111111111111111";
static constexpr char identity_b[] = "22222222222222222222222222222222";
static const JceProject *selected_project;
static unsigned source_reads, bundle_reads, catalog_reads, boot_reads, creates;
static unsigned file_closes, catalog_closes, unmounts;
static JceProjectIdentityStatus package_status, boot_status, observed_status;
static std::string observed_identity;
static bool create_failure;
static JcePakArchive *expected_boot = reinterpret_cast<JcePakArchive *>(uintptr_t(0x20));
static int runtime_token;
static JceProjectIdentityStatus copy_port(JceProjectIdentityStatus status,
    char *out, size_t capacity)
{
    if (out && capacity) out[0] = '\0';
    if (!out || capacity < JCE_PROJECT_IDENTITY_CAPACITY) return JCE_PROJECT_IDENTITY_INVALID;
    if (status == JCE_PROJECT_IDENTITY_VALID)
        std::memcpy(out, identity_b, sizeof identity_b);
    return status;
}
// Keep dependency ports private when linking an SDK that also contains the real owners.
namespace {
JceProjectIdentityStatus JCE_CALL port_jce_bundle_file_project_identity(
    const JceBundleFile *file, char *out, size_t capacity)
{ ++bundle_reads; CHECK(file != nullptr); return copy_port(package_status, out, capacity); }
JceProjectIdentityStatus JCE_CALL port_jce_bundle_catalog_project_identity(
    const JceBundleCatalog *catalog, const char *id, char *out, size_t capacity)
{
    ++catalog_reads; CHECK(catalog != nullptr);
    if (!id || std::strcmp(id, "selected_B")) {
        CHECK_MESSAGE(false, "the mounted selected ID must reach the public getter");
        return copy_port(JCE_PROJECT_IDENTITY_INVALID, out, capacity);
    }
    return copy_port(package_status, out, capacity);
}
void JCE_CALL port_jce_bundle_file_close(JceBundleFile *) { ++file_closes; }
void JCE_CALL port_jce_bundle_catalog_close(JceBundleCatalog *) { ++catalog_closes; }
bool JCE_CALL port_jce_bundle_unmount(JceBundleCatalog *, const char *id)
{ ++unmounts; CHECK((id && !std::strcmp(id,"selected_B"))); return true; }
JceProjectIdentityStatus JCE_CALL port_jce_runtime_boot_project_identity_load_pak(
    const JcePakArchive *pak, char *out, size_t capacity)
{ ++boot_reads; CHECK(pak == expected_boot); return copy_port(boot_status, out, capacity); }
JceRuntime *JCE_CALL port_jce_runtime_create_with_store(const JceRuntimeDesc *desc,
    JcePlatformServices *, const JceRuntimeCreateOptions *options, size_t bytes,
    JceProjectIdentityStatus status, const char *identity, size_t size, struct JceHostStore *store)
{
    CHECK(store == nullptr);
    ++creates; CHECK(desc != nullptr); CHECK(options != nullptr); CHECK(bytes == sizeof *options);
    observed_status = status;
    observed_identity.assign(identity ? identity : "", size);
    if (status == JCE_PROJECT_IDENTITY_VALID) CHECK(size == 32u);
    else CHECK(size == 0u);
    return create_failure ? nullptr : reinterpret_cast<JceRuntime *>(&runtime_token);
}
}
static_assert(std::is_same_v<decltype(&jce_bundle_file_project_identity), decltype(&port_jce_bundle_file_project_identity)>);
static_assert(std::is_same_v<decltype(&jce_bundle_catalog_project_identity), decltype(&port_jce_bundle_catalog_project_identity)>);
static_assert(std::is_same_v<decltype(&jce_bundle_file_close), decltype(&port_jce_bundle_file_close)>);
static_assert(std::is_same_v<decltype(&jce_bundle_catalog_close), decltype(&port_jce_bundle_catalog_close)>);
static_assert(std::is_same_v<decltype(&jce_bundle_unmount), decltype(&port_jce_bundle_unmount)>);
static_assert(std::is_same_v<decltype(&jce_runtime_boot_project_identity_load_pak), decltype(&port_jce_runtime_boot_project_identity_load_pak)>);
static_assert(std::is_same_v<decltype(&jce_runtime_create_with_store), decltype(&port_jce_runtime_create_with_store)>);
static const JceProject *jce_editor_project_get() { return selected_project; }
static JceProjectIdentityStatus observed_project_read(const JceProject *project,
    char *out, size_t capacity)
{ ++source_reads; return jce_project_read_identity(project, out, capacity); }
struct JceEditorBundlePipeline {};
static void jce_editor_bundle_pipeline_close(JceEditorBundlePipeline *) {}
static void jce_editor_game_render_release_document_context() {}
static void jce_editor_scene_render_refresh_content_context() {}
#define jce_bundle_file_project_identity port_jce_bundle_file_project_identity
#define jce_bundle_catalog_project_identity port_jce_bundle_catalog_project_identity
#define jce_bundle_file_close port_jce_bundle_file_close
#define jce_bundle_catalog_close port_jce_bundle_catalog_close
#define jce_bundle_unmount port_jce_bundle_unmount
#define jce_runtime_boot_project_identity_load_pak port_jce_runtime_boot_project_identity_load_pak
#define jce_runtime_create_with_store port_jce_runtime_create_with_store
#include JCE_IDENTITY_MOUNT_OWNER
#include JCE_IDENTITY_BUNDLE_OWNER
#include JCE_IDENTITY_CLOSE_OWNER
#define jce_project_read_identity observed_project_read
#include JCE_IDENTITY_SELECT_OWNER
#undef jce_project_read_identity

struct IdentityStorePort {
    bool store_ready = false;
    struct JceHostStore *store = nullptr;
};
static struct : IdentityStorePort { JceRuntimeStatsHost runtime_stats{}; } s_play_host;
static IdentityStorePort s_default_host;
static JceRuntimeStatsHost s_runtime_host{};
static JcePakArchive *s_engine_pak;
static void actual_play_create()
{
    JceRuntimeDesc rd{}; JceRuntimeCreateOptions create_options{800,600};
    const bool configured = true, capable = true;
#include JCE_IDENTITY_PLAY_WIRE
}
static void actual_app_create()
{
    JceRuntimeDesc rd{}; JceRuntimeCreateOptions create_options{800,600};
    const JceRuntimeDesc *desc = &rd;
    const JceRuntimeCreateOptions *options = &create_options;
    const bool stats_configured = true;
#include JCE_IDENTITY_APP_WIRE
}
#undef jce_bundle_file_project_identity
#undef jce_bundle_catalog_project_identity
#undef jce_bundle_file_close
#undef jce_bundle_catalog_close
#undef jce_bundle_unmount
#undef jce_runtime_boot_project_identity_load_pak
#undef jce_runtime_create_with_store
struct Fixture {
    JceTestOwnedDirectory directory{"editor_identity_host"};
    std::filesystem::path old_cwd = std::filesystem::current_path();
    std::string manifest = directory.path("source_project.json");
    JceProject project{};
    Fixture()
    {
        source_reads=bundle_reads=catalog_reads=boot_reads=creates=0;
        file_closes=catalog_closes=unmounts=0; create_failure=false;
        package_status=boot_status=JCE_PROJECT_IDENTITY_VALID;
        observed_status=JCE_PROJECT_IDENTITY_ABSENT; observed_identity.clear();
        s_play_host={}; s_runtime_host={}; g_bm={}; s_engine_pak=expected_boot;
        project.manifest_path=manifest.data(); selected_project=&project;
        write_manifest("{\"project_id\":\"11111111111111111111111111111111\"}");
        REQUIRE(jce_fs_host_create_directory(directory.path("poison").c_str()));
        const char poison[]="{\"project_id\":\"33333333333333333333333333333333\"}";
        REQUIRE(jce_fs_host_write_all_atomic(directory.path("poison/jce_project.json").c_str(),poison,sizeof poison-1u));
        std::filesystem::current_path(directory.path("poison"));
        jce_fs_set_active(nullptr);
    }
    void write_manifest(const char *text)
    { REQUIRE(jce_fs_host_write_all_atomic(manifest.c_str(),text,std::strlen(text))); }
    void mount(bool catalog=false)
    {
        g_bm.fs=jce_fs_create(); REQUIRE(g_bm.fs != nullptr);
        if(catalog) { g_bm.cat=reinterpret_cast<JceBundleCatalog *>(uintptr_t(2)); g_bm.active_bundle_id="selected_B"; }
        else g_bm.bf=reinterpret_cast<JceBundleFile *>(uintptr_t(1));
        jce_fs_set_active_policy(g_bm.fs,JCE_FS_ACTIVE_ISOLATED);
    }
    ~Fixture()
    {
        close_active_bundle_mount(); jce_fs_set_active(nullptr);
        selected_project=nullptr; std::filesystem::current_path(old_cwd);
    }
};
TEST_CASE_FIXTURE(Fixture,"source uses explicit manifest despite a poisoned current directory")
{
    actual_play_create(); CHECK(s_play_host.runtime_stats.runtime != nullptr);
    CHECK(observed_status==JCE_PROJECT_IDENTITY_VALID); CHECK(observed_identity==identity_a);
    CHECK(source_reads==1); CHECK(bundle_reads==0); CHECK(boot_reads==0);
}
TEST_CASE_FIXTURE(Fixture,"mounted file and selected catalog B override unrelated source A")
{
    mount(); actual_play_create(); CHECK(observed_identity==identity_b); CHECK(source_reads==0);
    close_active_bundle_mount(); CHECK(file_closes==1); CHECK(g_bm.fs==nullptr);
    mount(true); actual_play_create(); CHECK(observed_identity==identity_b);
    CHECK(catalog_reads==1); CHECK(source_reads==0);
    close_active_bundle_mount(); CHECK(catalog_closes==1); CHECK(unmounts==1);
    CHECK(g_bm.active_bundle_id.empty());
    actual_play_create(); CHECK(observed_identity==identity_a); CHECK(source_reads==1);
}
TEST_CASE_FIXTURE(Fixture,"mounted absent invalid and conflicting IDs never fall back to source")
{
    mount();
    for(auto status:{JCE_PROJECT_IDENTITY_ABSENT,JCE_PROJECT_IDENTITY_INVALID,JCE_PROJECT_IDENTITY_CONFLICT}) {
        package_status=status; actual_play_create();
        CHECK(s_play_host.runtime_stats.runtime != nullptr); CHECK(observed_status==status);
        CHECK(observed_identity.empty()); CHECK(source_reads==0);
    }
}
TEST_CASE_FIXTURE(Fixture,"missing source invalid source and short output stay unavailable")
{
    char out[33]="stale"; JceProjectIdentityStatus status;
    selected_project=nullptr; CHECK(play_read_identity(out,sizeof out)==JCE_PROJECT_IDENTITY_ABSENT); CHECK(!out[0]);
    selected_project=&project; write_manifest("{\"project_id\":7}"); actual_play_create();
    CHECK(s_play_host.runtime_stats.runtime != nullptr); CHECK(observed_status==JCE_PROJECT_IDENTITY_INVALID);
    CHECK(observed_identity.empty()); std::strcpy(out,"stale");
    CHECK(play_read_identity(out,32)==JCE_PROJECT_IDENTITY_INVALID); CHECK(!out[0]);
    mount(); std::strcpy(out,"stale");
    CHECK(jce_state_bundle_project_identity(&status,out,32));
    CHECK(status==JCE_PROJECT_IDENTITY_INVALID); CHECK(!out[0]);
}
TEST_CASE_FIXTURE(Fixture,"isolated without a mounted manager cannot select source A")
{
    JceFileSystem *fs=jce_fs_create(); REQUIRE(fs != nullptr);
    jce_fs_set_active_policy(fs,JCE_FS_ACTIVE_ISOLATED); actual_play_create();
    CHECK(observed_status==JCE_PROJECT_IDENTITY_INVALID); CHECK(observed_identity.empty()); CHECK(source_reads==0);
    jce_fs_set_active(nullptr); jce_fs_destroy(fs);
}
TEST_CASE_FIXTURE(Fixture,"failed creation and repeated Stop replacement retain no host identity cache")
{
    mount(); create_failure=true; actual_play_create(); CHECK(s_play_host.runtime_stats.runtime==nullptr);
    CHECK(observed_identity==identity_b); close_active_bundle_mount(); close_active_bundle_mount();
    CHECK(file_closes==1); create_failure=false; actual_play_create(); CHECK(observed_identity==identity_a);
    mount(true); package_status=JCE_PROJECT_IDENTITY_ABSENT; actual_play_create(); CHECK(observed_identity.empty());
    CHECK(observed_status==JCE_PROJECT_IDENTITY_ABSENT);
}
TEST_CASE_FIXTURE(Fixture,"stock App uses only packaged boot B and runs without identity")
{
    actual_app_create(); CHECK(s_runtime_host.runtime!=nullptr);
    CHECK(observed_identity==identity_b); CHECK(source_reads==0); CHECK(boot_reads==1);
    for(auto status:{JCE_PROJECT_IDENTITY_ABSENT,JCE_PROJECT_IDENTITY_INVALID,JCE_PROJECT_IDENTITY_CONFLICT}) {
        boot_status=status; actual_app_create(); CHECK(s_runtime_host.runtime!=nullptr);
        CHECK(observed_status==status); CHECK(observed_identity.empty()); CHECK(source_reads==0);
    }
    s_engine_pak=nullptr; actual_app_create(); CHECK(observed_status==JCE_PROJECT_IDENTITY_ABSENT);
    CHECK(observed_identity.empty()); CHECK(source_reads==0); CHECK(boot_reads==4);
}

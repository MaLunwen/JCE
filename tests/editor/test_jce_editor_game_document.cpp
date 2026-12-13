/* Complete actual Editor document-load owner, actual Archive/PAK/VFS/host IO.
 * Only document UI create/close and logs are counted ports; no Rml/GPU/window. */
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "jce_test_owned_directory.h"
#include "scene/jce_scene_content_context.h"
#include <jce/resource/jce_archive_writer.h>
#include <jce/resource/jce_pak_loader.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct JceRenderer {};
struct JceRuntime {};
struct JceRmlSceneOverlay { void *ui = nullptr; };
struct {
    JceRenderer *renderer = nullptr;
    const JcePakArchive *rml_pak = nullptr;
    JceRmlSceneOverlay rml_overlay{};
    std::string rml_assets_root;
    bool rml_checked = false, document_blocked = false, virtual_camera_active = false;
    uint64_t rml_content_epoch = 0;
    uintptr_t rml_fs_identity = 0;
    bool rml_isolated = false;
    JceRuntime *play_runtime = nullptr;
    struct { bool valid = false; } ui_pointer;
} g;
static uint64_t content_epoch = 1;
static uint64_t jce_state_history_identity_epoch() { return content_epoch; }
struct UiPorts {
    unsigned opens = 0, destroys = 0, infos = 0, warnings = 0;
    unsigned fs_opens = 0, host_opens = 0, live_fs_destroys = 0;
    bool refuse = false;
    bool require_active_on_destroy = false;
    const JceFileSystem *content_fs = nullptr;
    uint32_t content_policy = UINT32_MAX;
    std::string document, bindings, host_root;
} ui;
static void jce_rml_scene_overlay_close(JceRmlSceneOverlay *o)
{
    if (!o->ui) return;
    ++ui.destroys;
    if (ui.content_fs) {
        if(ui.require_active_on_destroy)CHECK(jce_fs_get_active()==ui.content_fs);
        void *bytes=nullptr;uint64_t size=0;
        CHECK(jce_fs_read_pak_bounded(ui.content_fs,"other.txt",16,&bytes,&size)==JCE_FS_PAK_READ_OK);
        CHECK(size==5);jce_fs_buffer_free(bytes);++ui.live_fs_destroys;
    }
    o->ui=nullptr;ui.content_fs=nullptr;ui.host_root.clear();
}
static bool jce_rml_scene_overlay_open(JceRmlSceneOverlay *o,JceRenderer *,JcePakArchive *,
    const char *doc,size_t doc_size,const char *bindings,size_t bindings_size,uint32_t,uint32_t)
{
    ++ui.opens;
    if(o->ui)return false; // Actual helper refuses replacing an already-open document.
    ui.document.assign(doc,doc_size); ui.bindings.assign(bindings,bindings_size);
    if (ui.refuse) return false;
    o->ui = reinterpret_cast<void *>(uintptr_t{1}); return true;
}
static bool jce_rml_scene_overlay_open_with_fs(JceRmlSceneOverlay *o,JceRenderer *r,JcePakArchive *pak,
    const JceFileSystem *fs,uint32_t policy,const char *doc,size_t doc_size,
    const char *bindings,size_t bindings_size,uint32_t width,uint32_t height)
{
    bool opened=jce_rml_scene_overlay_open(o,r,pak,doc,doc_size,bindings,bindings_size,width,height);
    ++ui.fs_opens;ui.content_policy=policy;
    if(opened)ui.content_fs=fs;
    return opened;
}
static bool jce_rml_scene_overlay_open_with_host_root(JceRmlSceneOverlay *o,
    JceRenderer *r,JcePakArchive *pak,const char *root,const char *doc,size_t doc_size,
    const char *bindings,size_t bindings_size,uint32_t width,uint32_t height)
{
    ++ui.host_opens;
    if(!root||!root[0])return false;
    bool opened=jce_rml_scene_overlay_open(o,r,pak,doc,doc_size,bindings,bindings_size,width,height);
    if(opened)ui.host_root=root;
    return opened;
}
static bool jce_test_game_doc_legacy_host(JceRmlSceneOverlay *o,JceRenderer *r,JcePakArchive *pak,
    const char *,const char *doc,size_t doc_size,const char *bindings,size_t bindings_size,
    uint32_t width,uint32_t height)
{ return jce_rml_scene_overlay_open(o,r,pak,doc,doc_size,bindings,bindings_size,width,height); }
static bool jce_test_game_doc_legacy_source(JceRmlSceneOverlay *o,JceRenderer *r,JcePakArchive *pak,
    const JceFileSystem *,uint32_t,const char *doc,size_t doc_size,
    const char *bindings,size_t bindings_size,uint32_t width,uint32_t height)
{ return jce_rml_scene_overlay_open(o,r,pak,doc,doc_size,bindings,bindings_size,width,height); }
#ifndef JCE_UI_CONTENT_PAK_ONLY
#define JCE_UI_CONTENT_PAK_ONLY 1u
#endif
/* Negative control only: the former ordinary VFS route admits global PhysFS
 * directory overrides and does not enforce the caller's archive limit. */
static JceFsPakReadResult jce_test_game_doc_unbounded(const JceFileSystem *fs,
    const char *key,uint64_t,void **data,uint64_t *bytes)
{
    *data=jce_fs_read_all(fs,key,bytes);
    return *data ? JCE_FS_PAK_READ_OK : JCE_FS_PAK_READ_ABSENT;
}
#define LOG_INFO(...) (++ui.infos)
#define LOG_WARN(...) (++ui.warnings)
#define LOG_TAG "game-document-fixture"
void jce_editor_game_render_release_document_context(void);
static bool short_document_read = false;
static bool short_binding_read = false;
static void *observed_document_read(const char *path,uint64_t cap,uint64_t *read,uint64_t *total)
{
    void *data=jce_fs_host_read_capped(path,cap,read,total);
    if(data&&read&&*read&&((short_document_read&&std::strstr(path,"hud.rml"))||
        (short_binding_read&&std::strstr(path,"hud.bindings"))))--*read;
    return data;
}
#define jce_fs_host_read_capped observed_document_read
static void prepare_document(bool isolated,const JceEditorSceneContentPaths &paths,
                             uint32_t render_w=1280,uint32_t render_h=720)
{
#include JCE_GAME_DOCUMENT_OWNER
}
#undef jce_fs_host_read_capped
#include JCE_GAME_DOCUMENT_RESET_OWNER

/* Complete actual mount/scene retirement owners, real borrowed FS, counted
 * unrelated catalog/pipeline/ECS services. No Rml/GPU/context ABI claim. */
static std::vector<std::string> retirement;
static bool stop_retired=true;
static bool stop_play_before_scene_swap() { retirement.emplace_back("stop");return stop_retired; }
static void jce_editor_scene_render_streaming_teardown() { retirement.emplace_back("stream"); }
static void jce_editor_scene_render_refresh_content_context() { retirement.emplace_back("refresh"); }
static void jce_editor_bundle_pipeline_close(int *) { retirement.emplace_back("pipeline"); }
static void jce_bundle_unmount(void *,const char *) { CHECK(!g.rml_overlay.ui);retirement.emplace_back("unmount"); }
static void jce_bundle_catalog_close(void *) { CHECK(!g.rml_overlay.ui);retirement.emplace_back("catalog"); }
static void jce_bundle_file_close(void *) { CHECK(!g.rml_overlay.ui);retirement.emplace_back("bundle_file"); }
static void retire_fs(JceFileSystem *fs)
{
    CHECK(!g.rml_overlay.ui);retirement.emplace_back("fs");
    // Contain a failing missing-retire mutant without dereferencing its dead FS.
    if(g.rml_overlay.ui){g.rml_overlay.ui=nullptr;ui.content_fs=nullptr;}
    jce_fs_destroy(fs);
}
struct { JceFileSystem *fs=nullptr;void *cat=nullptr,*bf=nullptr;std::string active_bundle_id;int pipeline=0; } g_bm;
struct JceScene { int unused; };
static struct { JceScene *scene=nullptr; } s;
static std::vector<int> g_entity_order,g_entity_sidecar;
static uint64_t g_entity_order_gen=0;
static void jce_editor_scene_render_cancel_probe_capture() { retirement.emplace_back("probe"); }
static void jce_roots_invalidate() {}
static void jce_state_clear_selection() {}
static void jce_scene_destroy(JceScene *scene)
{ CHECK(!g.rml_overlay.ui);retirement.emplace_back("scene");delete scene; }
static JceScene *jce_scene_create() { return new JceScene; }
#define jce_fs_destroy retire_fs
#include JCE_GAME_DOCUMENT_LIFECYCLE_OWNER
#undef jce_fs_destroy

namespace {
const void *JCE_CALL pak_find(const JcePakArchive *p,const char *key) { return jce_pak_find(p,key); }
uint64_t JCE_CALL pak_size(const void *a) { return static_cast<const JcePakAsset *>(a)->original_size; }
size_t JCE_CALL pak_decode(const void *a,void *p,size_t n) { return jce_pak_decompress(static_cast<const JcePakAsset *>(a),p,n); }
const JceFsPakProvider provider{pak_find,pak_size,pak_decode};
struct Pak {
    JceFileSystem *fs = nullptr;
    JcePakArchive *pak = nullptr;
    explicit Pak(const char *document="bundle A",const char *bindings="bind A")
    {
        auto *writer=jce_archive_writer_create(nullptr); REQUIRE(writer);
        if (document) REQUIRE(jce_archive_writer_add(writer,"ui/hud.rml",document,std::strlen(document)));
        if (bindings) REQUIRE(jce_archive_writer_add(writer,"ui/hud.bindings",bindings,std::strlen(bindings)));
        REQUIRE(jce_archive_writer_add(writer,"other.txt","other",5));
        void *blob=nullptr;size_t bytes=0;
        REQUIRE(jce_archive_writer_finish(writer,&blob,&bytes));jce_archive_writer_destroy(writer);
        pak=jce_pak_open_owned(blob,bytes);REQUIRE(pak);
        fs=jce_fs_create();REQUIRE(fs);REQUIRE(jce_fs_mount_pak(fs,pak));
    }
    void activate() { jce_fs_set_active_policy(fs,JCE_FS_ACTIVE_ISOLATED); }
    ~Pak()
    {
        if(ui.content_fs==fs)jce_rml_scene_overlay_close(&g.rml_overlay);
        if(jce_fs_get_active()==fs)jce_fs_set_active(nullptr);
        jce_fs_destroy(fs);jce_pak_close(pak);
    }
};
struct Fixture {
    JceTestOwnedDirectory owned{"game_document"};
    const JceFsPakProvider *previous_provider = jce_fs_get_pak_provider();
    JceRenderer renderer;
    JceEditorSceneContentPaths paths;
    std::string host;
    Fixture()
    {
        REQUIRE(jce_fs_get_active()==nullptr);jce_fs_set_pak_provider(&provider);
        g={};ui={};content_epoch=1;g.renderer=&renderer;
        short_document_read=short_binding_read=false;
        retirement.clear();stop_retired=true;g_bm={};s={};
        host=owned.path("host");REQUIRE(jce_fs_host_create_directory(host.c_str()));
        REQUIRE(jce_fs_host_create_directory((host+"/ui").c_str()));
        REQUIRE(jce_fs_host_write_all((host+"/ui/hud.rml").c_str(),"host poison",11));
        REQUIRE(jce_fs_host_write_all((host+"/ui/hud.bindings").c_str(),"host binding",12));
        paths.particle_asset_root=host;
    }
    ~Fixture()
    {
        jce_rml_scene_overlay_close(&g.rml_overlay);
        if(s.scene){delete s.scene;s.scene=nullptr;}
        jce_fs_set_active(nullptr);jce_fs_set_pak_provider(previous_provider);
    }
};
}
TEST_CASE_FIXTURE(Fixture,"isolated Bundle document is loaded from admitted archive rather than host project")
{
    Pak bundle;bundle.activate();prepare_document(true,paths);
    CHECK(g.rml_overlay.ui != nullptr);CHECK(ui.opens==1);
    CHECK(ui.document=="bundle A");CHECK(ui.bindings=="bind A");
    CHECK(ui.fs_opens==1);CHECK(ui.content_fs==bundle.fs);CHECK(ui.content_policy==1u);
    for(int i=0;i<4;++i)prepare_document(true,paths);
    CHECK(ui.opens==1);CHECK(ui.destroys==0);
}
TEST_CASE_FIXTURE(Fixture,"loose host project retains existing document behavior")
{
    prepare_document(false,paths);REQUIRE(ui.opens==1);
    CHECK(ui.document=="host poison");CHECK(ui.bindings=="host binding");
    CHECK(ui.fs_opens==0);CHECK(ui.content_fs==nullptr);
    CHECK(ui.host_opens==1);CHECK(ui.host_root==host);
    prepare_document(false,paths);CHECK(ui.opens==1);
}
TEST_CASE_FIXTURE(Fixture,"different Bundle and scene epoch retire their previous document exactly once")
{
    Pak a("bundle A","bind A"),b("bundle B","bind B");
    a.activate();prepare_document(true,paths);REQUIRE(ui.opens==1);
    b.activate();prepare_document(true,paths);CHECK(ui.opens==2);CHECK(ui.destroys==1);CHECK(ui.document=="bundle B");
    ++content_epoch;prepare_document(true,paths);CHECK(ui.opens==3);CHECK(ui.destroys==2);
    prepare_document(true,paths);CHECK(ui.opens==3);
}
TEST_CASE_FIXTURE(Fixture,"missing and partial Bundle documents never use host poison or repeatedly initialize")
{
    Pak missing(nullptr,nullptr),partial("only document",nullptr);
    missing.activate();prepare_document(true,paths);prepare_document(true,paths);
    CHECK(ui.opens==0);CHECK(g.rml_overlay.ui==nullptr);
    partial.activate();prepare_document(true,paths);prepare_document(true,paths);
    CHECK(ui.opens==0);CHECK(g.rml_overlay.ui==nullptr);
}
TEST_CASE_FIXTURE(Fixture,"failed document creation is terminal until context changes or Play reset")
{
    Pak bundle;bundle.activate();ui.refuse=true;
    prepare_document(true,paths);prepare_document(true,paths);CHECK(ui.opens==1);CHECK(g.rml_overlay.ui==nullptr);
    ui.refuse=false;JceRuntime runtime;
    jce_editor_game_render_set_play_runtime(&runtime);prepare_document(true,paths);
    CHECK(ui.opens==2);CHECK(g.rml_overlay.ui!=nullptr);
    jce_editor_game_render_set_play_runtime(nullptr);CHECK(g.rml_overlay.ui==nullptr);CHECK(ui.destroys==1);
    prepare_document(true,paths);prepare_document(true,paths);CHECK(ui.opens==3);
}
TEST_CASE_FIXTURE(Fixture,"isolated archive miss refuses globally mounted PhysFS host directory")
{
    Pak missing(nullptr,nullptr);
    JceFileSystem *host_fs=jce_fs_create();REQUIRE(host_fs);
    REQUIRE(jce_fs_mount_dir(host_fs,"",host.c_str()));
    missing.activate();prepare_document(true,paths);
    CHECK(ui.opens==0);CHECK(g.rml_overlay.ui==nullptr);
    jce_fs_destroy(host_fs);
}
TEST_CASE_FIXTURE(Fixture,"same active FS address with a new scene epoch reloads replaced mounted archive")
{
    Pak a("bundle A","bind A"),b("bundle B","bind B");
    a.activate();prepare_document(true,paths);REQUIRE(ui.opens==1);
    REQUIRE(jce_fs_mount_pak(a.fs,b.pak));++content_epoch;
    prepare_document(true,paths);CHECK(ui.opens==2);CHECK(ui.destroys==1);CHECK(ui.document=="bundle B");
    // Both archives are borrowed by a.fs; retire before b's local archive owner.
    jce_editor_game_render_set_play_runtime(nullptr);
}

TEST_CASE_FIXTURE(Fixture,"an isolated missing FS refuses host content and recovers on a new active identity")
{
    prepare_document(true,paths);prepare_document(true,paths);
    CHECK(ui.opens==0);CHECK(ui.warnings==1);CHECK(g.rml_overlay.ui==nullptr);
    Pak bundle;bundle.activate();prepare_document(true,paths);
    CHECK(ui.opens==1);CHECK(ui.document=="bundle A");
}
TEST_CASE_FIXTURE(Fixture,"Bundle to loose to Bundle switches never combine document sources")
{
    Pak bundle;bundle.activate();prepare_document(true,paths);
    REQUIRE(ui.opens==1);CHECK(ui.document=="bundle A");
    prepare_document(false,paths);CHECK(ui.opens==2);CHECK(ui.destroys==1);
    CHECK(ui.document=="host poison");CHECK(ui.bindings=="host binding");
    prepare_document(true,paths);CHECK(ui.opens==3);CHECK(ui.destroys==2);
    CHECK(ui.document=="bundle A");CHECK(ui.bindings=="bind A");
    prepare_document(true,paths,640,360);CHECK(ui.opens==3);
}
TEST_CASE_FIXTURE(Fixture,"overlimit Bundle RML or bindings refuse creation once without a host fallback")
{
    const std::string oversized_document(1024u*1024u+1u,'d');
    Pak doc(oversized_document.c_str(),"bindings");doc.activate();
    prepare_document(true,paths);prepare_document(true,paths);
    CHECK(ui.opens==0);CHECK(ui.warnings==1);CHECK(g.rml_overlay.ui==nullptr);
    const std::string oversized_bindings(8193u,'b');
    Pak bindings("document",oversized_bindings.c_str());bindings.activate();
    prepare_document(true,paths);prepare_document(true,paths);
    CHECK(ui.opens==0);CHECK(ui.warnings==2);CHECK(g.rml_overlay.ui==nullptr);
}

TEST_CASE_FIXTURE(Fixture,"Edit document destroys its borrowed content UI before every Bundle release")
{
    Pak bundle;bundle.activate();prepare_document(true,paths);REQUIRE(g.rml_overlay.ui);
    REQUIRE(g.play_runtime==nullptr);ui.require_active_on_destroy=true;
    g_bm.fs=bundle.fs;g_bm.cat=reinterpret_cast<void*>(1);g_bm.bf=reinterpret_cast<void*>(2);
    g_bm.active_bundle_id="fixture";
    close_active_bundle_mount();bundle.fs=nullptr;
    CHECK(g.rml_overlay.ui==nullptr);CHECK(ui.destroys==1);CHECK(ui.live_fs_destroys==1);
    CHECK(jce_fs_get_active()==nullptr);CHECK(g.rml_checked==false);
    CHECK(retirement==std::vector<std::string>{"unmount","catalog","bundle_file","fs","pipeline","refresh"});
    close_active_bundle_mount();CHECK(ui.destroys==1);
}
TEST_CASE_FIXTURE(Fixture,"accepted scene destruction closes Edit document without detaching runtime or preview camera")
{
    Pak bundle;bundle.activate();prepare_document(true,paths);REQUIRE(g.rml_overlay.ui);
    JceRuntime runtime;g.play_runtime=&runtime;g.virtual_camera_active=true;
    s.scene=new JceScene;clear_scene_entities();
    CHECK(g.rml_overlay.ui==nullptr);CHECK(ui.destroys==1);CHECK(ui.live_fs_destroys==1);
    CHECK(g.play_runtime==&runtime);CHECK(g.virtual_camera_active==true);
    CHECK(jce_fs_get_active()==bundle.fs);CHECK(s.scene!=nullptr);
    prepare_document(true,paths);CHECK(ui.opens==2);
}
TEST_CASE_FIXTURE(Fixture,"failed Stop gate leaves outgoing Edit UI and content source intact")
{
    Pak bundle;bundle.activate();prepare_document(true,paths);REQUIRE(g.rml_overlay.ui);
    g_bm.fs=bundle.fs;stop_retired=false;
    CHECK(jce_state_close_bundle_preview()==false);
    CHECK(g.rml_overlay.ui!=nullptr);CHECK(ui.destroys==0);CHECK(jce_fs_get_active()==bundle.fs);
    CHECK(retirement==std::vector<std::string>{"stop"});
    stop_retired=true;ui.require_active_on_destroy=true;
    CHECK(jce_state_close_bundle_preview());bundle.fs=nullptr;
    CHECK(g.rml_overlay.ui==nullptr);CHECK(ui.live_fs_destroys==1);
}
TEST_CASE_FIXTURE(Fixture,"explicit null runtime detach also retires a never-played Edit document")
{
    Pak bundle;bundle.activate();prepare_document(true,paths);REQUIRE(g.rml_overlay.ui);
    REQUIRE(g.play_runtime==nullptr);
    jce_editor_game_render_set_play_runtime(nullptr);
    CHECK(g.rml_overlay.ui==nullptr);CHECK(ui.destroys==1);CHECK(ui.live_fs_destroys==1);
    jce_editor_game_render_set_play_runtime(nullptr);CHECK(ui.destroys==1);
}

TEST_CASE_FIXTURE(Fixture,"loose source binds its dependency root and retires it on root changes")
{
    prepare_document(false,paths);
    REQUIRE(g.rml_overlay.ui!=nullptr);
    CHECK(ui.host_root==host);CHECK(ui.host_opens==1);
    const std::string second=owned.path("second");
    REQUIRE(jce_fs_host_create_directory((second+"/ui").c_str()));
    REQUIRE(jce_fs_host_write_all((second+"/ui/hud.rml").c_str(),"second",6));
    REQUIRE(jce_fs_host_write_all((second+"/ui/hud.bindings").c_str(),"bind",4));
    paths.particle_asset_root=second;prepare_document(false,paths);
    CHECK(ui.host_root==second);CHECK(ui.host_opens==2);CHECK(ui.destroys==1);
    jce_editor_game_render_release_document_context();
    CHECK(ui.host_root.empty());CHECK_FALSE(g.rml_overlay.ui);
    prepare_document(false,paths);CHECK(ui.host_root==second);CHECK(ui.host_opens==3);
}

TEST_CASE_FIXTURE(Fixture,"loose source refuses incomplete initial document or bindings once")
{
    short_document_read=true;prepare_document(false,paths);
    CHECK_FALSE(g.rml_overlay.ui);CHECK(ui.opens==0);CHECK(ui.warnings==1);
    short_document_read=false;prepare_document(false,paths);
    CHECK(ui.opens==0);CHECK(ui.warnings==1);
    jce_editor_game_render_release_document_context();
    short_binding_read=true;prepare_document(false,paths);
    CHECK_FALSE(g.rml_overlay.ui);CHECK(ui.opens==0);CHECK(ui.warnings==2);
    short_binding_read=false;jce_editor_game_render_release_document_context();
    prepare_document(false,paths);CHECK(ui.opens==1);CHECK(ui.host_root==host);
}

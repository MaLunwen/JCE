#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "jce_drop_test_assert.h"
#include "jce_test_owned_directory.h"
#include "core/jce_editor_state.h"
#include "panels/jce_scene_external_drop.h"
#include "panels/jce_scene_view_internal.h"
#include "scene/jce_editor_scene_asset_cache.h"
#include "scene/jce_editor_scene_render.h"
#include "ui/jce_editor_panels.h"
#include <jce/middleware/scene/jce_scene.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_str.h>
#include <cstring>
#include <string>
#include <set>

namespace {
struct Ports {
    unsigned starts = 0, ends = 0, creates = 0, extractions = 0;
    unsigned textures = 0, materials = 0, focus = 0, pick = 1;
    JceTransform transform{};
    JceSkyboxComponent sky{};
    JceMeshRenderer mesh{};
    std::set<std::string> strings;
} ports;
void check_point(ImVec2 origin, ImVec2 size, ImVec2 point) {
    CHECK(origin.x == 15); CHECK(origin.y == 25); CHECK(size.x == 420); CHECK(size.y == 290);
    CHECK(point.x == 167); CHECK(point.y == 79);
}
uint32_t pick_entity_at_point(ImVec2 origin, ImVec2 size, ImVec2 point) {
    check_point(origin,size,point); return ports.pick;
}
bool compute_surface_hit(ImVec2 origin, ImVec2 size, ImVec2 point,float *hit) {
    check_point(origin,size,point);
    hit[0] = 4; hit[1] = 7; hit[2] = -2; return true;
}
JceMeshRenderer *find_mesh_renderer_component(uint32_t entity) { return entity ? &ports.mesh : nullptr; }
bool is_mesh_asset(const char *p) { return std::string(p).ends_with(".glb"); }
bool is_hdr_asset(const char *p) { return std::string(p).ends_with(".hdr"); }
bool is_texture_or_material_asset(const char *p) {
    return std::string(p).ends_with(".png") || std::string(p).ends_with(".MAT.JSON");
}
bool apply_material_asset_to_mesh_renderer(JceMeshRenderer *, const char *) { ++ports.materials; return true; }
int detect_texture_drop_slot(const char *) { return 3; }
void assign_texture_drop_to_mesh_renderer(JceMeshRenderer *, int slot, const char *) {
    CHECK(slot == 3); ++ports.textures;
}
const char *import_ensure_glb(const char *p, char *,size_t) { return p; }
}
uint32_t create_default_scene_entity(const char *,uint32_t, uint64_t, int) { ++ports.creates; return 17; }
bool jce_editor_scene_camera_get_entity_focus_bounds(uint32_t,float *,float *) { return false; }
void jce_editor_layout_request_focus_inspector() {}
void jce_state_begin_batch_edit() { ++ports.starts; }
void jce_state_end_batch_edit() { ++ports.ends; }
JceScene *jce_state_get_scene() { return reinterpret_cast<JceScene *>(&ports); }
int jce_state_get_entity_count() { return 0; }
bool jce_state_entity_exists(uint32_t) { return true; }
const char *jce_state_entity_name(uint32_t) { return "mesh"; }
uint32_t jce_state_get_entity_id_by_index(int) { return 1; }
JceEntity jce_state_to_ecs_entity(uint32_t id) { return id; }
void jce_state_select_entity(uint32_t id,bool) { ports.focus = id; }
uint32_t jce_state_create_entity(const char *,uint32_t) { ++ports.creates; return 17; }
void jce_state_add_component(uint32_t,uint64_t) {}
const char *jce_scene_intern(JceScene *,const char *s) { return ports.strings.emplace(s).first->c_str(); }
JceMeshRenderer *jce_scene_get_mesh_renderer(JceScene *,JceEntity) { return &ports.mesh; }
JceTransform *jce_scene_get_transform(JceScene *,JceEntity) { return &ports.transform; }
JceSkyboxComponent *jce_scene_get_skybox(JceScene *,JceEntity) { return &ports.sky; }
bool jce_scene_has_skybox(const JceScene *,JceEntity) { return false; }
JceSkeletalAnimatorComponent *jce_scene_get_skeletal_animator(JceScene *,JceEntity) { return nullptr; }
void jce_editor_scene_asset_cache_queue_material_extract(uint32_t,const char *,const char *) { ++ports.extractions; }
void jce_editor_inspector_request_sync() {}
bool jce_editor_probe_model_rig(const char *,bool *,bool *) { return false; }
const char *jce_editor_path_basename_view(const char *p) { return p; }
void jce_editor_path_strip_extension(char *) {}
void jce_editor_path_to_relative(char *out,size_t cap,const char *p) {
    const char *slash = strrchr(p, '/');
    snprintf(out,cap,"%s", slash ? slash+1 : p);
}
void jce_editor_console_log(const char *,...) {}
void jce_editor_console_log_level(JceConsoleLevel,const char *,...) {}
#include JCE_EXTERNAL_SCENE_COMMIT

TEST_CASE("actual shared asset commit scopes one undo operation and preserves the captured ray") {
    ports = {};
    JceTestOwnedDirectory directory{"external_scene_commit"};
    auto apply = [&](const char *p, bool replace = false) {
        auto path = directory.path(p);
        REQUIRE(jce_fs_host_write_all(path.c_str(),"x",1));
        return jce_scene_view_apply_drop(path.c_str(),{15,25},{420,290},{167,79},replace);
    };
    REQUIRE(apply("level.glb"));
    CHECK(ports.starts == 1); CHECK(ports.ends == 1);
    CHECK(ports.creates == 1); CHECK(ports.extractions == 1); CHECK(ports.focus == 17);
    CHECK(ports.transform.position.x == 4); CHECK(ports.transform.position.y == 7);
    CHECK(ports.transform.position.z == -2); CHECK(std::string(ports.mesh.mesh_path) == "level.glb");
    REQUIRE(apply("replacement.glb",true));
    CHECK(ports.creates == 1); CHECK(ports.focus == 1); CHECK(ports.extractions == 2);
    REQUIRE(apply("base.png")); CHECK(ports.textures == 1);
    REQUIRE(apply("rocks.MAT.JSON")); CHECK(ports.materials == 1);
    REQUIRE(apply("sky.hdr")); CHECK(std::string(ports.sky.hdr_path) == "sky.hdr");
    CHECK(ports.sky.exposure == 1); CHECK(ports.starts == 5); CHECK(ports.ends == 5);
    ports.pick = 0;
    CHECK_FALSE(apply("base.png")); CHECK_FALSE(apply("unsupported.txt"));
    CHECK(ports.starts == 5); CHECK(ports.ends == 5);
}

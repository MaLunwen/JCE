#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "jce_test_owned_directory.h"
#include "scene/jce_asset_path_index.h"
#include <jce/middleware/scene/jce_scene.h>
#include <jce/middleware/scene/jce_material_override.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_str.h>
#include <jce/renderer/jce_pbr_material.h>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

/* Real Core host files/path operations and the complete production fuzzy index.
 * Only ECS, material backfill and the resolver's recursive-walk entry are ports.
 * That walk port delegates to the real index, its unchanged first fast path. */
static std::string asset_root, material_loaded;
static unsigned fuzzy_calls, material_calls;
// Compare complete fixture identities; only platform separators are equivalent.
// No basename stripping, case folding, dot removal or directory relaxation.
static std::string separator_identity(std::string path)
{
    for (char &c : path) if (c == '\\') c = '/';
    return path;
}
static JceMeshRenderer renderer;
static std::deque<std::string> interned;
struct { JceScene *scene = reinterpret_cast<JceScene *>(1); } s;
struct { char scene_dir[512]{}; } s_cache;
extern "C" const char *jce_editor_assets_get_project(void) { return asset_root.c_str(); }
extern "C" void jce_ui_canvas_invalidate_resources(void) {}
extern "C" JceMeshRenderer *jce_scene_get_mesh_renderer(JceScene *, JceEntity) { return &renderer; }
extern "C" const char *jce_scene_intern(JceScene *, const char *value)
{
    interned.emplace_back(value); return interned.back().c_str();
}
extern "C" void jce_scene_each_entity(JceScene *sc, JceEntityCallback cb, void *ud) { cb(sc, 1, ud); }
extern "C" bool jce_pbr_material_load_json(const char *path, JcePbrMaterial *, char[5][256])
{
    ++material_calls; material_loaded = path; return false;
}
extern "C" void jce_mesh_renderer_apply_material_pbr(JceMeshRenderer *, const JcePbrMaterial *) {}
extern "C" const char *jce_editor_path_basename_view(const char *);
extern "C" void jce_editor_path_trim_to_parent(char *);
void jce_editor_scene_set_scene_dir(const char *dir)
{
    std::snprintf(s_cache.scene_dir, sizeof(s_cache.scene_dir), "%s", dir);
}
const std::vector<std::string> &collect_scene_roots()
{
    static std::vector<std::string> roots;
    roots = {s_cache.scene_dir, asset_root}; return roots;
}
namespace jce_asset_name { std::string lower_copy(const std::string &); }
std::string lower_copy(const std::string &s) { return jce_asset_name::lower_copy(s); }
bool find_file_by_name_recursive(const std::vector<std::string> &, const std::string &name,
                                  int, char *out, size_t cap)
{
    ++fuzzy_calls;
    return jce_asset_path_index_lookup(name.c_str(), out, static_cast<int>(cap));
}
#define LOG_INFO(...) ((void)0)
#include JCE_TEST_SCENE_PATH_REPAIR_BODY
#undef LOG_INFO
extern "C" bool jce_editor_scene_asset_cache_resolve_mesh_path(const char *p, char *out, int cap)
{
    return resolve_mesh_file_path(p, out, static_cast<size_t>(cap));
}
extern "C" bool jce_editor_scene_asset_cache_resolve_material_path(const char *p, char *out, int cap)
{
    return resolve_material_file_path(p, out, static_cast<size_t>(cap));
}

struct Fixture {
    JceTestOwnedDirectory owned{"_ut_scene_path_repair"};
    std::string assets = owned.root + "/assets";
    Fixture()
    {
        REQUIRE(jce_fs_get_active() == nullptr);
        asset_root = assets;
        REQUIRE(jce_fs_host_create_directory((assets + "/scenes").c_str()));
        REQUIRE(jce_fs_host_create_directory((assets + "/art10").c_str()));
        REQUIRE(jce_fs_host_create_directory((assets + "/rock14").c_str()));
        file("art10/Replace_90015.glb", "old-geometry");
        file("rock14/Replace_90015.glb", "authored-geometry");
        file("art10/surface.mat.json", "old-material");
        file("rock14/surface.mat.json", "authored-material");
        file("rock14/unique.glb", "unique");
        file("rock14/unique.mat.json", "unique-material");
        jce_asset_path_index_clear();
        REQUIRE(jce_asset_path_index_rebuild(assets.c_str()) >= 6);
        update_scene_dir_from_path((assets + "/scenes/fixture.scene.json").c_str());
        REQUIRE(std::string(s_cache.scene_dir) == assets);
        renderer = {}; renderer.mesh_path = ""; renderer.material_path = "";
        interned.clear(); material_loaded.clear(); fuzzy_calls = material_calls = 0;
    }
    void file(const char *rel, const char *bytes)
    {
        REQUIRE(jce_fs_host_write_all((assets + "/" + rel).c_str(), bytes, std::strlen(bytes)));
    }
    ~Fixture() { jce_asset_path_index_clear(); asset_root.clear(); }
    PathRepairCtx repair() { PathRepairCtx ctx{}; repair_paths_cb(s.scene, 1, &ctx); return ctx; }
};
TEST_CASE("real Scenes-parent owner selects asset root for both spellings")
{
    Fixture f;
    update_scene_dir_from_path((f.assets + "/Scenes/fixture.scene.json").c_str());
    CHECK(std::string(s_cache.scene_dir) == f.assets);
    update_scene_dir_from_path((f.assets + "/scenes/fixture.scene.json").c_str());
    CHECK(std::string(s_cache.scene_dir) == f.assets);
}
TEST_CASE("existing relative mesh beats shorter duplicate basename")
{
    Fixture f; char wrong[512];
    REQUIRE(jce_asset_path_index_lookup("rock14/Replace_90015.glb", wrong, sizeof(wrong)));
    CHECK(separator_identity(wrong) == separator_identity(f.assets + "/art10/Replace_90015.glb")); // explicit old alias
    CHECK(separator_identity(wrong) != separator_identity(f.assets + "/rock14/Replace_90015.glb"));
    CHECK_FALSE(jce_fs_host_exists_file("rock14/Replace_90015.glb"));
    renderer.mesh_path = "rock14/Replace_90015.glb";
    const std::string collider = "rock14/Replace_90015.glb";
    const auto result = f.repair();
    CHECK(std::string(renderer.mesh_path) == f.assets + "/rock14/Replace_90015.glb");
    CHECK(result.mesh_repaired == 1); CHECK(fuzzy_calls == 0);
    CHECK(collider == "rock14/Replace_90015.glb");
}
TEST_CASE("existing relative material uses the exact root before duplicate basename")
{
    Fixture f; renderer.material_path = "rock14/surface.mat.json";
    const auto result = f.repair();
    CHECK(std::string(renderer.material_path) == f.assets + "/rock14/surface.mat.json");
    CHECK(result.mat_repaired == 1); CHECK(fuzzy_calls == 0);
    CHECK(material_calls == 1); CHECK(material_loaded == renderer.material_path);
}
TEST_CASE("absolute existing assets remain unchanged and do not use fuzzy lookup")
{
    Fixture f; const auto mesh = f.assets + "/rock14/Replace_90015.glb";
    const auto material = f.assets + "/rock14/surface.mat.json";
    renderer.mesh_path = mesh.c_str(); renderer.material_path = material.c_str();
    const auto result = f.repair();
    CHECK(renderer.mesh_path == mesh.c_str()); CHECK(renderer.material_path == material.c_str());
    CHECK(result.mesh_repaired == 0); CHECK(result.mat_repaired == 0); CHECK(fuzzy_calls == 0);
    CHECK(material_loaded == material);
}
TEST_CASE("missing exact paths retain legacy unique basename fallback")
{
    Fixture f; renderer.mesh_path = "moved/unique.glb";
    renderer.material_path = "moved/unique.mat.json";
    const auto result = f.repair();
    CHECK(separator_identity(renderer.mesh_path) == separator_identity(f.assets + "/rock14/unique.glb"));
    CHECK(separator_identity(renderer.material_path) == separator_identity(f.assets + "/rock14/unique.mat.json"));
    CHECK(result.mesh_repaired == 1); CHECK(result.mat_repaired == 1);
}
TEST_CASE("truly nonexistent and empty references are not fabricated")
{
    Fixture f; renderer.mesh_path = "missing/absent.glb";
    renderer.material_path = "missing/absent.mat.json";
    const auto result = f.repair();
    CHECK(std::string(renderer.mesh_path) == "missing/absent.glb");
    CHECK(std::string(renderer.material_path) == "missing/absent.mat.json");
    CHECK(result.mesh_repaired == 0); CHECK(result.mat_repaired == 0); CHECK(material_calls == 0);
    renderer.mesh_path = ""; renderer.material_path = "";
    CHECK(f.repair().mesh_repaired == 0);
}

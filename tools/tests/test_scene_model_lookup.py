"""Run the public passive model lookups against real colliding FNV paths."""
from pathlib import Path
import unittest

from test_canvas_transparent_draw import production_function
from test_material_owned_cleanup import execute

ROOT = Path(__file__).resolve().parents[2]

class PassiveModelLookup(unittest.TestCase):
    def test_collision_eviction_and_pending_model(self):
        text = (ROOT / "engine/src/middleware/scene/jce_scene_renderer.c").read_text(encoding="utf-8")
        signatures = (
            "static uint32_t sr_path_hash(",
            "static int sr_model_cache_slot_of(",
            "struct JceModel *jce_scene_renderer_get_model(",
            "uint64_t jce_scene_renderer_model_path_vram_bytes(",
        )
        execute(self, PORTS + "\n".join(production_function(text, sig) for sig in signatures) + CHECKS)

PORTS = r"""
#include "jce/os/core/jce_hash.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
struct JceModel { int id; };
typedef struct {
    const char *path;
    uint32_t path_hash;
    struct JceModel *model;
    uint64_t vram_bytes;
} SrModelCache;
typedef struct {
    SrModelCache **model_cache;
    uint32_t model_cache_capacity, model_cache_used;
    SrModelCache *model_lookup_hint;
} JceSceneRenderer;
#define JCE_FREE free
#define JCE_CALLOC calloc
#define SR_MODEL_CACHE_MAX 64u
#define SR_MODEL_CACHE_INITIAL 8u
#include "middleware/scene/jce_sr_model_table.h"
"""

CHECKS = r"""
int main(void)
{
    struct JceModel first_model = {1}, second_model = {2};
    SrModelCache first = {"costarring", sr_path_hash("costarring"), &first_model, 64};
    SrModelCache second = {"liquid", sr_path_hash("liquid"), &second_model, 128};
    JceSceneRenderer scene = {0};
    assert(!jce_scene_renderer_get_model(NULL, first.path));
    assert(!jce_scene_renderer_get_model(&scene, first.path));
    assert(!jce_scene_renderer_model_path_vram_bytes(NULL, first.path));
    assert(sr_model_table_prepare_new_key(&scene));
    assert(first.path_hash == second.path_hash);
    uint32_t pos = first.path_hash % scene.model_cache_capacity;
    scene.model_cache[pos] = &first;
    scene.model_cache[(pos + 1) % scene.model_cache_capacity] = &second;
    scene.model_cache_used = 2;
    scene.model_lookup_hint = &first;
    assert(jce_scene_renderer_get_model(&scene, first.path) == &first_model);
    assert(jce_scene_renderer_get_model(&scene, second.path) == &second_model);
    assert(jce_scene_renderer_model_path_vram_bytes(&scene, second.path) == 128);
    assert(!jce_scene_renderer_get_model(&scene, "missing"));
    assert(!jce_scene_renderer_get_model(&scene, NULL));
    assert(!jce_scene_renderer_model_path_vram_bytes(&scene, ""));
    assert(scene.model_cache_used == 2 && scene.model_lookup_hint == &first);
    assert(sr_model_table_unlink(&scene, pos) == &first);
    assert(!jce_scene_renderer_get_model(&scene, first.path));
    assert(jce_scene_renderer_get_model(&scene, second.path) == &second_model);
    second.model = NULL;
    assert(!jce_scene_renderer_get_model(&scene, second.path));
    assert(!jce_scene_renderer_model_path_vram_bytes(&scene, second.path));
    assert(scene.model_cache_used == 1 && !scene.model_lookup_hint);
    free(scene.model_cache);
    return 0;
}
"""

if __name__ == "__main__":
    unittest.main()

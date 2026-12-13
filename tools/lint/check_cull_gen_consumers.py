#!/usr/bin/env python3
"""
check_cull_gen_consumers.py -- keep the cull-invalidation opt-in honest.

Background (2026-07-26).  The entity-cull freeze in jce_scene_renderer.c keys
on jce_scene_get_cull_data_gen(), which exists so that changing a component
FIELD the cull table memoizes (casts_shadow, light parameters, ...) rebuilds
the table instead of serving the stale value forever.

That generation was first bumped from the JCE_COMP_IMPL accessor macros, i.e.
by all 92 components, on the theory that a blanket signal cannot be forgotten.
It made the generation useless as a cache key: any script writing any
component every frame -- a UI fill, a line colour, a material tint -- changed
it, so both the freeze and its incremental-repair path died every frame and
the entire entity cull rebuilt from scratch.

It is now opt-in, scoped to the components jce_sr_cull.c actually reads.  The
hazard of an opt-in is the opposite one: someone adds a seventh read to the
cull pass and the freeze silently serves stale data for it.  This lint closes
that gap by deriving the required set from the cull source itself.

The pass and its private grid owner must read components with a visible
generation update in the setter or a documented independent signal. This
lexical check verifies wiring. Field comparisons need runtime tests.

Usage:
  python tools/lint/check_cull_gen_consumers.py
  # exits 0 if clean, 1 naming the component and what to do.
"""

import pathlib
import re
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
CULL_SOURCE = ROOT / "engine/src/middleware/scene/jce_sr_cull.c"
SCENE_SOURCE = ROOT / "engine/src/middleware/scene/jce_scene.c"

# Reads whose invalidation is already guaranteed by another generation.
# Keyed by the jce_scene_get_<name> suffix; the value is the reason, which is
# printed when the entry is used so a future reader can re-check the claim.
COVERED_ELSEWHERE = {
    "transform": "transform edits bump xform_counter, which the freeze keys on",
    "world_matrix": "derived from transforms; same xform_counter signal",
    "xform_counter": "scene-level accessor, not a component: it IS the signal",
}

# Convenience accessors whose COMPONENT is declared under a different name.
# jce_scene_get_entity_layer() reads JceLayerComponent, declared as
# `JCE_COMP_IMPL(JceLayerComponent, layer_component)` -- so keying on the
# getter suffix alone reported "entity_layer has no bump" while the component
# it reads was bumping correctly, and the only way to satisfy it would have
# been an exemption that was not true.  Alias, do not exempt.
GETTER_ALIASES = {
    "entity_layer": "layer_component",
}

GETTER = re.compile(r"\bjce_scene_get_([a-z0-9_]+)\s*\(")
# A declaration line such as: JCE_COMP_IMPL(JcePointLight,  point_light)
DECL = re.compile(r"^JCE_COMP_IMPL[A-Z_]*\(\s*\w+\s*,\s*([a-z0-9_]+)\s*\)")


def uncomment(text):
    text = re.sub(r"\\\n", " ", text)
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def components_read_by_cull():
    text = uncomment(CULL_SOURCE.read_text(encoding="utf-8"))
    grid = CULL_SOURCE.with_name("jce_sr_cull_grid.inc.h")
    if f'#include "{grid.name}"' in text:
        text += "\n" + uncomment(grid.read_text(encoding="utf-8"))
    return {GETTER_ALIASES.get(m.group(1), m.group(1)) for m in GETTER.finditer(text)}


def mesh_store_bumps(source):
    """The material macro emits the getter. Its setter lives in the included owner."""
    owner = SCENE_SOURCE.with_name("jce_scene_mesh_access.inc.h")
    if f'#include "{owner.name}"' not in source or not owner.is_file():
        return False
    text = uncomment(owner.read_text(encoding="utf-8"))
    setter = re.search(r"\bvoid\s+jce_scene_set_mesh_renderer\([^{}]*\)\s*\{([^{}]*)\}", text)
    store = re.search(r"\bvoid\s+jce_scene_internal_store_mesh\([^{}]*\)\s*\{([^{}]*)\}", text)
    if not setter or not store:
        return False
    body = re.sub(r"\s+", "", store[1])
    return (re.sub(r"\s+", "", setter[1]) == "jce_scene_internal_store_mesh(s,e,value,false);"
            and "JCE_SCENE_COMPONENT_SET(s,re,JceMeshRenderer,&next);"
                "jce_scene_invalidate_entity_material(s,e);++s->cull_data_gen;" in body)


def components_that_bump():
    """Recognize the setter wiring at each declaration. Unknown definitions fail closed."""
    source = uncomment(SCENE_SOURCE.read_text(encoding="utf-8"))
    defines = {}
    bumping = set()
    for line in source.splitlines():
        match = re.match(r"^\s*#\s*(define|undef)\s+(JCE_COMP_\w+)(.*)$", line)
        if match:
            defines[match[2]] = re.sub(r"\s+", "", match[3]) if match[1] == "define" else ""
            continue
        decl = DECL.match(line)
        if not decl:
            continue
        name = decl[1]
        if line.startswith("JCE_COMP_IMPL_MATERIAL("):
            if name == "mesh_renderer" and mesh_store_bumps(source):
                bumping.add(name)
            continue
        impl = defines.get("JCE_COMP_IMPL", "")
        if not line.startswith("JCE_COMP_IMPL(") or "JCE_COMP_CULL_APPLY(s);" not in impl:
            continue
        bump = defines.get("JCE_COMP_CULL_BUMP", "")
        if not (bump == "(s)((s)->cull_data_gen++)" or
                bump == "(s)do{++(s)->cull_data_gen;if(_existing_light)++(s)->cull_metadata_exempt;}while(0)"):
            continue
        apply = defines.get("JCE_COMP_CULL_APPLY", "")
        if apply == "(s)JCE_COMP_CULL_BUMP(s)":
            bumping.add(name)
        elif (name == "point_light"
              and apply == "(s)do{if(_point_light_cull_changed)JCE_COMP_CULL_BUMP(s);}while(0)"
              and "JCE_COMP_CULL_PREPARE(s,re,TYPE,v);" in impl
              and "constbool_point_light_cull_changed=scene_point_light_cull_changed("
                  "ecs_get((s)->world,(re),TYPE),(v));" in defines.get("JCE_COMP_CULL_PREPARE", "")):
            bumping.add(name)
    return bumping


def main():
    for path in (CULL_SOURCE, SCENE_SOURCE):
        if not path.is_file():
            print(f"cull-gen consumer check: SKIPPED (missing {path})")
            return 0

    read = components_read_by_cull()
    bumping = components_that_bump()

    if not bumping:
        print("cull-gen consumer check: FAILED")
        print("  no component is declared with JCE_COMP_CULL_BUMP enabled;"
              " the entity-cull freeze can never be invalidated by a field edit")
        return 1

    missing = sorted(read - bumping - set(COVERED_ELSEWHERE))
    if missing:
        print("cull-gen consumer check: FAILED")
        print("(jce_sr_cull.c reads a component whose writes do not invalidate"
              " the cull freeze, so edits to its fields will be ignored)")
        for name in missing:
            print(f"  {name}: wrap its JCE_COMP_IMPL* declaration in"
                  f" jce_scene.c with JCE_COMP_CULL_BUMP enabled,"
                  f" or add it to COVERED_ELSEWHERE with the signal that"
                  f" covers it")
        return 1

    unused = sorted(bumping - read)
    if unused:
        # Not fatal: a component may be cached by a cull helper in another
        # file. Report it so the opt-in list does not silently grow stale.
        print("cull-gen consumer check: OK (with notes)")
        print("  these bump the cull generation but jce_sr_cull.c does not"
              " read them; drop them if nothing else caches their fields:")
        for name in unused:
            print(f"    {name}")
        return 0

    print(f"cull-gen consumer check: OK"
          f" ({len(bumping)} cull-relevant components opt in;"
          f" {len(read - set(COVERED_ELSEWHERE))} read by the cull pass)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

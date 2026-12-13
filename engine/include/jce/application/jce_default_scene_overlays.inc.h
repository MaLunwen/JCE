/* Camera and physics debug overlays for both stock scene draw paths.
 * Included by jce_default_main.inc.h after its application state. */
#ifndef JCE_DEFAULT_SCENE_OVERLAYS_INC_H
#define JCE_DEFAULT_SCENE_OVERLAYS_INC_H

/* ── Collider overlay in the SHIPPED build ───────────────────────────────
 *
 * The capability was public on both sides and reachable from neither.
 * jce_physics_debug.h has had the flag set, the line-sink installer and the
 * flush since P3-C.5, and jce_debug_draw.h has had the sink itself -- but the
 * only installer and the only flusher in the whole tree lived in
 * editor/src/panels/jce_panel_physics_debugger.cpp and
 * editor/src/scene/jce_scene_render_draw.cpp.  A packaged game therefore had
 * no way to draw a collider without the developer writing the trampoline
 * themselves, which is the one thing a shipped build cannot be asked to do
 * when the bug only reproduces there.
 *
 * ONE function for BOTH render paths, for the reason the camera-overlay
 * helper below states: a debug overlay wired into the postfx path and not the
 * direct one would be a tool that works or not depending on whether the scene
 * happens to author a postfx chain -- which is exactly the kind of "it did not
 * reproduce for me" this exists to end.
 */
static void jce_default_main_physics_debug_line(jce_vec3 from, jce_vec3 to,
                                                uint32_t abgr, void *ud)
{
    (void)ud;
    jce_debug_draw_line(from, to, abgr);
}

/* JCE_PHYSICS_DEBUG=wireframe,aabb,contacts,constraints,normals | all | 1
 *
 * An environment variable and not a command-line flag because a shipped game
 * is a WIN32 process launched by a shortcut or a store client, where nobody
 * gets to append argv -- the same reason JCE_LOG_FILE is one.  Unknown names
 * are ignored rather than fatal: a typo in a debugging aid must not stop the
 * game it was meant to help you look at. */
static uint32_t jce_default_main_physics_debug_env_flags(void)
{
    const char *spec = getenv("JCE_PHYSICS_DEBUG");
    if (!spec || !spec[0]) return 0u;

    static const struct { const char *name; uint32_t bit; } kNames[] = {
        { "wireframe",   JCE_PHYS_DBG_WIREFRAME   },
        { "aabb",        JCE_PHYS_DBG_AABB        },
        { "contacts",    JCE_PHYS_DBG_CONTACTS    },
        { "constraints", JCE_PHYS_DBG_CONSTRAINTS },
        { "normals",     JCE_PHYS_DBG_NORMALS     },
        { "all",         JCE_PHYS_DBG_ALL         },
    };

    uint32_t flags = 0u;
    const char *p = spec;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') ++p;
        const char *tok = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') ++p;
        const size_t n = (size_t)(p - tok);
        if (n == 0) continue;
        /* "1" / "on" / "true" mean the one everybody wants: the wireframe. */
        if ((n == 1 && tok[0] == '1') ||
            (n == 2 && strncmp(tok, "on", 2) == 0) ||
            (n == 4 && strncmp(tok, "true", 4) == 0)) {
            flags |= JCE_PHYS_DBG_WIREFRAME;
            continue;
        }
        for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; ++i)
            if (strlen(kNames[i].name) == n &&
                strncmp(tok, kNames[i].name, n) == 0) {
                flags |= kNames[i].bit;
                break;
            }
    }
    return flags;
}

static void jce_default_main_physics_debug(uint16_t view,
                                           const JceServices *svc)
{
    static int armed = 0;
    if (!armed) {
        armed = 1;
        /* THE SINK GOES IN UNCONDITIONALLY, before the flag check below: a
         * game that calls jce_physics_debug_set_flags() from its own code --
         * a cheat menu, a dev build's F-key -- has to get lines too, and it
         * cannot install a sink it does not know about.  The cost of an
         * installed sink with flags==NONE is the branch inside
         * jce_physics_debug_flush, which that header documents as cheap. */
        jce_physics_debug_set_line_sink(jce_default_main_physics_debug_line,
                                        NULL);
        const uint32_t env = jce_default_main_physics_debug_env_flags();
        /* The environment does not override a game that already chose. */
        if (env != 0u && jce_physics_debug_get_flags() == 0u)
            jce_physics_debug_set_flags(env);
    }

    if (jce_physics_debug_get_flags() == 0u) return;
    JcePhysicsWorld *pw = s_runtime_host.runtime ? jce_runtime_physics(s_runtime_host.runtime) : NULL;
    if (!pw || !svc || !svc->renderer) return;
    jce_physics_debug_flush(pw);
    jce_debug_draw_flush(view, svc->renderer);
}

/* Draw the authored stack's overlay cameras over a base render that just
 * happened.  ONE function for BOTH of this file's render paths: a stack wired
 * into the postfx path and not the direct one would be a game that looks
 * different depending on whether the scene authored a postfx chain. */
static void jce_default_main_render_camera_overlays(
    uint16_t base, const JceSceneRenderConfig *base_cfg)
{
    if (!s_scene_renderer || !s_scene || s_camera_overlay_count == 0u ||
        !base_cfg)
        return;

    if (!s_camera_overlay_cam) {
        JceCameraDesc d;
        memset(&d, 0, sizeof d);
        d.position   = jce_v3(0.0f, 0.0f, 0.0f);
        d.target     = jce_v3(0.0f, 0.0f, -1.0f);
        d.up         = jce_v3(0.0f, 1.0f, 0.0f);
        d.fov_deg    = 60.0f;
        d.near_plane = 0.1f;
        d.far_plane  = 1000.0f;
        s_camera_overlay_cam = jce_camera_create(&d);
        if (!s_camera_overlay_cam) return;
    }

    for (uint8_t oi = 0; oi < s_camera_overlay_count; ++oi) {
        JceSceneRenderConfig ocfg;
        if (!jce_scene_camera_apply_pose(s_camera_overlay_cam,
                                         &s_camera_overlays[oi]))
            continue;
        ocfg = *base_cfg;
        ocfg.camera_culling_mask = s_camera_overlays[oi].culling_mask;
        ocfg.camera_clear_mode   = s_camera_overlays[oi].clear_mode;
        jce_scene_renderer_render_camera_overlay(
            s_scene_renderer, s_scene, s_camera_overlay_cam, base, oi,
            s_last_dt, &ocfg);
    }
}

#endif

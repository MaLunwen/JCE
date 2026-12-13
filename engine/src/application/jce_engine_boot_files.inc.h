/* Boot-time config, renderer preference and action-map file resolution. */
static void jce_select_config_path(char *out_path, size_t out_size)
{
    const char *cwd_cfg = ".config/jce.ini";
    const char *base = SDL_GetBasePath();

    out_path[0] = '\0';

    if (g_config_path_override[0]) {
        snprintf(out_path, out_size, "%s", g_config_path_override);
        return;
    }

    if (jce_path_exists(cwd_cfg)) {
        snprintf(out_path, out_size, "%s", cwd_cfg);
        return;
    }

    snprintf(out_path, out_size, "%s.config/jce.ini", base ? base : "");
}


bool jce_engine_forget_resolved_backend(void)
{
    char      cfg_path[512];
    JceConfig cfg = jce_config_defaults();

    jce_select_config_path(cfg_path, sizeof(cfg_path));
    jce_config_load(&cfg, cfg_path);

    /* Already undecided: nothing to do, and rewriting the file to say the same
     * thing would look like a change to anyone watching mtimes. */
    if (cfg.renderer_backend_resolved == JCE_BACKEND_AUTO)
        return true;

    {
        /* Read the name BEFORE clearing it -- the first cut logged the field
         * after the assignment and would have reported "Auto is still
         * remembered". */
        const char *was =
            jce_renderer_backend_name(cfg.renderer_backend_resolved);
        cfg.renderer_backend_resolved = JCE_BACKEND_AUTO;
        if (!jce_config_save(&cfg, cfg_path)) {
            LOG_WARN(LOG_TAG, "renderer: could not rewrite %s, so %s is still "
                     "remembered", cfg_path, was);
            return false;
        }
        LOG_INFO(LOG_TAG, "renderer: forgot %s; the next launch will walk the "
                 "platform chain again", was);
    }
    return true;
}

/* QW-input-actions — locate the project action-map authored by the editor. */
static void jce_select_input_actions_path(char *out_path, size_t out_size)
{
    out_path[0] = '\0';

    const char *cwd_actions = ".jce/input_actions.json";
    if (jce_path_exists(cwd_actions)) {
        snprintf(out_path, out_size, "%s", cwd_actions);
        return;
    }

}

static void jce_select_user_input_actions_path(char *out_path, size_t out_size)
{
    out_path[0] = '\0';
    char home[512];
    if (jce_host_get_user_folder(JCE_USER_FOLDER_HOME, home, sizeof(home))) {
        size_t hl = strlen(home);
        while (hl > 0 && (home[hl - 1] == '/' || home[hl - 1] == '\\'))
            home[--hl] = '\0';
        snprintf(out_path, out_size, "%s/.jce/input_actions.json", home);
    }
}

#define JCE_INPUT_ACTIONS_MAX_BYTES (256u * 1024u)

/* Secure Dist archives deliberately omit debug paths and key the archive
 * index.  Keep this engine-owned bootstrap address out of the executable's
 * static string table as well: otherwise a release can pass archive
 * encryption/authentication while still disclosing one protected virtual
 * path through the loader's own literal.  This raises static-analysis cost;
 * it is not a substitute for the authenticated archive. */
static void jce_input_actions_pak_path(char out_path[28])
{
    static const volatile uint8_t encoded[27] = {
        0xd4, 0xa1, 0x95, 0x8a, 0x72, 0x56, 0x32, 0x01, 0xa0,
        0xc5, 0xa7, 0x96, 0x76, 0x54, 0x62, 0x3b, 0x14, 0xe0,
        0xd8, 0xa1, 0x85, 0x7b, 0x0b, 0x28, 0x2c, 0x13, 0xf7
    };
    const size_t encoded_size = sizeof(encoded) / sizeof(encoded[0]);
    size_t i;

    for (i = 0; i < encoded_size; ++i) {
        uint8_t mask = (uint8_t)(0xa7u + (uint8_t)(i * 29u));
        out_path[i] = (char)(encoded[i] ^ mask);
    }
    out_path[encoded_size] = '\0';
}

static JceInputActions *jce_actions_load_pak(const JcePakArchive *pak)
{
    char path[28];
    const JcePakAsset *asset;
    size_t i;

    if (!pak)
        return NULL;
    jce_input_actions_pak_path(path);
    asset = jce_pak_find(pak, path);
    for (i = 0; i < sizeof(path); ++i)
        ((volatile char *)path)[i] = '\0';
    if (!asset || asset->original_size == 0 ||
        asset->original_size > JCE_INPUT_ACTIONS_MAX_BYTES)
        return NULL;

    const size_t size = (size_t)asset->original_size;
    void *bytes = JCE_MALLOC(size);
    if (!bytes)
        return NULL;
    const size_t written = jce_pak_decompress(asset, bytes, size);
    JceInputActions *actions = written == size
        ? jce_actions_load_memory(bytes, size) : NULL;
    JCE_FREE(bytes);
    return actions;
}

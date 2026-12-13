/* Installed C99 linkage and ownership checks; no storage or graphics. */
#include <jce/api.h>

#include <stdio.h>
#include <string.h>

/* Resolve every additive carrier symbol from the installed archive. Actual
 * positive source/Bundle/startup ownership has its separate native fixtures. */
static bool installed_identity_carriers(void)
{
    char out[JCE_PROJECT_IDENTITY_CAPACITY];
    JceRuntime *runtime;
    out[0] = 'x';
    if (jce_project_read_identity(NULL, out, sizeof out) !=
            JCE_PROJECT_IDENTITY_INVALID || out[0] != '\0') return false;
    out[0] = 'x';
    if (jce_bundle_file_project_identity(NULL, out, sizeof out) !=
            JCE_PROJECT_IDENTITY_INVALID || out[0] != '\0') return false;
    out[0] = 'x';
    if (jce_bundle_catalog_project_identity(NULL, "absent", out, sizeof out) !=
            JCE_PROJECT_IDENTITY_INVALID || out[0] != '\0') return false;
    out[0] = 'x';
    if (jce_runtime_boot_project_identity_load_pak(NULL, out, sizeof out) !=
            JCE_PROJECT_IDENTITY_INVALID || out[0] != '\0') return false;
    out[0] = 'x';
    if (jce_runtime_project_identity(NULL, out, sizeof out) !=
            JCE_PROJECT_IDENTITY_INVALID || out[0] != '\0') return false;
    runtime = jce_runtime_create_with_identity(NULL, NULL, NULL, 0,
        JCE_PROJECT_IDENTITY_ABSENT, NULL, 0);
    if (runtime) { jce_runtime_destroy(runtime); return false; }
    return true;
}

bool jce_smoke_json_identity(void)
{
    static const char metadata[] =
        "{\"project_id\":\"0123456789abcdef0123456789abcdef\"}";
    static const char expected[] = "0123456789abcdef0123456789abcdef";
    static const char other[] = "1123456789abcdef0123456789abcdef";
    static const char absent[] = "{\"name\":\"sdk smoke\"}";
    JceJsonParserLease *first = NULL, *second = NULL;
    JceJson *tree = NULL;
    char identity[JCE_PROJECT_IDENTITY_CAPACITY];
    bool ok = false;

    first = jce_json_parser_acquire();
    if (!first) goto done;
    second = jce_json_parser_acquire();
    if (!second) goto done;
    jce_json_parser_release(&first);
    if (first) goto done;
    jce_json_parser_release(&first);
    tree = jce_json_parse_strict(metadata, sizeof metadata - 1u);
    if (!tree) goto done;
    if (jce_project_identity_parse_json(metadata, sizeof metadata - 1u,
            identity, sizeof identity) != JCE_PROJECT_IDENTITY_VALID ||
        strcmp(identity, expected) != 0 ||
        jce_project_identity_compare(identity, sizeof identity - 1u,
            expected, sizeof expected - 1u) != JCE_PROJECT_IDENTITY_VALID ||
        jce_project_identity_compare(identity, sizeof identity - 1u,
            other, sizeof other - 1u) != JCE_PROJECT_IDENTITY_CONFLICT ||
        jce_project_identity_compare(identity, sizeof identity - 1u,
            NULL, 0u) != JCE_PROJECT_IDENTITY_ABSENT)
        goto done;
    if (jce_project_identity_parse_json(absent, sizeof absent - 1u,
            identity, sizeof identity) != JCE_PROJECT_IDENTITY_ABSENT ||
        identity[0] != '\0')
        goto done;
    if (!installed_identity_carriers()) goto done;
    ok = true;
done:
    jce_json_free(tree);
    jce_json_parser_release(&second);
    jce_json_parser_release(&first);
    jce_json_parser_release(NULL);
    if (!ok) printf("JCE_SMOKE: FAIL installed JSON lease/identity contract\n");
    return ok;
}

#include <jce/resource/jce_project_identity.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_json.h>
#include <unity.h>
#include <string.h>

/* Forward actual strict Core JSON. Forced NULL covers refusal, not global OOM. */
static unsigned parse_calls, parsed_roots, freed_roots;
static int refuse_parse;
static JceJson *observed_parse(const char *bytes, size_t size)
{
    ++parse_calls;
    if (refuse_parse) return NULL;
    JceJson *root = jce_json_parse_strict(bytes, size);
    if (root) ++parsed_roots;
    return root;
}
static void observed_free(JceJson *root)
{
    if (root) ++freed_roots;
    jce_json_free(root);
}
#define jce_json_parse_strict observed_parse
#define jce_json_free observed_free
#ifndef JCE_PROJECT_IDENTITY_OWNER
#define JCE_PROJECT_IDENTITY_OWNER "../../../engine/src/resource/jce_project_identity.c"
#endif
#include JCE_PROJECT_IDENTITY_OWNER
#undef jce_json_parse_strict
#undef jce_json_free

static const char id_a[] = "0123456789abcdef0123456789abcdef";
static const char id_b[] = "1123456789abcdef0123456789abcdef";
static const char valid_json[] =
    "{\"project_id\":\"0123456789abcdef0123456789abcdef\"}";

void setUp(void)
{
    parse_calls = parsed_roots = freed_roots = 0;
    refuse_parse = 0;
}
void tearDown(void) { TEST_ASSERT_EQUAL_UINT(parsed_roots, freed_roots); }
static void assert_parse(const char *json, JceProjectIdentityStatus expected)
{
    char out[40] = "stale identity";
    TEST_ASSERT_EQUAL_INT(expected, jce_project_identity_parse_json(
        json, strlen(json), out, sizeof out));
    TEST_ASSERT_EQUAL_STRING(expected == JCE_PROJECT_IDENTITY_VALID ? id_a : "", out);
}
static void test_exact_input_copied_output_and_unknown_fields(void)
{
    char json[] = "{\"name\":\"unchanged\",\"nested\":{\"project_id\":false},"
        "\"unknown\":[null,true,4,\"text\"],"
        "\"project_id\":\"0123456789abcdef0123456789abcdef\"}";
    char before[sizeof json], out[40];
    memcpy(before, json, sizeof json);
    memset(out, '#', sizeof out);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,
        jce_project_identity_parse_json(json, sizeof json - 1, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING(id_a, out);
    TEST_ASSERT_EQUAL_INT('#', out[33]);
    TEST_ASSERT_EQUAL_MEMORY(before, json, sizeof json);
    TEST_ASSERT_EQUAL_UINT(1, parse_calls);
    TEST_ASSERT_EQUAL_UINT(1, parsed_roots);
    TEST_ASSERT_EQUAL_UINT(1, freed_roots);
    memset(json, 'x', sizeof json);
    TEST_ASSERT_EQUAL_STRING(id_a, out);
    char exact[sizeof valid_json - 1]; /* No NUL sentinel in this allocation. */
    memcpy(exact, valid_json, sizeof exact);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,
        jce_project_identity_parse_json(exact, sizeof exact, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING(id_a, out);
}
static void test_absence_requires_valid_object_without_root_identity(void)
{
    assert_parse("{}", JCE_PROJECT_IDENTITY_ABSENT);
    assert_parse("{\"name\":\"Legacy\",\"nested\":{\"project_id\":\"ignored\"}}",
                 JCE_PROJECT_IDENTITY_ABSENT);
    const char *bad[] = {"[]", "null", "true", "1", "\"text\"", "",
        "{", "{\"project_id\":", "{} trailing", "{}{}", "/*x*/{}"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        assert_parse(bad[i], JCE_PROJECT_IDENTITY_INVALID);
}
static void test_type_length_case_charset_and_nonzero_are_exact(void)
{
    const char *bad[] = {
        "{\"project_id\":null}", "{\"project_id\":false}",
        "{\"project_id\":12}", "{\"project_id\":[]}", "{\"project_id\":{}}",
        "{\"project_id\":\"\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcde\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcdef0\"}",
        "{\"project_id\":\"0123456789ABCDEF0123456789abcdef\"}",
        "{\"project_id\":\"00000000000000000000000000000000\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcdeg\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcde/\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcde \"}"
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        assert_parse(bad[i], JCE_PROJECT_IDENTITY_INVALID);
}
static void test_decoded_duplicate_aliases_and_single_escaped_key(void)
{
    assert_parse("{\"project\\u005fid\":\"0123456789abcdef0123456789abcdef\"}",
                 JCE_PROJECT_IDENTITY_VALID);
    assert_parse("{\"project_id\":\"0123456789abcdef0123456789abcdef\","
        "\"project_id\":\"0123456789abcdef0123456789abcdef\"}",
        JCE_PROJECT_IDENTITY_INVALID);
    assert_parse("{\"project_id\":\"0123456789abcdef0123456789abcdef\","
        "\"project\\u005fid\":\"1123456789abcdef0123456789abcdef\"}",
        JCE_PROJECT_IDENTITY_INVALID);
    assert_parse("{\"project\\u005fid\":null,"
        "\"project_id\":\"0123456789abcdef0123456789abcdef\"}",
        JCE_PROJECT_IDENTITY_INVALID);
}
static void test_active_nul_refused_literal_escaped_backslash_preserved(void)
{
    const char *bad[] = {
        "{\"project_id\":\"0123456789abcdef0123456789abcdef\\u0000hidden\"}",
        "{\"project_id\\u0000hidden\":\"0123456789abcdef0123456789abcdef\"}",
        "{\"other\":\"\\u0000\",\"project_id\":\"0123456789abcdef0123456789abcdef\"}",
        "{\"other\":\"\\\\\\u0000\",\"project_id\":\"0123456789abcdef0123456789abcdef\"}"
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        assert_parse(bad[i], JCE_PROJECT_IDENTITY_INVALID);
        TEST_ASSERT_EQUAL_UINT(0, parse_calls);
    }
    char raw[sizeof valid_json + 4], out[40] = "stale";
    memcpy(raw, valid_json, sizeof valid_json);
    memcpy(raw + sizeof valid_json, "null", 4);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(raw, sizeof raw, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_UINT(0, parse_calls);
    assert_parse("{\"literal\":\"\\\\u0000\","
        "\"project_id\":\"0123456789abcdef0123456789abcdef\"}",
        JCE_PROJECT_IDENTITY_VALID);
}
static void test_cap_precedes_parser_and_exact_limit_is_valid(void)
{
    const size_t maximum = JCE_PROJECT_IDENTITY_JSON_MAX_BYTES;
    char *json = (char *)jce_malloc(maximum + 2u);
    TEST_ASSERT_NOT_NULL(json);
    memset(json, ' ', maximum + 2u);
    memcpy(json, valid_json, sizeof valid_json - 1u);
    char out[40] = "stale";
    JceProjectIdentityStatus over = jce_project_identity_parse_json(
        json, maximum + 1u, out, sizeof out);
    const unsigned over_calls = parse_calls;
    const bool over_cleared = out[0] == '\0';
    JceProjectIdentityStatus exact = jce_project_identity_parse_json(
        json, maximum, out, sizeof out);
    const bool exact_copy = !strcmp(out, id_a);
    jce_free(json);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID, over);
    TEST_ASSERT_EQUAL_UINT(0, over_calls);
    TEST_ASSERT_TRUE(over_cleared);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID, exact);
    TEST_ASSERT_TRUE(exact_copy);
    TEST_ASSERT_EQUAL_UINT(1, parse_calls);
}
static void test_arguments_and_parse_refusal_fail_closed(void)
{
    char out[40] = "stale";
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(valid_json, 0, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_UINT(0, parse_calls);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(NULL, 4, out, sizeof out));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(valid_json, sizeof valid_json - 1, NULL, 40));
    memset(out, '#', sizeof out);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(valid_json, sizeof valid_json - 1, out, 0));
    TEST_ASSERT_EQUAL_INT('#', out[0]);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(valid_json, sizeof valid_json - 1, out, 32));
    TEST_ASSERT_EQUAL_INT(0, out[0]);
    TEST_ASSERT_EQUAL_INT('#', out[1]);
    TEST_ASSERT_EQUAL_UINT(0, parse_calls);
    refuse_parse = 1;
    strcpy(out, "stale");
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_parse_json(valid_json, sizeof valid_json - 1, out, 40));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_UINT(1, parse_calls);
    TEST_ASSERT_EQUAL_UINT(0, parsed_roots);
}
static void test_overlapping_output_publishes_after_input_consumption(void)
{
    char json[sizeof valid_json + 40];
    memcpy(json, valid_json, sizeof valid_json);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,
        jce_project_identity_parse_json(json, sizeof valid_json - 1, json + 2, 33));
    TEST_ASSERT_EQUAL_STRING(id_a, json + 2);
    memcpy(json, valid_json, sizeof valid_json);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,
        jce_project_identity_parse_json(json, sizeof valid_json - 1, json, 33));
    TEST_ASSERT_EQUAL_STRING(id_a, json);
}
static void test_compare_agreement_conflict_absence_and_invalid(void)
{
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,
        jce_project_identity_compare(id_a, 32, id_a, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_CONFLICT,
        jce_project_identity_compare(id_a, 32, id_b, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_CONFLICT,
        jce_project_identity_compare(id_b, 32, id_a, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_ABSENT,
        jce_project_identity_compare(NULL, 0, NULL, 0));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_ABSENT,
        jce_project_identity_compare(NULL, 0, id_a, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_ABSENT,
        jce_project_identity_compare(id_a, 32, NULL, 0));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare(NULL, 1, id_a, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare("", 0, NULL, 0));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare(id_a, 31, id_a, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare(id_a, 33, id_a, 32));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare("00000000000000000000000000000000", 32, NULL, 0));
    char binary[32];
    memcpy(binary, id_a, sizeof binary);
    binary[7] = '\0';
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare(binary, sizeof binary, id_a, 32));
    binary[7] = 'A';
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_project_identity_compare(binary, sizeof binary, id_a, 32));
    TEST_ASSERT_EQUAL_UINT(0, parse_calls);
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_exact_input_copied_output_and_unknown_fields);
    RUN_TEST(test_absence_requires_valid_object_without_root_identity);
    RUN_TEST(test_type_length_case_charset_and_nonzero_are_exact);
    RUN_TEST(test_decoded_duplicate_aliases_and_single_escaped_key);
    RUN_TEST(test_active_nul_refused_literal_escaped_backslash_preserved);
    RUN_TEST(test_cap_precedes_parser_and_exact_limit_is_valid);
    RUN_TEST(test_arguments_and_parse_refusal_fail_closed);
    RUN_TEST(test_overlapping_output_publishes_after_input_consumption);
    RUN_TEST(test_compare_agreement_conflict_absence_and_invalid);
    return UNITY_END();
}

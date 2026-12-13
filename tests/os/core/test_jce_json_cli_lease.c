/* Exact CLI retention/exit owners with a typed operation boundary.
 * Fatal exit is nonreturning: ordinary controls longjmp only in this fixture;
 * --fatal-probe uses a real short child-process exit with the same status. */
#include <jce/os/core/jce_json.h>
#include <unity.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
static unsigned acquires, releases, operations, exits;
static bool refuse, operation_had_lease, release_inside_operation, running;
static bool fatal_process, fatal_requested;
static int operation_result, terminal_status, fatal_status = 7;
static JceJsonParserLease *orphan;
static jmp_buf fatal_return;
#if JCE_JSON_CLI_PAK
static JceJsonParserLease *g_pak_parser_lease;
static void pak_fail_exit(int status);
#endif
static JceJsonParserLease *cli_acquire(void)
{
    ++acquires;
    /* A missing-release mutant's prior invocation is reclaimed safely. */
    if (orphan) jce_json_parser_release(&orphan);
    if (refuse) return NULL;
    orphan = jce_json_parser_acquire();
    return orphan;
}
static void cli_release(JceJsonParserLease **owner)
{
    if (owner && *owner) {
        ++releases;
        if (running) release_inside_operation = true;
        if (orphan == *owner) orphan = NULL;
    }
    jce_json_parser_release(owner);
}
static int cli_operation(int argc, char **argv)
{
    (void)argc; (void)argv;
    ++operations; running = true;
    operation_had_lease = orphan != NULL;
    JceJson *doc = jce_json_parse("{}", 0);
    operation_had_lease = operation_had_lease && doc != NULL;
    jce_json_free(doc); running = false;
#if JCE_JSON_CLI_PAK
    if (fatal_requested) pak_fail_exit(fatal_status);
#endif
    return operation_result;
}
#if JCE_JSON_CLI_PAK
static void cli_exit(int status)
{
    ++exits; terminal_status = status;
    if (fatal_process) {
        bool empty = g_pak_parser_lease == NULL;
        printf("{\"status\":%d,\"acquires\":%u,\"releases\":%u,\"empty\":%s}\n",
               status, acquires, releases, empty ? "true" : "false");
        fflush(stdout);
        /* Safe cleanup for a missing-wire negative, after recording refusal. */
        jce_json_parser_release(&orphan);
        exit(status);
    }
    longjmp(fatal_return, 1);
}
#endif
#define jce_json_parser_acquire cli_acquire
#define jce_json_parser_release cli_release
#define cook_cli_run cli_operation
#define bundle_pack_cli_run cli_operation
#define pak_cli_run cli_operation
#if JCE_JSON_CLI_PAK
#define exit cli_exit
#endif
#include JCE_JSON_CLI_OWNER
#undef jce_json_parser_acquire
#undef jce_json_parser_release
#undef cook_cli_run
#undef bundle_pack_cli_run
#undef pak_cli_run
#if JCE_JSON_CLI_PAK
#undef exit
#endif
void setUp(void)
{
    acquires = releases = operations = exits = 0;
    refuse = operation_had_lease = release_inside_operation = running = false;
    fatal_process = fatal_requested = false;
    operation_result = terminal_status = 0; orphan = NULL;
}
void tearDown(void)
{
    /* Omitted-release controls never use a leaked owner as their oracle. */
    jce_json_parser_release(&orphan);
#if JCE_JSON_CLI_PAK
    g_pak_parser_lease = NULL;
#endif
}
static int invoke(void)
{
    char arg[] = "cli-json-owner"; char *argv[] = {arg, NULL};
    return jce_tool_main(1, argv);
}
static void test_success_and_operation_failure_release_once_and_preserve_status(void)
{
    int success = invoke();
    bool first_held = operation_had_lease;
    operation_result = 5;
    int failure = invoke();
    TEST_ASSERT_EQUAL_INT(0, success); TEST_ASSERT_EQUAL_INT(5, failure);
    TEST_ASSERT_TRUE(first_held); TEST_ASSERT_TRUE(operation_had_lease);
    TEST_ASSERT_EQUAL_UINT(2, acquires); TEST_ASSERT_EQUAL_UINT(2, releases);
    TEST_ASSERT_EQUAL_UINT(2, operations); TEST_ASSERT_NULL(orphan);
    TEST_ASSERT_FALSE(release_inside_operation);
}
static void test_acquire_refusal_never_enters_operation(void)
{
    refuse = true; int result = invoke();
    TEST_ASSERT_EQUAL_INT(1, result);
    TEST_ASSERT_EQUAL_UINT(1, acquires); TEST_ASSERT_EQUAL_UINT(0, releases);
    TEST_ASSERT_EQUAL_UINT(0, operations); TEST_ASSERT_NULL(orphan);
}
#if JCE_JSON_CLI_PAK
static void test_fatal_releases_before_nonreturn_exit_with_original_status(void)
{
    fatal_requested = true;
    bool returned = false;
    if (setjmp(fatal_return) == 0) { (void)invoke(); returned = true; }
    TEST_ASSERT_FALSE(returned); TEST_ASSERT_EQUAL_UINT(1, exits);
    TEST_ASSERT_EQUAL_INT(7, terminal_status);
    TEST_ASSERT_EQUAL_UINT(1, acquires); TEST_ASSERT_EQUAL_UINT(1, releases);
    TEST_ASSERT_NULL(g_pak_parser_lease); TEST_ASSERT_NULL(orphan);
}
#endif
int main(int argc, char **argv)
{
#if JCE_JSON_CLI_PAK
    if (argc == 3 && !strcmp(argv[1], "--fatal-probe")) {
        fatal_process = fatal_requested = true; fatal_status = atoi(argv[2]);
        return invoke();
    }
#else
    (void)argc; (void)argv;
#endif
    UNITY_BEGIN();
    RUN_TEST(test_success_and_operation_failure_release_once_and_preserve_status);
    RUN_TEST(test_acquire_refusal_never_enters_operation);
#if JCE_JSON_CLI_PAK
    RUN_TEST(test_fatal_releases_before_nonreturn_exit_with_original_status);
#endif
    return UNITY_END();
}

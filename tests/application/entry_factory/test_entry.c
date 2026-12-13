/* Complete actual Engine setter owner; no Engine creation/window/IO. */
#include "unity.h"
#include <jce/application/jce_main.h>
#include <jce/os/core/jce_thread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* The complete Engine owner references embedding even though no create path runs. */
const unsigned char assets_pak_data[1]={0};
const size_t assets_pak_data_size=0;
#ifndef JCE_TEST_ENTRY_ENGINE_OWNER
#define JCE_TEST_ENTRY_ENGINE_OWNER "application/jce_engine.c"
#endif
#include JCE_TEST_ENTRY_ENGINE_OWNER
extern bool fixed_entry_prepare(void *user);
void setUp(void){jce_thread_mark_main();jce_engine_set_app_desc_sized(NULL,0);}
void tearDown(void){jce_engine_set_app_desc_sized(NULL,0);}
static void macro_registers_current_descriptor_through_real_sized_owner(void)
{
    jce_app_register_desc_v1();
    TEST_ASSERT_TRUE(g_app_desc_set);
    TEST_ASSERT_EQUAL_STRING("fixed-entry-consumer",g_app_desc.name);
    TEST_ASSERT_TRUE(g_app_desc.headless);
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit==fixed_entry_prepare);
}
static void actual_sized_owner_still_clears_short_and_partial_tail(void)
{
    JceAppDesc desc={0};desc.name="short-entry";desc.prepare_exit=fixed_entry_prepare;
    const size_t offset=offsetof(JceAppDesc,prepare_exit);
    jce_engine_set_app_desc_sized(&desc,offset);
    TEST_ASSERT_TRUE(g_app_desc_set);TEST_ASSERT_EQUAL_STRING("short-entry",g_app_desc.name);
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit==NULL);
    jce_engine_set_app_desc_sized(&desc,offset+sizeof(desc.prepare_exit)/2);
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit==NULL);
    jce_engine_set_app_desc_sized(&desc,sizeof(desc));
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit==fixed_entry_prepare);
    struct {JceAppDesc desc;uint64_t future;} longer={0};
    longer.desc=desc;longer.future=UINT64_MAX;
    jce_engine_set_app_desc_sized(&longer.desc,sizeof(longer));
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit==fixed_entry_prepare);
}
int main(void){UNITY_BEGIN();RUN_TEST(macro_registers_current_descriptor_through_real_sized_owner);
    RUN_TEST(actual_sized_owner_still_clears_short_and_partial_tail);return UNITY_END();}

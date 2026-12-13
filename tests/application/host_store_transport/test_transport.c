/* Complete production transport + real Core JSON; typed store/allocation ports.
 * This does not replace real Runtime/VM/store/native persistence acceptance. */
#include "unity.h"
#include <jce/application/jce_host_store.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_json.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct JceHostStore { int marker; };
typedef struct JceRuntime { JceHostStore *host_store; } JceRuntime;
#define JCE_RT_INTERNAL_H
static struct JceHostStore store;
static JceRuntime runtime;
static unsigned submissions, polls, cancels, releases, live, quotes_live;
static bool fail_alloc, fail_quote;
static JceHostStoreStatus admission;
static JceHostStoreRequestOutcome outcome;
static JcePlatformTextStatus result;
static JceHostStoreRequest next_token, seen_token;
static JcePlatformTextWriteMode seen_mode;
static const char *returned_text;
static size_t returned_size;
static char seen_key[65], seen_text[128];
static void *tracked[16];
static char *quoted_tracked[16];
static void *transport_alloc(size_t size)
{
    if (fail_alloc) { fail_alloc = false; return NULL; }
    void *p = jce_malloc(size);
    if (p) {
        for (unsigned i=0;i<16;++i) if (!tracked[i]) {
            tracked[i]=p; ++live; return p;
        }
        jce_free(p);
        return NULL;
    }
    return NULL;
}
static void transport_free(void *p)
{
    if (!p) return;
    for (unsigned i=0;i<16;++i) if (tracked[i]==p) {
        tracked[i]=NULL; --live; jce_free(p); return;
    }
    TEST_FAIL_MESSAGE("Wrong allocation family or duplicate envelope retirement");
}
static char *transport_quote(const JceJson *node, bool pretty)
{
    if (fail_quote) { fail_quote=false; return NULL; }
    char *p=jce_json_print(node,pretty);
    if(p) for(unsigned i=0;i<16;++i) if(!quoted_tracked[i]) {
        quoted_tracked[i]=p;++quotes_live;break;
    }
    return p;
}
static void transport_quote_free(char *text)
{
    if(text) {
        TEST_ASSERT_TRUE(quotes_live>0);
        bool found=false;
        for(unsigned i=0;i<16;++i) if(quoted_tracked[i]==text) {
            quoted_tracked[i]=NULL;--quotes_live;found=true;break;
        }
        TEST_ASSERT_TRUE(found);
    }
    jce_json_free_string(text);
}
JceHostStoreStatus jce_host_store_read(JceHostStore *s,const char *key,size_t n,JceHostStoreRequest *out)
{
    TEST_ASSERT_EQUAL_PTR(&store,s); ++submissions;
    TEST_ASSERT_TRUE(n<sizeof(seen_key)); memcpy(seen_key,key,n);seen_key[n]=0;
    *out=admission==JCE_HOST_STORE_OK?next_token:0;return admission;
}
JceHostStoreStatus jce_host_store_write(JceHostStore *s,const char *key,size_t n,
    const char *text,size_t count,JcePlatformTextWriteMode mode,JceHostStoreRequest *out)
{
    TEST_ASSERT_TRUE(count<sizeof(seen_text));memcpy(seen_text,text,count);seen_text[count]=0;
    seen_mode=mode;return jce_host_store_read(s,key,n,out);
}
JceHostStoreRequestOutcome jce_host_store_poll(JceHostStore *s,JceHostStoreRequest id,
    JcePlatformTextStatus *out_status,const char **text,size_t *size)
{
    TEST_ASSERT_EQUAL_PTR(&store,s);++polls;seen_token=id;
    *out_status=result;*text=returned_text;*size=returned_size;return outcome;
}
bool jce_host_store_cancel(JceHostStore *s,JceHostStoreRequest id)
{ TEST_ASSERT_EQUAL_PTR(&store,s);++cancels;seen_token=id;return true; }
bool jce_host_store_release(JceHostStore *s,JceHostStoreRequest id)
{ TEST_ASSERT_EQUAL_PTR(&store,s);++releases;seen_token=id;return true; }
#define jce_malloc transport_alloc
#define jce_free transport_free
#define jce_json_print transport_quote
#define jce_json_free_string transport_quote_free
#ifndef JCE_STORE_TRANSPORT_OWNER
#define JCE_STORE_TRANSPORT_OWNER "application/jce_rt_script_store.c"
#endif
#include JCE_STORE_TRANSPORT_OWNER
#undef jce_malloc
#undef jce_free
#undef jce_json_print
#undef jce_json_free_string

void setUp(void)
{
    memset(tracked,0,sizeof(tracked));memset(quoted_tracked,0,sizeof(quoted_tracked));runtime.host_store=&store;
    submissions=polls=cancels=releases=live=quotes_live=0;
    fail_alloc=fail_quote=false;admission=JCE_HOST_STORE_OK;
    outcome=JCE_HOST_STORE_REQUEST_PENDING;result=JCE_PLATFORM_TEXT_UNAVAILABLE;
    next_token=UINT64_C(0xfedcba9876543210);seen_token=0;
    seen_key[0]=seen_text[0]=0;returned_text=NULL;returned_size=0;
}
void tearDown(void)
{
    unsigned pending=live, quoted_pending=quotes_live;
    for(unsigned i=0;i<16;++i) if(tracked[i]) {jce_free(tracked[i]);tracked[i]=NULL;}
    for(unsigned i=0;i<16;++i) if(quoted_tracked[i]) {
        jce_json_free_string(quoted_tracked[i]);quoted_tracked[i]=NULL;
    }
    live=quotes_live=0;
    /* Reclaim negative-control leftovers only after recording their true
     * outstanding counts; cleanup does not turn those assertions into PASS. */
    TEST_ASSERT_EQUAL_UINT(0,pending);TEST_ASSERT_EQUAL_UINT(0,quoted_pending);
}
static JceJson *decode(char *owned)
{
    TEST_ASSERT_NOT_NULL(owned);JceJson *node=jce_json_parse(owned,strlen(owned));
    rt_script_store_text_free(&runtime,owned);TEST_ASSERT_NOT_NULL(node);return node;
}
static void unavailable_is_distinct_from_accepted(void)
{
    runtime.host_store=NULL;TEST_ASSERT_FALSE(rt_script_store_available(&runtime));
    JceJson *j=decode(rt_script_store_read(&runtime,"session"));
    TEST_ASSERT_EQUAL_STRING("unavailable",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_EQUAL_UINT(0,submissions);jce_json_free(j);
    TEST_ASSERT_FALSE(rt_script_store_available(NULL));
}
static void admission_oom_precedes_store_submission(void)
{
    fail_alloc=true;TEST_ASSERT_NULL(rt_script_store_write(&runtime,"session","{}",true));
    TEST_ASSERT_EQUAL_UINT(0,submissions);TEST_ASSERT_EQUAL_UINT(0,live);
}
static void exact_tokens_modes_and_rejections_survive_json(void)
{
    JceJson *j=decode(rt_script_store_write(&runtime,"session","{}",true));
    TEST_ASSERT_EQUAL_STRING("accepted",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_EQUAL_STRING("fedcba9876543210",jce_json_get_string(j,"request",NULL));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_CREATE_NEW,seen_mode);jce_json_free(j);
    j=decode(rt_script_store_write(&runtime,"settings","",false));
    TEST_ASSERT_EQUAL_STRING("settings",seen_key);TEST_ASSERT_EQUAL_STRING("",seen_text);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_REPLACE,seen_mode);jce_json_free(j);
    admission=JCE_HOST_STORE_LIMIT;j=decode(rt_script_store_read(&runtime,"session"));
    TEST_ASSERT_EQUAL_STRING("limit",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_TRUE(jce_json_is_null(jce_json_get(j,"request")));jce_json_free(j);
}
static void token_refusal_is_exact_and_never_calls_host(void)
{
    const char *bad[]={NULL,"","0","0000000000000000","FEDCBA9876543210","fedcba9876543210x","fedcba987654321g"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
        TEST_ASSERT_FALSE(rt_script_store_cancel(&runtime,bad[i]));
        TEST_ASSERT_FALSE(rt_script_store_release(&runtime,bad[i]));
        JceJson *j=decode(rt_script_store_poll(&runtime,bad[i]));
        TEST_ASSERT_EQUAL_STRING("invalid",jce_json_get_string(j,"status",NULL));jce_json_free(j);
    }
    TEST_ASSERT_EQUAL_UINT(0,polls+cancels+releases);
    TEST_ASSERT_TRUE(rt_script_store_cancel(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_UINT64(next_token,seen_token);
    TEST_ASSERT_TRUE(rt_script_store_release(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_UINT(1,cancels);TEST_ASSERT_EQUAL_UINT(1,releases);
}
static void pending_and_cancelled_have_no_invented_io_result(void)
{
    JceJson *j=decode(rt_script_store_poll(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_STRING("pending",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_TRUE(jce_json_is_null(jce_json_get(j,"result")));jce_json_free(j);
    outcome=JCE_HOST_STORE_REQUEST_CANCELLED;j=decode(rt_script_store_poll(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_STRING("cancelled",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_TRUE(jce_json_is_null(jce_json_get(j,"result")));jce_json_free(j);
}
static void completed_read_quotes_exact_utf8_and_all_copy_failure_paths_retire(void)
{
    const char text[]="{\"note\":\"\\n\"}\n\xc3\xa9\xe6\xb9\x96";
    outcome=JCE_HOST_STORE_REQUEST_COMPLETED;result=JCE_PLATFORM_TEXT_OK;
    returned_text=text;returned_size=sizeof(text)-1;
    fail_quote=true;TEST_ASSERT_NULL(rt_script_store_poll(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_UINT(0,quotes_live+live);TEST_ASSERT_EQUAL_UINT(0,releases);
    fail_alloc=true;TEST_ASSERT_NULL(rt_script_store_poll(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_UINT(0,quotes_live+live);TEST_ASSERT_EQUAL_UINT(0,releases);
    JceJson *j=decode(rt_script_store_poll(&runtime,"fedcba9876543210"));
    TEST_ASSERT_EQUAL_STRING("completed",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_EQUAL_STRING("ok",jce_json_get_string(j,"result",NULL));
    TEST_ASSERT_EQUAL_STRING(text,jce_json_get_string(j,"text",NULL));jce_json_free(j);
    TEST_ASSERT_EQUAL_UINT(0,releases);TEST_ASSERT_EQUAL_UINT(3,polls);
}
static void core_io_failures_never_become_not_found_or_new_game(void)
{
    outcome=JCE_HOST_STORE_REQUEST_COMPLETED;
    const JcePlatformTextStatus codes[]={JCE_PLATFORM_TEXT_NOT_FOUND,JCE_PLATFORM_TEXT_IO_ERROR,
        JCE_PLATFORM_TEXT_EXISTS,JCE_PLATFORM_TEXT_TOO_LARGE,JCE_PLATFORM_TEXT_INVALID_TEXT};
    const char *names[]={"not_found","io_error","exists","too_large","invalid_text"};
    for(unsigned i=0;i<5;++i) {result=codes[i];returned_text="poison";returned_size=6;
        JceJson *j=decode(rt_script_store_poll(&runtime,"fedcba9876543210"));
        TEST_ASSERT_EQUAL_STRING(names[i],jce_json_get_string(j,"result",NULL));
        TEST_ASSERT_TRUE(jce_json_is_null(jce_json_get(j,"text")));jce_json_free(j);}
}
static void large_input_is_refused_before_unbounded_copy(void)
{
    char *text=malloc(JCE_PLATFORM_TEXT_MAX_BYTES+2u);TEST_ASSERT_NOT_NULL(text);
    memset(text,'a',JCE_PLATFORM_TEXT_MAX_BYTES+1u);text[JCE_PLATFORM_TEXT_MAX_BYTES+1u]=0;
    char *owned=rt_script_store_write(&runtime,"session",text,false);free(text);
    JceJson *j=decode(owned);TEST_ASSERT_EQUAL_STRING("invalid_argument",jce_json_get_string(j,"status",NULL));
    TEST_ASSERT_EQUAL_UINT(0,submissions);jce_json_free(j);
}
int main(void)
{
    UNITY_BEGIN();RUN_TEST(unavailable_is_distinct_from_accepted);
    RUN_TEST(admission_oom_precedes_store_submission);RUN_TEST(exact_tokens_modes_and_rejections_survive_json);
    RUN_TEST(token_refusal_is_exact_and_never_calls_host);RUN_TEST(pending_and_cancelled_have_no_invented_io_result);
    RUN_TEST(completed_read_quotes_exact_utf8_and_all_copy_failure_paths_retire);
    RUN_TEST(core_io_failures_never_become_not_found_or_new_game);RUN_TEST(large_input_is_refused_before_unbounded_copy);
    return UNITY_END();
}

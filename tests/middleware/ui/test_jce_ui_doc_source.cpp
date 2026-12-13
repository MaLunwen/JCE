/* Exact memory-document owner with counted Context/collection ports. No real
 * Rml parser/layout/cache or renderer is used; the actual URL argument is observed. */
#include "unity.h"
#include <jce/os/core/jce_log.h>
#include "jce_ui_content.h"
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <vector>
#define LOG_TAG "ui.doc-source-control"
namespace Rml {
struct ElementDocument { unsigned id=0; };
struct Context {
    unsigned calls=0,unloads=0;
    bool refuse=false,oom=false;
    std::string markup,url;
    ElementDocument docs[8];
    ElementDocument *LoadDocumentFromMemory(const std::string &m,
        const std::string &u="[document from memory]") {
        ++calls;
        if(oom)throw std::bad_alloc();
        markup=m;url=u;
        if(refuse)return nullptr;
        docs[calls%8].id=calls;return &docs[calls%8];
    }
    void UnloadDocument(ElementDocument *doc) { if(doc)++unloads; }
};
}
struct DocumentStore {
    std::vector<Rml::ElementDocument *> values;
    bool oom=false;
    size_t size() const { return values.size(); }
    void push_back(Rml::ElementDocument *doc) {
        if(oom)throw std::bad_alloc();values.push_back(doc);
    }
};
struct JceRmlBackend { Rml::Context *context=nullptr;DocumentStore documents; };
#include JCE_UI_DOC_MEMORY_OWNER
void setUp() {}
void tearDown() {}
static void test_explicit_url_is_actually_passed_with_original_markup(void)
{
    Rml::Context context;JceRmlBackend backend;backend.context=&context;
    const char markup[]="original validated markup; no file reread";
    TEST_ASSERT_EQUAL_UINT32(0,jce_rml_doc_load_with_url(&backend,"scene-hud",markup,
        (uint32_t)strlen(markup),"ui/./hud.rml"));
    TEST_ASSERT_EQUAL_STRING("ui/hud.rml",context.url.c_str());
    TEST_ASSERT_EQUAL_STRING(markup,context.markup.c_str());
    TEST_ASSERT_EQUAL_UINT(1,context.calls);TEST_ASSERT_EQUAL_UINT(1,backend.documents.size());
}
static void test_old_arbitrary_name_remains_a_label(void)
{
    Rml::Context context;JceRmlBackend backend;backend.context=&context;
    TEST_ASSERT_EQUAL_UINT32(0,jce_rml_doc_load(&backend,"arbitrary label: not a path","old",3));
    TEST_ASSERT_EQUAL_STRING("[document from memory]",context.url.c_str());
    TEST_ASSERT_EQUAL_STRING("old",context.markup.c_str());
}
static void test_invalid_url_or_size_refuses_before_context_read(void)
{
    Rml::Context context;JceRmlBackend backend;backend.context=&context;
    const char *bad[]={nullptr,"","../host","/host","C:/host","https://example.invalid/ui"};
    for(auto *url:bad)TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,
        jce_rml_doc_load_with_url(&backend,"label","x",1,url));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,jce_rml_doc_load_with_url(&backend,"label","x",
        JCE_UI_CONTENT_DOCUMENT_BYTES+1u,"ui/hud.rml"));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,jce_rml_doc_load_with_url(&backend,"label","x",0,"ui/hud.rml"));
    TEST_ASSERT_EQUAL_UINT(0,context.calls);TEST_ASSERT_EQUAL_UINT(0,backend.documents.size());
}
static void test_load_failure_and_collection_oom_keep_previous_document(void)
{
    Rml::Context context;JceRmlBackend backend;backend.context=&context;
    TEST_ASSERT_EQUAL_UINT32(0,jce_rml_doc_load(&backend,"old","old",3));
    auto *original=backend.documents.values[0];context.refuse=true;
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,jce_rml_doc_load_with_url(&backend,"new","new",3,"ui/hud.rml"));
    TEST_ASSERT_EQUAL_UINT(1,backend.documents.size());TEST_ASSERT_EQUAL_PTR(original,backend.documents.values[0]);
    context.refuse=false;context.oom=true;
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,jce_rml_doc_load_with_url(&backend,"new","new",3,"ui/hud.rml"));
    TEST_ASSERT_EQUAL_UINT(0,context.unloads);TEST_ASSERT_EQUAL_UINT(1,backend.documents.size());
    TEST_ASSERT_EQUAL_PTR(original,backend.documents.values[0]);
    context.oom=false;backend.documents.oom=true;
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,jce_rml_doc_load_with_url(&backend,"new","new",3,"ui/hud.rml"));
    TEST_ASSERT_EQUAL_UINT(1,context.unloads);TEST_ASSERT_EQUAL_UINT(1,backend.documents.size());
    TEST_ASSERT_EQUAL_PTR(original,backend.documents.values[0]);
}
int main()
{
    UNITY_BEGIN();RUN_TEST(test_explicit_url_is_actually_passed_with_original_markup);
    RUN_TEST(test_old_arbitrary_name_remains_a_label);
    RUN_TEST(test_invalid_url_or_size_refuses_before_context_read);
    RUN_TEST(test_load_failure_and_collection_oom_keep_previous_document);return UNITY_END();
}

/* Compile-only public C ABI/unchanged descriptor check under C++20. */
#include <jce/middleware/ui/jce_ui.h>
#include <jce/renderer/jce_image.h>
#include <jce/renderer/jce_texture.h>
#include <cstddef>
#include <type_traits>
static_assert(sizeof(JceUIContextDesc)==8+2*sizeof(void *));
static_assert(offsetof(JceUIContextDesc,renderer)==8);
static_assert(std::is_same_v<decltype(&jce_ui_create),
    JceUIContext *(*)(const JceUIContextDesc *,jce_allocator_t)>);
static_assert(std::is_same_v<decltype(&jce_ui_create_with_host_root),
    JceUIContext *(*)(const JceUIContextDesc *,const char *,jce_allocator_t)>);
static_assert(std::is_same_v<decltype(&jce_ui_create_with_fs),
    JceUIContext *(*)(const JceUIContextDesc *,const JceFileSystem *,uint32_t,jce_allocator_t)>);
static_assert(std::is_same_v<decltype(&jce_image_load_rgba8_from_memory_bounded),
    uint8_t *(*)(const void *,uint64_t,uint32_t,uint64_t,int *,int *)>);
static_assert(std::is_same_v<decltype(&jce_texture_decode_cpu_mem_bounded),
    JceTextureCpu *(*)(const void *,size_t,int,uint32_t,uint64_t)>);
static_assert(std::is_same_v<decltype(&jce_ui_doc_load_with_url),
    JceUIDocHandle (*)(JceUIContext *,const char *,const char *,uint32_t,const char *)>);

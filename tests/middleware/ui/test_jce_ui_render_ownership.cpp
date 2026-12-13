/* Complete actual render-interface owner with counted CPU allocation/backend ports.
 * No Rml parser, GPU, or renderer is initialized. */
#include "unity.h"
#include <jce/renderer/jce_texture.h>
#include <jce/renderer/jce_views.h>
#include "jce_ui_content.h"
#include "renderer/jce_renderer_internal.h"
#include <bgfx/c99/bgfx.h>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <string>
#include <vector>
#include <limits>
static int new_fail_after=-1;
static size_t new_live=0;
/* The exact owner uses real std::vector operations through a counted allocator;
 * no process-global operator new override or CRT ownership mixing is used. */
template<class T> struct CountedAllocator {
    using value_type=T;
    CountedAllocator() noexcept=default;
    template<class U> CountedAllocator(const CountedAllocator<U> &) noexcept {}
    T *allocate(size_t count) {
        if(new_fail_after==0)throw std::bad_alloc();
        if(new_fail_after>0)--new_fail_after;
        if(count>SIZE_MAX/sizeof(T))throw std::bad_alloc();
        auto *p=static_cast<T *>(std::malloc(count*sizeof(T)));
        if(!p)throw std::bad_alloc();++new_live;return p;
    }
    void deallocate(T *p,size_t) noexcept { if(p){--new_live;std::free(p);} }
    template<class U> bool operator==(const CountedAllocator<U> &) const noexcept {return true;}
};
namespace owner_std {
using std::bad_alloc;
template<class T> using vector=std::vector<T,CountedAllocator<T>>;
}
namespace Rml {
using byte=unsigned char;using TextureHandle=uintptr_t;using CompiledGeometryHandle=uintptr_t;
using String=std::string;template<class T>using Span=std::span<T>;
struct Vector2f { float x=0,y=0; };
struct Vector2i { int x=0,y=0;Vector2i()=default;Vector2i(int a,int b):x(a),y(b){} };
struct ColourbPremultiplied { byte red=0,green=0,blue=0,alpha=0; };
struct Vertex { Vector2f position;ColourbPremultiplied colour;Vector2f tex_coord; };
struct Rectanglei { int Left()const{return 0;}int Top()const{return 0;}int Width()const{return 2;}int Height()const{return 2;} };
struct RenderInterface {
    virtual ~RenderInterface()=default;
    virtual CompiledGeometryHandle CompileGeometry(Span<const Vertex>,Span<const int>)=0;
    virtual void RenderGeometry(CompiledGeometryHandle,Vector2f,TextureHandle)=0;
    virtual void ReleaseGeometry(CompiledGeometryHandle)=0;
    virtual void EnableScissorRegion(bool)=0;virtual void SetScissorRegion(Rectanglei)=0;
    virtual TextureHandle LoadTexture(Vector2i &,const String &)=0;
    virtual TextureHandle GenerateTexture(Span<const byte>,Vector2i)=0;
    virtual void ReleaseTexture(TextureHandle)=0;
};
}
static void *geo_objects[32];static unsigned geo_live=0,geo_frees=0;static bool geo_fail=false;
static void *port_malloc(size_t size) {
    if(geo_fail)return nullptr;void *p=std::malloc(size);
    if(p)geo_objects[geo_live++]=p;return p;
}
static void port_free(void *p) {
    for(unsigned i=0;i<geo_live;++i)if(geo_objects[i]==p){geo_objects[i]=geo_objects[--geo_live];++geo_frees;std::free(p);return;}
}
static bool texture_live[UINT16_MAX];static unsigned texture_creates=0,texture_destroys=0,double_destroys=0;
static uint16_t next_texture=0,last_bound=UINT16_MAX;static unsigned submissions=0,bindings=0;
static bool memory_fail=false,create_fail=false,memory_pending=false;
static unsigned char texture_bytes[64];static bgfx_memory_t texture_memory;
static const bgfx_memory_t *port_bgfx_alloc(uint32_t size) {
    if(memory_fail||size>sizeof texture_bytes)return nullptr;
    texture_memory.data=texture_bytes;texture_memory.size=size;memory_pending=true;return &texture_memory;
}
static bgfx_texture_handle_t port_create_texture(uint16_t,uint16_t,bool,uint16_t,bgfx_texture_format_t,uint64_t,const bgfx_memory_t *,uint64_t) {
    memory_pending=false;if(create_fail)return {UINT16_MAX};texture_live[next_texture]=true;++texture_creates;return {next_texture};
}
static void port_destroy(JceTexture tex) {
    if(tex.idx>=UINT16_MAX||!texture_live[tex.idx]){++double_destroys;return;}
    texture_live[tex.idx]=false;++texture_destroys;
}
static JceTexture port_load(const JcePakArchive *,const char *) { texture_live[next_texture]=true;++texture_creates;return {next_texture}; }
static void port_size(JceTexture,uint32_t *w,uint32_t *h) { *w=*h=2; }
static JceTextureCpu *port_decode(const void *,size_t,int,uint32_t,uint64_t){return nullptr;}
static JceTexture port_upload(JceTextureCpu *) { return {UINT16_MAX}; }
static JceFsPakReadResult port_read(const JceUIContentSource *,const char *,uint64_t,void **,uint64_t *) {return JCE_FS_PAK_READ_ABSENT;}
static void port_buffer_free(void *) {}
static const bgfx_vertex_layout_t *port_layout(const JceRenderer *) { static bgfx_vertex_layout_t layout;return &layout; }
static bgfx_program_handle_t port_program(const JceRenderer *) {return {0};}
static JceUniformHandle port_uniform(const JceRenderer *) {return {0};}
static bool port_transient(bgfx_transient_vertex_buffer_t *v,const bgfx_vertex_layout_t *,uint32_t,bgfx_transient_index_buffer_t *i,uint32_t,bool) {
    static unsigned char vertices[1024],indices[128];v->data=vertices;i->data=indices;return true;
}
static void port_vertex(uint8_t,const bgfx_transient_vertex_buffer_t *,uint32_t,uint32_t) {}
static void port_index(const bgfx_transient_index_buffer_t *,uint32_t,uint32_t) {}
static void port_texture(uint8_t,bgfx_uniform_handle_t,bgfx_texture_handle_t h,uint32_t){last_bound=h.idx;++bindings;}
static uint16_t port_scissor(uint16_t,uint16_t,uint16_t,uint16_t){return 0;}
static void port_state(uint64_t,uint32_t){}
static void port_submit(bgfx_view_id_t,bgfx_program_handle_t,uint32_t,uint8_t){++submissions;}
#define jce_malloc port_malloc
#define jce_free port_free
#define LOG_WARN(...) ((void)0)
#define LOG_ERROR(...) ((void)0)
#define LOG_INFO(...) ((void)0)
#define jce_trace_counter(...) ((void)0)
#define jce_texture_destroy port_destroy
#define jce_texture_load port_load
#define jce_texture_get_size port_size
#define jce_texture_decode_cpu_mem_bounded port_decode
#define jce_texture_upload_cpu port_upload
#define jce_ui_content_read port_read
#define jce_fs_buffer_free port_buffer_free
#define jce_renderer_get_layout port_layout
#define jce_renderer_get_layout_textured port_layout
#define jce_renderer_get_program port_program
#define jce_renderer_get_program_textured port_program
#define jce_renderer_get_tex_uniform port_uniform
#define bgfx_alloc port_bgfx_alloc
#define bgfx_create_texture_2d port_create_texture
#define bgfx_alloc_transient_buffers port_transient
#define bgfx_set_transient_vertex_buffer port_vertex
#define bgfx_set_transient_index_buffer port_index
#define bgfx_set_texture port_texture
#define bgfx_set_scissor port_scissor
#define bgfx_set_state port_state
#define bgfx_submit port_submit
#define std owner_std
#include JCE_UI_RENDER_OWNER
#undef std
static const Rml::Vertex vertices[3]={{{1,2},{1,2,3,4},{.1f,.2f}},{{3,4},{5,6,7,8},{.3f,.4f}},{{5,6},{9,10,11,12},{.5f,.6f}}};
static const int indices[3]={0,1,2};static const Rml::byte rgba[16]={1,2,3,4};
static unsigned live_textures(){unsigned n=0;for(bool v:texture_live)if(v)++n;return n;}
static void cleanup_leaked_geometry(){while(geo_live)jce_cxx_delete(static_cast<JceRmlCompiledGeometry *>(geo_objects[geo_live-1]));}
static void cleanup_port_textures(){for(unsigned i=0;i<UINT16_MAX;++i)if(texture_live[i])port_destroy({(uint16_t)i});}
void setUp(){new_fail_after=-1;geo_fail=false;memory_fail=create_fail=memory_pending=false;texture_creates=texture_destroys=double_destroys=0;geo_frees=0;next_texture=0;last_bound=UINT16_MAX;submissions=bindings=0;}
void tearDown(){new_fail_after=-1;cleanup_leaked_geometry();cleanup_port_textures();}
static void test_geometry_object_allocation_failure_and_recovery(){
    Rml::CompiledGeometryHandle refused=1,good=0;unsigned live=99,frees=0;
    {JceRmlRenderInterface ui(nullptr);geo_fail=true;refused=ui.CompileGeometry(vertices,indices);geo_fail=false;live=geo_live;good=ui.CompileGeometry(vertices,indices);ui.ReleaseGeometry(good);frees=geo_frees;}
    TEST_ASSERT_EQUAL_UINT64(0,refused);TEST_ASSERT_EQUAL_UINT(0,live);TEST_ASSERT_NOT_EQUAL(0,good);TEST_ASSERT_EQUAL_UINT(1,frees);TEST_ASSERT_EQUAL_UINT(0,geo_live);
}
static void geometry_vector_failure(int allocation){
    const size_t baseline=new_live;bool threw=false;uintptr_t result=0;unsigned leaked=0;size_t retained=0;bool recovered=false;
    {JceRmlRenderInterface ui(nullptr);new_fail_after=allocation;try{result=ui.CompileGeometry(vertices,indices);}catch(const std::bad_alloc &){threw=true;}new_fail_after=-1;leaked=geo_live;retained=new_live-baseline;
     if(result)ui.ReleaseGeometry(result);cleanup_leaked_geometry();auto good=ui.CompileGeometry(vertices,indices);recovered=good!=0;if(good)ui.ReleaseGeometry(good);}
    TEST_ASSERT_FALSE(threw);TEST_ASSERT_EQUAL_UINT64(0,result);TEST_ASSERT_EQUAL_UINT(0,leaked);TEST_ASSERT_EQUAL_UINT(0,retained);TEST_ASSERT_TRUE(recovered);TEST_ASSERT_EQUAL_UINT(0,geo_live);TEST_ASSERT_EQUAL_UINT(baseline,new_live);
}
static void test_geometry_vertex_copy_oom_rolls_back(){geometry_vector_failure(0);}
static void test_geometry_index_copy_oom_rolls_back(){geometry_vector_failure(1);}
static void test_geometry_success_copies_and_releases_once(){
    size_t baseline=new_live;bool copied=false;unsigned count=0;
    {JceRmlRenderInterface ui(nullptr);auto handle=ui.CompileGeometry(vertices,indices);auto *g=reinterpret_cast<JceRmlCompiledGeometry *>(handle);copied=g&&g->vertices.data()!=vertices&&g->indices.data()!=indices&&g->vertices[1].position.x==3&&g->indices[2]==2;ui.ReleaseGeometry(handle);count=geo_frees;}
    TEST_ASSERT_TRUE(copied);TEST_ASSERT_EQUAL_UINT(1,count);TEST_ASSERT_EQUAL_UINT(0,geo_live);TEST_ASSERT_EQUAL_UINT(baseline,new_live);
}
static void test_generated_memory_and_backend_failure_are_owned(){
    uintptr_t memory_result=1,backend_result=1,good=0;unsigned created=0,destroyed=0;bool pending=true;
    {JceRmlRenderInterface ui(nullptr);memory_fail=true;memory_result=ui.GenerateTexture(rgba,{2,2});memory_fail=false;create_fail=true;backend_result=ui.GenerateTexture(rgba,{2,2});create_fail=false;good=ui.GenerateTexture(rgba,{2,2});ui.ReleaseTexture(good);created=texture_creates;destroyed=texture_destroys;pending=memory_pending;}
    TEST_ASSERT_EQUAL_UINT64(0,memory_result);TEST_ASSERT_EQUAL_UINT64(0,backend_result);TEST_ASSERT_NOT_EQUAL(0,good);TEST_ASSERT_EQUAL_UINT(1,created);TEST_ASSERT_EQUAL_UINT(1,destroyed);TEST_ASSERT_FALSE(pending);TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
static void test_generated_registry_oom_rolls_back_and_recovers(){
    bool threw=false,recovered=false;uintptr_t result=0;unsigned leaked=0,rolled=0;
    {JceRmlRenderInterface ui(nullptr);new_fail_after=0;try{result=ui.GenerateTexture(rgba,{2,2});}catch(const std::bad_alloc &){threw=true;}new_fail_after=-1;leaked=live_textures();rolled=texture_destroys;cleanup_port_textures();next_texture=7;auto good=ui.GenerateTexture(rgba,{2,2});recovered=good!=0;ui.ReleaseTexture(good);}
    TEST_ASSERT_FALSE(threw);TEST_ASSERT_EQUAL_UINT64(0,result);TEST_ASSERT_EQUAL_UINT(0,leaked);TEST_ASSERT_EQUAL_UINT(1,rolled);TEST_ASSERT_TRUE(recovered);TEST_ASSERT_EQUAL_UINT(0,live_textures());TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
static void test_loaded_registry_oom_uses_existing_rollback(){
    bool threw=false,recovered=false;uintptr_t result=0;unsigned leaked=0,rolled=0;
    {JceRmlRenderInterface ui(nullptr);ui.SetPak(reinterpret_cast<JcePakArchive *>(1));Rml::Vector2i size;new_fail_after=0;try{result=ui.LoadTexture(size,"tiny.png");}catch(const std::bad_alloc &){threw=true;}new_fail_after=-1;leaked=live_textures();rolled=texture_destroys;cleanup_port_textures();next_texture=7;auto good=ui.LoadTexture(size,"tiny.png");recovered=good!=0;ui.ReleaseTexture(good);}
    TEST_ASSERT_FALSE(threw);TEST_ASSERT_EQUAL_UINT64(0,result);TEST_ASSERT_EQUAL_UINT(0,leaked);TEST_ASSERT_EQUAL_UINT(1,rolled);TEST_ASSERT_TRUE(recovered);TEST_ASSERT_EQUAL_UINT(0,live_textures());TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
static void test_generated_zero_index_encodes_renders_and_releases(){
    uintptr_t h=0;uint16_t bound=UINT16_MAX;unsigned bound_count=0,destroyed=0;
    {JceRmlRenderInterface ui(reinterpret_cast<JceRenderer *>(1));h=ui.GenerateTexture(rgba,{2,2});auto g=ui.CompileGeometry(vertices,indices);ui.RenderGeometry(g,{},h);bound=last_bound;bound_count=bindings;ui.ReleaseTexture(h);destroyed=texture_destroys;ui.ReleaseTexture(h);ui.ReleaseGeometry(g);}
    TEST_ASSERT_NOT_EQUAL(0,h);TEST_ASSERT_EQUAL_UINT16(0,bound);TEST_ASSERT_EQUAL_UINT(1,bound_count);TEST_ASSERT_EQUAL_UINT(1,destroyed);TEST_ASSERT_EQUAL_UINT(0,live_textures());TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
static void test_loaded_zero_index_and_context_retirement(){
    uintptr_t h=0;uint16_t bound=UINT16_MAX;unsigned before=99,after=0;
    {JceRmlRenderInterface ui(reinterpret_cast<JceRenderer *>(1));ui.SetPak(reinterpret_cast<JcePakArchive *>(1));Rml::Vector2i size;h=ui.LoadTexture(size,"tiny.png");auto g=ui.CompileGeometry(vertices,indices);ui.RenderGeometry(g,{},h);bound=last_bound;before=texture_destroys;ui.ReleaseGeometry(g);}
    after=texture_destroys;TEST_ASSERT_NOT_EQUAL(0,h);TEST_ASSERT_EQUAL_UINT16(0,bound);TEST_ASSERT_EQUAL_UINT(0,before);TEST_ASSERT_EQUAL_UINT(1,after);TEST_ASSERT_EQUAL_UINT(0,live_textures());TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
static void test_invalid_encoded_handles_cannot_alias_valid_texture(){
    unsigned bad_submissions=99,bad_destroys=99,valid_bindings=0;uint16_t bound=0;
    {JceRmlRenderInterface ui(reinterpret_cast<JceRenderer *>(1));auto h=ui.GenerateTexture(rgba,{2,2});auto g=ui.CompileGeometry(vertices,indices);ui.RenderGeometry(g,{},0);unsigned baseline=submissions;
     const uintptr_t bad[]={uintptr_t(UINT16_MAX)+1u,uintptr_t(UINT16_MAX)+2u,std::numeric_limits<uintptr_t>::max()};
     for(auto v:bad){ui.RenderGeometry(g,{},v);ui.ReleaseTexture(v);}ui.ReleaseTexture(0);bad_submissions=submissions-baseline;bad_destroys=texture_destroys;
     ui.RenderGeometry(g,{},h);valid_bindings=bindings;bound=last_bound;ui.ReleaseTexture(h);ui.ReleaseGeometry(g);}
    TEST_ASSERT_EQUAL_UINT(0,bad_submissions);TEST_ASSERT_EQUAL_UINT(0,bad_destroys);TEST_ASSERT_EQUAL_UINT(1,valid_bindings);TEST_ASSERT_EQUAL_UINT16(0,bound);TEST_ASSERT_EQUAL_UINT(1,texture_destroys);TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
static void test_upper_valid_index_preserves_full_handle_and_releases(){
    uintptr_t h=0;uint16_t bound=0;unsigned before=0;
    {JceRmlRenderInterface ui(reinterpret_cast<JceRenderer *>(1));next_texture=UINT16_MAX-1u;h=ui.GenerateTexture(rgba,{2,2});auto g=ui.CompileGeometry(vertices,indices);ui.RenderGeometry(g,{},h);bound=last_bound;ui.ReleaseTexture(h);before=texture_destroys;ui.ReleaseGeometry(g);}
    TEST_ASSERT_EQUAL_UINT64(UINT16_MAX,h);TEST_ASSERT_EQUAL_UINT16(UINT16_MAX-1u,bound);TEST_ASSERT_EQUAL_UINT(1,before);TEST_ASSERT_EQUAL_UINT(1,texture_destroys);TEST_ASSERT_EQUAL_UINT(0,live_textures());TEST_ASSERT_EQUAL_UINT(0,double_destroys);
}
int main(){setvbuf(stdout,nullptr,_IONBF,0);UNITY_BEGIN();RUN_TEST(test_geometry_object_allocation_failure_and_recovery);RUN_TEST(test_geometry_vertex_copy_oom_rolls_back);RUN_TEST(test_geometry_index_copy_oom_rolls_back);RUN_TEST(test_geometry_success_copies_and_releases_once);RUN_TEST(test_generated_memory_and_backend_failure_are_owned);RUN_TEST(test_generated_registry_oom_rolls_back_and_recovers);RUN_TEST(test_loaded_registry_oom_uses_existing_rollback);RUN_TEST(test_generated_zero_index_encodes_renders_and_releases);RUN_TEST(test_loaded_zero_index_and_context_retirement);RUN_TEST(test_invalid_encoded_handles_cannot_alias_valid_texture);RUN_TEST(test_upper_valid_index_preserves_full_handle_and_releases);return UNITY_END();}

/* Complete production owner with counted clock/font/window/draw boundaries.
 * The checks are active in Release too. No window, GPU, or font rasterizer runs. */
#include "perf_overlay/ports.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef JCE_TEST_PERF_OVERLAY_OWNER
#define JCE_TEST_PERF_OVERLAY_OWNER "application/jce_engine_perf_overlay.h"
#endif
#include JCE_TEST_PERF_OVERLAY_OWNER

const unsigned char jce_perf_overlay_font[] = {0};
const size_t jce_perf_overlay_font_size = sizeof jce_perf_overlay_font;

typedef struct RectCall { float x, y, width, height; } RectCall;
typedef struct TextCall { float x, y, scale; char text[80]; } TextCall;
typedef struct DrawCalls {
    RectCall rectangles[32];
    TextCall text[48];
    float graph[2*PERF_GRAPH_SAMPLES];
    unsigned rectangle_count, text_count, graph_calls;
    int graph_count;
} DrawCalls;

static DrawCalls s_draw;
static JceRenderer s_renderer;
static JceFont s_font;
static uint64_t s_now;
static unsigned s_clock_reads, s_sensor_opens, s_sensor_samples, s_sensor_closes;
static unsigned s_font_opens, s_window_reads, s_point_reads, s_checks, s_failures;
static int s_font_refuse, s_sensor_unavailable;

static void check(int condition, const char *expression, int line)
{
    ++s_checks;
    if (!condition) {
        ++s_failures;
        fprintf(stderr, "FAIL overlay:%d: %s\n", line, expression);
    }
}
#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

static int near(float value, float expected)
{
    return isfinite(value) && fabsf(value-expected)<=0.0005f*fmaxf(1.0f,fabsf(expected));
}

uint64_t jce_time_perf_counter(void) { ++s_clock_reads; return s_now; }
double jce_time_perf_to_ms(uint64_t start, uint64_t end) { return (double)(end-start); }
uint32_t jce_rgba(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
    return red | ((uint32_t)green<<8) | ((uint32_t)blue<<16) | ((uint32_t)alpha<<24);
}

void jce_draw_filled_rect(const JceRenderer *renderer, float x, float y,
                          float width, float height, uint32_t color)
{
    CHECK(renderer==&s_renderer);
    CHECK(color==jce_rgba(2,2,2,173));
    CHECK(s_draw.rectangle_count<32);
    if (s_draw.rectangle_count<32) {
        RectCall *call=&s_draw.rectangles[s_draw.rectangle_count++];
        call->x=x; call->y=y; call->width=width; call->height=height;
    }
}

void jce_draw_polyline(const JceRenderer *renderer, const float *xy,
                       int count, uint32_t color)
{
    CHECK(renderer==&s_renderer);
    CHECK(color==jce_rgba(0,255,0,255));
    CHECK(count>=2 && count<=PERF_GRAPH_SAMPLES);
    ++s_draw.graph_calls;
    if (count>=2 && count<=PERF_GRAPH_SAMPLES) {
        s_draw.graph_count=count;
        memcpy(s_draw.graph,xy,(size_t)count*2*sizeof(float));
    }
}

const char *jce_renderer_get_gpu_name(const JceRenderer *renderer)
{
    CHECK(renderer==&s_renderer); return "NVIDIA / fixture";
}
const char *jce_renderer_get_backend_name(const JceRenderer *renderer)
{
    CHECK(renderer==&s_renderer); return "D3D12 FL 12_2";
}
JceFont *jce_font_open_mem_ex(const void *bytes, size_t count, const char *label,
                             float size, const uint32_t *extra, int extra_count)
{
    ++s_font_opens;
    CHECK(bytes==jce_perf_overlay_font && count==jce_perf_overlay_font_size);
    CHECK(strcmp(label,"JCE performance overlay (mobile-adaptive-v6)")==0);
    CHECK(size==24.0f && extra==NULL && extra_count==0);
    return s_font_refuse ? NULL : &s_font;
}
void jce_text_draw_scaled(const JceRenderer *renderer, JceFont *font,
                          float x, float y, float scale,
                          const char *text, uint32_t color)
{
    CHECK(renderer==&s_renderer && font==&s_font);
    CHECK((color>>24)==255 && isfinite(x) && isfinite(y) && isfinite(scale));
    CHECK(s_draw.text_count<48);
    if (s_draw.text_count<48) {
        TextCall *call=&s_draw.text[s_draw.text_count++];
        call->x=x; call->y=y; call->scale=scale;
        snprintf(call->text,sizeof call->text,"%s",text);
    }
}
void jce_text_measure(const JceFont *font, const char *text, float *width, float *height)
{
    CHECK(font==&s_font);
    *width=(float)strlen(text)*14.4f; *height=24.0f;
}
void jce_window_get_size(JceWindow *window, uint32_t *width, uint32_t *height)
{
    ++s_window_reads; *width=window->width; *height=window->height;
}
void jce_window_get_point_size(const JceWindow *window, uint32_t *width, uint32_t *height)
{
    ++s_point_reads; *width=window->points; *height=window->point_height;
}
void jce_hud_sensor_open(JceHudSensor *sensor, int nvidia)
{
    ++s_sensor_opens; CHECK(nvidia==1);
    sensor->gpu_percent=s_sensor_unavailable ? -1 : 37;
    sensor->gpu_celsius=s_sensor_unavailable ? -1 : 55;
    sensor->cpu_percent=s_sensor_unavailable ? -1 : 15;
    sensor->used_ram_gib=s_sensor_unavailable ? -1 : 17.33;
    sensor->used_vram_gib=s_sensor_unavailable ? -1 : 0.52;
}
void jce_hud_sensor_sample(JceHudSensor *sensor) { (void)sensor; ++s_sensor_samples; }
void jce_hud_sensor_close(JceHudSensor *sensor) { (void)sensor; ++s_sensor_closes; }

#if JCE_PLATFORM_WEB
static int s_web_mode, s_web_begin_result;
static float s_css[5], s_received_css[5], s_web_scale;
static unsigned s_web_measures, s_web_begins, s_web_texts, s_web_graphs, s_web_closes;
static int s_web_refresh;
static float s_web_graph_first[2], s_web_graph_last[2];

void perf_overlay_web_keys(int enabled) { (void)enabled; }
void perf_overlay_web_close(void) { ++s_web_closes; }
int perf_web_measure(float *extent)
{
    ++s_web_measures;
    if (s_web_mode>0) memcpy(extent,s_css,sizeof s_css);
    return s_web_mode;
}
int perf_web_begin(int refresh, const unsigned char *font, unsigned length,
                    const float *extent, float scale)
{
    ++s_web_begins; s_web_refresh=refresh; s_web_scale=scale;
    CHECK(font==jce_perf_overlay_font && length==jce_perf_overlay_font_size);
    memcpy(s_received_css,extent,sizeof s_received_css);
    return s_web_begin_result;
}
void perf_web_text(float x, float y, float size, unsigned rgb,
                    const char *value, const char *unit)
{
    (void)rgb; (void)unit;
    ++s_web_texts;
    CHECK(isfinite(x) && isfinite(y) && size>0 && value && *value);
    if (strcmp(value,"GPU")==0) CHECK(x==11.0f && y==8.0f && size==24.0f);
}
void perf_web_graph(const float *xy, unsigned count)
{
    ++s_web_graphs;
    if (count>0) {
        s_web_graph_first[0]=xy[0]; s_web_graph_first[1]=xy[1];
        s_web_graph_last[0]=xy[2*(count-1)]; s_web_graph_last[1]=xy[2*(count-1)+1];
    }
}
size_t emscripten_get_heap_size(void) { return (size_t)64*1024*1024; }
#endif

static void reset_ports(void)
{
    memset(&s_draw,0,sizeof s_draw);
    s_now=1000; s_clock_reads=0; s_sensor_opens=0; s_sensor_samples=0; s_sensor_closes=0;
    s_font_opens=0; s_window_reads=0; s_point_reads=0; s_font_refuse=0; s_sensor_unavailable=0;
#if JCE_PLATFORM_WEB
    s_web_mode=0; s_web_begin_result=2; s_web_scale=0;
    s_web_measures=s_web_begins=s_web_texts=s_web_graphs=s_web_closes=0;
#endif
}

static const TextCall *text_call(const char *value)
{
    unsigned i;
    for (i=0;i<s_draw.text_count;i++)
        if (strcmp(s_draw.text[i].text,value)==0) return &s_draw.text[i];
    return NULL;
}

static void populated_overlay(EnginePerfOverlay *overlay)
{
    memset(overlay,0,sizeof *overlay);
    overlay->visible=true;
    overlay->count=PERF_GRAPH_SAMPLES;
    for (unsigned i=0;i<PERF_GRAPH_SAMPLES;i++) overlay->samples[i]=16.0f;
}

static void native_geometry(void)
{
    static const struct {
        const char *name;
        uint32_t width,height,points,point_height;
        float expected;
    } cases[]={
        {"tiny",1,1,1,1,1.0f/1200.0f},
        {"short",320,100,320,100,1.0f/12.0f},
        {"small",320,240,320,240,0.20f},
        {"portrait",360,640,360,640,0.30f},
        {"640p",640,360,640,360,0.30f},
        {"svga",800,600,800,600,0.50f},
        {"xga",1024,768,1024,768,0.64f},
        {"hd",1280,720,1280,720,0.60f},
        {"900p",1600,900,1600,900,0.75f},
        {"fhd",1920,1080,1920,1080,0.90f},
        {"qhd",2560,1440,2560,1440,1.20f},
        {"laptop",2560,1494,2560,1494,1.245f},
        {"wide",3440,1440,3440,1440,1.20f},
        {"ultrawide",5120,1440,5120,1440,1.20f},
        {"square",1200,1200,1200,1200,1.00f},
        {"uhd",3840,2160,3840,2160,1.80f},
        {"8k",7680,4320,7680,4320,3.60f},
        {"2x",3840,2160,1920,1080,1.80f},
        {"150pct",3840,2160,2560,1440,1.80f},
        {"mobile3x-portrait",1170,2532,390,844,1.65f},
        {"mobile2x-portrait",720,1600,360,800,1.10f},
        {"mobile3x-landscape",2532,1170,844,390,1.65f},
        {"mobile3x-compact",640,1280,320,640,1.10f},
        {"downsample",2560,1440,5120,2880,1.20f},
        {"no-points",1920,1080,0,0,0.90f},
        {"partial-points",1920,1080,1920,0,0.90f},
        {"unequal-ratio",3840,2160,1920,1440,1.80f},
        {"large-input",UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX,3579139.5f},
    };
    unsigned c;
    for (c=0;c<sizeof cases/sizeof cases[0];c++) {
        EnginePerfOverlay overlay;
        JceWindow window={cases[c].width,cases[c].height,cases[c].points,cases[c].point_height};
        const float scale=cases[c].expected;
        float left=1e30f,top=1e30f,right=0,bottom=0;
        unsigned failures=s_failures;
        reset_ports(); populated_overlay(&overlay);
        perf_overlay_draw(&overlay,&s_renderer,&window);
        CHECK(s_draw.rectangle_count==17);
        for (unsigned i=0;i<s_draw.rectangle_count;i++) {
            const RectCall *r=&s_draw.rectangles[i];
            CHECK(isfinite(r->x) && isfinite(r->y) && r->width>0 && r->height>0);
            left=fminf(left,r->x); top=fminf(top,r->y);
            right=fmaxf(right,r->x+r->width); bottom=fmaxf(bottom,r->y+r->height);
        }
        CHECK(near(left,8*scale) && near(top,8*scale));
        CHECK(near(right-left,352*scale) && near(bottom-top,236*scale));
        const float density=(window.points && window.point_height) ?
            fminf((float)window.width/window.points,(float)window.height/window.point_height) : 1.0f;
        const int dense_mobile=density>=1.5f && fminf((float)window.points,(float)window.point_height)>=320.0f &&
            fminf((float)window.points,(float)window.point_height)<=720.0f;
        CHECK(right/(float)window.width<=(dense_mobile ? 0.63f : 0.30001f));
        CHECK(bottom/(float)window.height<=(dense_mobile ? (window.width>window.height ? 0.401f : 0.22001f) : 0.20334f));
        const TextCall *gpu=text_call("GPU");
        CHECK(gpu!=NULL);
        if (gpu) CHECK(near(gpu->x,19*scale) && near(gpu->y,16*scale) && near(gpu->scale,scale));
        if (gpu) {
            const float logical_height=window.point_height ? (float)window.point_height : (float)window.height;
            const float logical_short=window.points && window.point_height ?
                fminf((float)window.points,(float)window.point_height) :
                fminf((float)window.width,(float)window.height);
            const float logical_scale=dense_mobile ? fmaxf(0.55f,logical_short/1200.0f) : logical_short/1200.0f;
            CHECK(near((24*gpu->scale/density)/logical_height,24*logical_scale/logical_height));
        }
        if ((uint64_t)window.width*9==(uint64_t)window.height*16 && !dense_mobile) {
            CHECK(near((right-left)/(float)window.width,0.165f));
            CHECK(near((bottom-top)/(float)window.height,0.19666667f));
        }
        const TextCall *unit=text_call("%");
        CHECK(unit!=NULL);
        if (unit) CHECK(near(unit->x,165.8f*scale) && near(unit->scale,0.55f*scale));
        CHECK(text_call("D3D12")!=NULL && text_call("JCE fixture")!=NULL);
#if !JCE_PLATFORM_WEB
        CHECK(text_call("FL 12_2")!=NULL);
#endif
        CHECK(text_call("GiB")!=NULL && text_call("Frametime")!=NULL);
        CHECK(s_draw.graph_calls==1 && s_draw.graph_count==PERF_GRAPH_SAMPLES);
        CHECK(near(s_draw.graph[0],22*scale));
        CHECK(near(s_draw.graph[2*(PERF_GRAPH_SAMPLES-1)],266*scale));
        for (unsigned i=0;i<(unsigned)s_draw.graph_count;i++) {
            CHECK(isfinite(s_draw.graph[2*i]) && isfinite(s_draw.graph[2*i+1]));
            CHECK(s_draw.graph[2*i]>=left && s_draw.graph[2*i]<=right);
            CHECK(s_draw.graph[2*i+1]>=top && s_draw.graph[2*i+1]<=bottom);
        }
        CHECK(s_font_opens==1 && s_sensor_opens==1 && s_sensor_samples==0);
        CHECK(s_window_reads==1 && s_point_reads==1);
        printf("%s native %-15s panel=%.2fx%.2f font=%.2f\n",
               s_failures==failures ? "PASS" : "FAIL",cases[c].name,right-left,bottom-top,gpu ? 24*gpu->scale : 0);
    }
}

static void proportional_resize(void)
{
    static const struct { uint32_t width,height,points,point_height; float expected; } cases[]={
        {640,360,640,360,0.30f},
        {1920,1080,1920,1080,0.90f},
        {3840,2160,3840,2160,1.80f},
        {3840,2160,1920,1080,1.80f},
        {3840,2160,2560,1440,1.80f},
        {2560,1440,1280,720,1.20f},
        {7680,4320,1920,1080,3.60f},
        {1920,1080,960,540,1.10f},
        {1170,2532,390,844,1.65f},
        {2532,1170,844,390,1.65f},
        {640,1280,320,640,1.10f},
        {320,180,320,180,0.15f},
    };
    EnginePerfOverlay overlay;
    reset_ports(); populated_overlay(&overlay);
    for (unsigned i=0;i<sizeof cases/sizeof cases[0];i++) {
        JceWindow window={cases[i].width,cases[i].height,cases[i].points,cases[i].point_height};
        memset(&s_draw,0,sizeof s_draw);
        s_now+=16;
        perf_overlay_draw(&overlay,&s_renderer,&window);
        CHECK(s_draw.rectangle_count==17);
        CHECK(near(s_draw.rectangles[0].width,352*cases[i].expected));
        const float density=(float)window.width/window.points;
        const float point_width=(float)window.points;
        const float point_short=fminf((float)window.points,(float)window.point_height);
        const int dense_mobile=density>=1.5f && point_short>=320.0f && point_short<=720.0f;
        const float logical_scale=dense_mobile ? fmaxf(0.55f,point_short/1200.0f) : point_short/1200.0f;
        const float expected_fraction=352.0f*logical_scale/point_width;
        CHECK(near((s_draw.rectangles[0].width/density)/point_width,expected_fraction));
        const TextCall *gpu=text_call("GPU");
        CHECK(gpu!=NULL);
        if (gpu) {
            const float logical_scale=dense_mobile ? fmaxf(0.55f,point_short/1200.0f) : point_short/1200.0f;
            CHECK(near((24*gpu->scale/density)/(float)window.point_height,
                       24*logical_scale/(float)window.point_height));
        }
        CHECK(s_font_opens==1 && s_sensor_opens==1 && s_sensor_samples==0);
        CHECK(s_point_reads==i+1);
    }
}

static void lifecycle_and_invalid(void)
{
    EnginePerfOverlay overlay={0};
    JceWindow window={1920,1080,1920,1080};
    reset_ports();
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_clock_reads==0 && s_window_reads==0 && s_point_reads==0 && s_draw.rectangle_count==0);
    perf_overlay_toggle(&overlay);
    CHECK(overlay.visible && overlay.count==0 && overlay.last_frame==0 && overlay.last_read==0);
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_sensor_opens==1 && s_sensor_samples==0 && overlay.count==0);
    CHECK(s_font_opens==1 && overlay.font==&s_font);
    memset(&s_draw,0,sizeof s_draw);
    s_now+=16; perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(overlay.count==1 && s_draw.graph_calls==0 && s_sensor_samples==0);
    memset(&s_draw,0,sizeof s_draw);
    s_now+=16; perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(overlay.count==2 && s_draw.graph_calls==1 && s_sensor_samples==0);
    s_now=1500; memset(&s_draw,0,sizeof s_draw);
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_sensor_samples==1 && s_sensor_opens==1 && s_font_opens==1);
    perf_overlay_toggle(&overlay);
    CHECK(!overlay.visible && s_sensor_closes==1 && overlay.font==&s_font);
    unsigned old_clock=s_clock_reads;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_clock_reads==old_clock);
    perf_overlay_toggle(&overlay);
    CHECK(overlay.count==0 && overlay.last_frame==0 && overlay.last_read==0);
    s_now+=16; memset(&s_draw,0,sizeof s_draw);
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_sensor_opens==2 && s_font_opens==1);

    reset_ports(); memset(&overlay,0,sizeof overlay); overlay.visible=true; s_font_refuse=1;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(!overlay.visible && overlay.font==NULL && s_sensor_closes==1);
    CHECK(s_draw.rectangle_count==0 && s_draw.text_count==0 && s_draw.graph_calls==0);

    reset_ports(); populated_overlay(&overlay); s_sensor_unavailable=1;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(text_call("N/A")!=NULL && text_call("GiB")==NULL && text_call("%")==NULL);

    reset_ports(); populated_overlay(&overlay); window.width=0;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_draw.rectangle_count==0 && s_draw.text_count==0 && s_font_opens==0);
    window.width=1920; window.height=0;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_draw.rectangle_count==0 && s_draw.graph_calls==0 && s_font_opens==0);
    CHECK(perf_overlay_scale_native(0,1080,0,1080)==0);
    CHECK(perf_overlay_scale_native(1920,0,1920,0)==0);
    CHECK(perf_overlay_scale_native(NAN,1080,1920,1080)==0);
    CHECK(perf_overlay_scale_native(1920,INFINITY,1920,1080)==0);
    CHECK(perf_overlay_scale_native(-1,1080,1920,1080)==0);
    CHECK(near(perf_overlay_scale_native(1920,1080,1920,1080),0.90f));
    CHECK(near(perf_overlay_scale_native(1170,2532,390,844),1.65f));
    CHECK(near(perf_overlay_scale_web(390,844,3),0.55f));
}

#if JCE_PLATFORM_WEB
static void web_bridge(void)
{
    static const float cases[][4]={
        {320,240,1,0.20f}, {800,600,1,0.50f},
        {1920,1080,1,0.90f}, {2560,1440,2,1.20f},
        {3840,2160,1.5f,1.80f}, {390,844,3,0.55f}, {844,390,3,0.55f},
        {320,568,3,0.55f}, {100.5f,200.25f,2,0.08375f}, {7680,4320,2,3.60f},
    };
    for (unsigned i=0;i<sizeof cases/sizeof cases[0];i++) {
        EnginePerfOverlay overlay;
        JceWindow window={3840,2160,1920,1080};
        reset_ports(); populated_overlay(&overlay);
        s_web_mode=1; s_css[0]=-13; s_css[1]=27;
        s_css[2]=cases[i][0]; s_css[3]=cases[i][1]; s_css[4]=cases[i][2];
        perf_overlay_draw(&overlay,&s_renderer,&window);
        CHECK(s_web_measures==1 && s_web_begins==1 && s_web_refresh==1);
        CHECK(near(s_web_scale,cases[i][3]));
        CHECK(memcmp(s_css,s_received_css,sizeof s_css)==0);
        CHECK(s_web_texts>0 && s_web_graphs==1 && s_font_opens==0);
        CHECK(s_draw.rectangle_count==0 && s_draw.text_count==0 && s_draw.graph_calls==0);
        CHECK(near(s_web_graph_first[0],14.0f) && near(s_web_graph_last[0],258.0f));
        unsigned text_count=s_web_texts;
        s_web_begin_result=1; s_now+=16;
        perf_overlay_draw(&overlay,&s_renderer,&window);
        CHECK(s_web_refresh==0 && s_web_texts==text_count && s_web_graphs==2);
        perf_overlay_toggle(&overlay);
        CHECK(s_web_closes==1);
    }
    EnginePerfOverlay overlay;
    JceWindow window={1920,1080,1920,1080};
    reset_ports(); populated_overlay(&overlay); s_web_mode=-1;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_web_begins==0 && s_draw.rectangle_count==0 && s_font_opens==0);
    s_web_mode=1; s_css[2]=NAN; s_css[3]=1080;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_web_begins==0 && s_draw.rectangle_count==0 && s_font_opens==0);
    reset_ports(); populated_overlay(&overlay); s_web_mode=1; s_web_begin_result=0;
    s_css[0]=s_css[1]=0; s_css[2]=1280; s_css[3]=720; s_css[4]=2;
    perf_overlay_draw(&overlay,&s_renderer,&window);
    CHECK(s_web_begins==1 && s_font_opens==1 && s_draw.rectangle_count==17);
    CHECK(s_web_graphs==0 && near(s_draw.rectangles[0].width,316.8f));
}
#endif

int main(void)
{
    native_geometry();
    proportional_resize();
    lifecycle_and_invalid();
#if JCE_PLATFORM_WEB
    web_bridge();
#endif
    printf("PERF_OVERLAY_OWNER: %s checks=%u failures=%u web_bridge=%d\n",
           s_failures ? "FAIL" : "PASS",s_checks,s_failures,JCE_PLATFORM_WEB);
    return s_failures ? 1 : 0;
}

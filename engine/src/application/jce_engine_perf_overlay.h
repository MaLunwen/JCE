/* Engine-owned overlay. Draw into the final UI view without taking ownership of
 * a game's RmlUi context, input focus or simulation clock. */
#ifndef JCE_ENGINE_PERF_OVERLAY_H
#define JCE_ENGINE_PERF_OVERLAY_H

#include "os/core/jce_machine_hud_stats.h"
#include <jce/jce_version.h>
#include <jce/os/core/jce_timer.h>
#include <jce/renderer/jce_primitives.h>
#include <jce/renderer/jce_renderer.h>
#include <jce/renderer/jce_text.h>
#include <jce/os/platform/jce_window.h>
#if JCE_PLATFORM_WEB
#include <emscripten.h>
#include <emscripten/heap.h>
#endif
#include <stdio.h>
#include <math.h>
#include <string.h>

extern const unsigned char jce_perf_overlay_font[];
extern const size_t jce_perf_overlay_font_size;

enum { PERF_GRAPH_SAMPLES = 200 };
typedef struct EnginePerfOverlay {
    bool visible;
    JceFont *font;
    JceHudSensor sensors;
    uint64_t last_frame, last_read;
    float samples[PERF_GRAPH_SAMPLES];
    unsigned head, count;
    char gpu[16], gpu_temp[16], cpu[16], ram[16], vram[16], fps[16], ms[16];
} EnginePerfOverlay;

#if JCE_PLATFORM_WEB
/* A game's DOM HUD can sit above the GPU canvas. Use a pointer-transparent
 * overlay there; a fullscreen canvas or worker uses the native drawing path. */
EM_JS(void, perf_overlay_web_keys, (int enabled), {
    if (typeof window === 'undefined') return;
    const old = Module['jcePerfKey'];
    if (old) window.removeEventListener('keydown',old,true);
    delete Module['jcePerfKey'];
    if (enabled) {
        const key = function(event) {
            if (event.code === 'F3' && !event.altKey && !event.ctrlKey && !event.metaKey && !event.shiftKey)
                event.preventDefault();
        };
        Module['jcePerfKey'] = key;
        window.addEventListener('keydown',key,true);
    }
});

EM_JS(void, perf_overlay_web_close, (void), {
    const overlay = Module['jcePerfCanvas'];
    if (overlay) overlay.remove();
    delete Module['jcePerfCanvas'];
});

/* Observe CSS geometry once. The common C policy below chooses its scale;
 * devicePixelRatio belongs only to the browser backing-store conversion. */
EM_JS(int, perf_web_measure, (float *extent), {
    if (typeof document === 'undefined' || typeof window === 'undefined') return 0;
    const game=Module['canvas'];
    if (!game || !game.getBoundingClientRect || document.fullscreenElement===game) {
        const old=Module['jcePerfCanvas'];
        if (old) old.hidden=true;
        return 0;
    }
    const b=game.getBoundingClientRect();
    if (![b.left,b.top,b.width,b.height].every(Number.isFinite) || b.width<=0 || b.height<=0) {
        const old=Module['jcePerfCanvas'];
        if (old) old.hidden=true;
        return -1;
    }
    const ratio=window.devicePixelRatio;
    const at=extent>>2;
    HEAPF32[at]=b.left; HEAPF32[at+1]=b.top;
    HEAPF32[at+2]=b.width; HEAPF32[at+3]=b.height;
    HEAPF32[at+4]=Number.isFinite(ratio) && ratio>0 ? ratio : 1;
    return 1;
});

EM_JS(int, perf_web_begin, (int refresh, const unsigned char *font, unsigned length,
                           const float *extent, float scale), {
    const at=extent>>2, left=HEAPF32[at], top=HEAPF32[at+1], dpr=HEAPF32[at+4];
    let el=Module['jcePerfCanvas'];
    if (!el) {
        el=document.createElement('canvas');
        el.setAttribute('aria-label','JCE performance');
        el.style.cssText='position:fixed;inset:auto;margin:0;padding:0;border:0;pointer-events:none;z-index:2147483647';
        Module['jcePerfCanvas']=el;
    }
    if (!Module['jceHudFont'] && typeof FontFace!=='undefined') {
        const face=new FontFace('JCEUnispace',HEAPU8.slice(font,font+length).buffer);
        Module['jceHudFont']=face;
        face.load().then(f=>document.fonts.add(f)).catch(()=>{});
    }
    const parent=document.fullscreenElement || document.body;
    if (el.parentNode!==parent) parent.appendChild(el);
    el.hidden=false;
    const w=Math.max(1,Math.round(352*scale*dpr)), h=Math.max(1,Math.round(236*scale*dpr));
    el.style.left=(left+8*scale)+'px';
    el.style.top=(top+8*scale)+'px';
    el.style.width=(352*scale)+'px';
    el.style.height=(236*scale)+'px';
    let cache=el['labels'];
    if (!cache) cache=el['labels']=document.createElement('canvas');
    if (el.width!==w || el.height!==h || cache.width!==w || cache.height!==h) {
        el.width=cache.width=w; el.height=cache.height=h; refresh=1;
    }
    const ctx=el.getContext('2d'), layer=cache.getContext('2d');
    if (!ctx || !layer) { el.hidden=true; return 0; }
    if (refresh) {
        layer.setTransform(w/352,0,0,h/236,0,0);
        layer.clearRect(0,0,352,236);
        layer.fillStyle='rgba(2,2,2,.68)';
        layer.beginPath();
        layer.moveTo(8,0);layer.arcTo(352,0,352,236,8);layer.arcTo(352,236,0,236,8);
        layer.arcTo(0,236,0,0,8);layer.arcTo(0,0,352,0,8);layer.closePath();layer.fill();
    }
    return refresh ? 2 : 1;
});

EM_JS(void, perf_web_text, (float x, float y, float size, unsigned rgb, const char *value, const char *unit), {
    const c=Module['jcePerfCanvas']['labels'].getContext('2d');
    c.textBaseline='top';
    c.font=size+'px JCEUnispace, monospace';
    c.fillStyle='#'+rgb.toString(16).padStart(6,'0');
    const str=UTF8ToString(value);
    c.fillText(str,x,y);
    if (unit) {
        x+=c.measureText(str).width+1;
        c.font=(size*.55)+'px JCEUnispace, monospace';
        c.fillText(UTF8ToString(unit),x,y+1);
    }
});

EM_JS(void, perf_web_graph, (const float *xy, unsigned count), {
    const el=Module['jcePerfCanvas'], ctx=el.getContext('2d');
    ctx.setTransform(el.width/352,0,0,el.height/236,0,0);
    ctx.clearRect(0,0,352,236);
    ctx.drawImage(el['labels'],0,0,352,236);
    if (count<2) return;
    const p=xy>>2;
    ctx.beginPath();ctx.moveTo(HEAPF32[p],HEAPF32[p+1]);
    for (let i=1;i<count;i++) ctx.lineTo(HEAPF32[p+2*i],HEAPF32[p+2*i+1]);
    ctx.strokeStyle='#00ff00';ctx.lineWidth=1.4;ctx.stroke();
});
#endif

static void perf_overlay_toggle(EnginePerfOverlay *p)
{
    p->visible = !p->visible;
    p->head = p->count = 0;
    p->last_frame = p->last_read = 0;
    if (!p->visible) {
        jce_hud_sensor_close(&p->sensors);
#if JCE_PLATFORM_WEB
        perf_overlay_web_close();
#endif
    }
}

static void perf_format(char *out, size_t capacity, const char *format, double value)
{
    if (value >= 0 && isfinite(value)) snprintf(out,capacity,format,value);
    else snprintf(out,capacity,"N/A");
}

static void perf_overlay_read(EnginePerfOverlay *p, double average)
{
    const JceHudSensor *s=&p->sensors;
    perf_format(p->gpu,sizeof p->gpu,"%.0f",s->gpu_percent);
    perf_format(p->gpu_temp,sizeof p->gpu_temp,"%.0f",s->gpu_celsius);
    perf_format(p->cpu,sizeof p->cpu,"%.0f",s->cpu_percent);
    perf_format(p->vram,sizeof p->vram,"%.2f",s->used_vram_gib);
    perf_format(p->ram,sizeof p->ram,"%.2f",s->used_ram_gib);
    perf_format(p->fps,sizeof p->fps,"%.0f",average>0 ? 1000.0/average : -1);
    perf_format(p->ms,sizeof p->ms,"%.1f",average>0 ? average : -1);
}

typedef struct PerfPainter {
    JceRenderer *renderer;
    JceFont *font;
    float scale;
    int web;
} PerfPainter;

static uint32_t perf_color(unsigned rgb)
{
    return jce_rgba((rgb>>16)&255,(rgb>>8)&255,rgb&255,255);
}

/* One layout supplies native glyphs and the browser's topmost transparent canvas. */
static void perf_text(const PerfPainter *d,float x,float y,float size,unsigned rgb,
                      const char *value,const char *unit)
{
    if (!value || !*value) return;
    if (strcmp(value,"N/A")==0) unit=NULL;
#if JCE_PLATFORM_WEB
    if (d->web) { perf_web_text(x,y,size,rgb,value,unit); return; }
#endif
    const float factor=d->scale*size/24.0f;
    const uint32_t color=perf_color(rgb);
    jce_text_draw_scaled(d->renderer,d->font,(8+x)*d->scale,(8+y)*d->scale,factor,value,color);
    if (unit) {
        float width=0, height=0;
        jce_text_measure(d->font,value,&width,&height);
        jce_text_draw_scaled(d->renderer,d->font,(9+x)*d->scale+width*factor,
                             (9+y)*d->scale,factor*.55f,unit,color);
    }
}

static void perf_background(const PerfPainter *d)
{
    /* Tile disjoint strips to preserve uniform alpha through rounded corners. */
    const uint32_t color=jce_rgba(2,2,2,173);
    const float s=d->scale;
    jce_draw_filled_rect(d->renderer,8*s,16*s,352*s,220*s,color);
    for (int i=0;i<8;i++) {
        float dy=7.5f-i, inset=8.0f-sqrtf(64.0f-dy*dy);
        jce_draw_filled_rect(d->renderer,(8+inset)*s,(8+i)*s,(352-2*inset)*s,s,color);
        jce_draw_filled_rect(d->renderer,(8+inset)*s,(243-i)*s,(352-2*inset)*s,s,color);
    }
}

/* Scale in logical points, then convert once to drawable pixels. On dense
 * phone-sized viewports, retain a readable minimum logical scale; large
 * displays remain fully proportional with no upper pixel cap. Web uses CSS
 * points and applies DPR only to the canvas backing store. */
static float perf_overlay_logical_scale(float width, float height, float density)
{
    if (!isfinite(width) || !isfinite(height) || width<=0.0f || height<=0.0f)
        return 0.0f;
    float scale=fminf(width,height)/1200.0f;
    if (isfinite(density) && density>=1.5f && fminf(width,height)>=320.0f &&
        fminf(width,height)<=720.0f)
        scale=fmaxf(scale,0.55f);
    return scale;
}

static float perf_overlay_scale_native(float pixel_width, float pixel_height,
                                       float point_width, float point_height)
{
    if (!isfinite(pixel_width) || !isfinite(pixel_height) ||
        pixel_width<=0.0f || pixel_height<=0.0f) return 0.0f;
    float density=1.0f;
    if (isfinite(point_width) && isfinite(point_height) &&
        point_width>0.0f && point_height>0.0f) {
        const float dx=pixel_width/point_width, dy=pixel_height/point_height;
        if (isfinite(dx) && isfinite(dy) && dx>0.0f && dy>0.0f)
            density=fminf(dx,dy);
    } else {
        point_width=pixel_width;
        point_height=pixel_height;
    }
    return perf_overlay_logical_scale(point_width,point_height,density)*density;
}

static float perf_overlay_scale_web(float css_width, float css_height, float dpr)
{
    if (!isfinite(dpr) || dpr<=0.0f) dpr=1.0f;
    return perf_overlay_logical_scale(css_width,css_height,dpr);
}

static void perf_overlay_draw(EnginePerfOverlay *p,JceRenderer *renderer,JceWindow *window)
{
    if (!p->visible) return;
    const uint64_t now=jce_time_perf_counter();
    if (p->last_frame) {
        p->samples[p->head]=(float)jce_time_perf_to_ms(p->last_frame,now);
        p->head=(p->head+1)%PERF_GRAPH_SAMPLES;
        if (p->count<PERF_GRAPH_SAMPLES) p->count++;
    }
    p->last_frame=now;
    const bool refresh=!p->last_read || jce_time_perf_to_ms(p->last_read,now)>=500;
    if (refresh) {
        if (p->last_read) jce_hud_sensor_sample(&p->sensors);
        else {
            const char *device=jce_renderer_get_gpu_name(renderer);
            jce_hud_sensor_open(&p->sensors,device && strncmp(device,"NVIDIA /",8)==0);
        }
        double sum=0;
        for (unsigned i=0;i<p->count;i++) sum+=p->samples[i];
        perf_overlay_read(p,p->count ? sum/p->count : 0);
        p->last_read=now;
    }
    uint32_t width=0,height=0,point_width=0,point_height=0;
    jce_window_get_size(window,&width,&height);
    jce_window_get_point_size(window,&point_width,&point_height);
    if (!width || !height) return;
    PerfPainter d={renderer,p->font,perf_overlay_scale_native((float)width,(float)height,
        (float)point_width,(float)point_height),0};
#if JCE_PLATFORM_WEB
    float web_extent[5];
    const int web_extent_status=perf_web_measure(web_extent);
    if (web_extent_status<0) return;
    if (web_extent_status>0) {
        const float css_scale=perf_overlay_scale_web(web_extent[2],web_extent[3],web_extent[4]);
        if (css_scale<=0.0f) return;
        d.web=perf_web_begin(refresh,jce_perf_overlay_font,(unsigned)jce_perf_overlay_font_size,
                            web_extent,css_scale);
    }
#endif
    if (!d.web) {
        if (!p->font) p->font=jce_font_open_mem_ex(jce_perf_overlay_font,jce_perf_overlay_font_size,
                                                   "JCE performance overlay (mobile-adaptive-v6)",24.0f,NULL,0);
        if (!p->font) { perf_overlay_toggle(p); return; }
        d.font=p->font;
        perf_background(&d);
    }
    if (d.web!=1) {
        const unsigned white=0xffffff, api=0xeb5b5b;
        const char *backend=jce_renderer_get_backend_name(renderer);
        const char *short_api=backend ? backend : "JCE";
        const char *version=NULL;
        if (strstr(short_api,"D3D12 FL ")==short_api || strstr(short_api,"D3D11 FL ")==short_api) {
            version=short_api+6;
            short_api=short_api[4]=='2' ? "D3D12" : "D3D11";
        } else if (strstr(short_api,"Vulkan ")==short_api) {
            version=short_api+7;
            short_api="Vulkan";
        } else if (strstr(short_api,"OpenGL ")==short_api && !strstr(short_api,"OpenGL ES")) {
            version=short_api+7;
            short_api="OpenGL";
        } else if (strstr(short_api,"Direct3D 12")) short_api="D3D12";
        else if (strstr(short_api,"Direct3D 11")) short_api="D3D11";
        else if (strstr(short_api,"OpenGL ES")) short_api="GLES";
#if JCE_PLATFORM_WEB
        if (strstr(short_api,"GLES") || strstr(short_api,"OpenGL")) short_api="WebGL2";
#endif
        perf_text(&d,11,8,24,0x2e9762,"GPU",NULL);
        perf_text(&d,128,8,24,white,p->gpu,"%");
        perf_text(&d,215,8,24,white,p->gpu_temp,"\xc2\xb0""C");
        perf_text(&d,11,33,24,0x2e97cb,"CPU",NULL);
        perf_text(&d,128,33,24,white,p->cpu,"%");
        perf_text(&d,215,33,24,white,"N/A",NULL);
        perf_text(&d,11,58,24,0xad64c1,"VRAM",NULL);
        perf_text(&d,128,58,24,white,p->vram,"GiB");
        perf_text(&d,11,83,24,0xc26693,"RAM",NULL);
        perf_text(&d,128,83,24,white,p->ram,"GiB");
        perf_text(&d,11,108,24,api,short_api,NULL);
        perf_text(&d,128,108,24,white,p->fps,"FPS");
        perf_text(&d,215,108,24,white,p->ms,"ms");
        perf_text(&d,11,135,13,api,"JCE " JCE_VERSION_STR,NULL);
        if (d.web==0 && version) perf_text(&d,128,135,13,white,version,NULL);
#if JCE_PLATFORM_WEB
        char wasm[40];
        snprintf(wasm,sizeof wasm,"WASM %.0f",emscripten_get_heap_size()/1048576.0);
        perf_text(&d,128,135,13,white,wasm,"MiB");
#endif
        perf_text(&d,11,158,14,api,"Frametime",NULL);
        perf_text(&d,272,179,14,white,p->ms,"ms");
    }
    float xy[2*PERF_GRAPH_SAMPLES],range=33.3333f;
    for (unsigned i=0;i<p->count;i++) range=fmaxf(range,p->samples[i]);
    for (unsigned i=0;i<p->count;i++) {
        const unsigned j=(p->head+PERF_GRAPH_SAMPLES-p->count+i)%PERF_GRAPH_SAMPLES;
        xy[2*i]=14+244.0f*(PERF_GRAPH_SAMPLES-p->count+i)/(PERF_GRAPH_SAMPLES-1);
        xy[2*i+1]=225-48*p->samples[j]/range;
    }
#if JCE_PLATFORM_WEB
    if (d.web) { perf_web_graph(xy,p->count); return; }
#endif
    for (unsigned i=0;i<2*p->count;i++) xy[i]=(xy[i]+8)*d.scale;
    if (p->count>=2) jce_draw_polyline(renderer,xy,(int)p->count,jce_rgba(0,255,0,255));
}
#endif

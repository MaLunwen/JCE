"""Actual async upload owner with typed CPU ports; no GPU/timing acceptance."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("model_budget_recovery", ROOT / "tools/tests/test_scene_renderer_cache_recovery.py")
RECOVERY = importlib.util.module_from_spec(spec)
spec.loader.exec_module(RECOVERY)
C_RUN = RECOVERY.load("test_material_owned_cleanup.py", "model_budget_c_runner")

PORTS = r"""
static bool budget_candidate=false, budget_diagnostics=false;
static uint64_t clock_ns=0, upload_cost_ns=0, upload_bytes=42;
static unsigned upload_calls=0, cpu_consumed=0, cpu_freed=0, info_rows=0;
static unsigned clock_reads=0, bounds_notes=0;
static char loading_info[2048];
static const char *budget_getenv(const char *name) {
    if(!strcmp(name,"JCE_DIAG_MODEL_UPLOAD_BUDGET"))return budget_candidate?"1":NULL;
    if(!strcmp(name,"JCE_KPI_ASSET_LOG"))return budget_diagnostics?"typed-port.csv":NULL;
    return NULL;
}
static void budget_info(const char *tag,const char *format,...) {
    (void)tag;
    if(!strstr(format,"model loading schema=1"))return;
    va_list args;va_start(args,format);
    vsnprintf(loading_info,sizeof loading_info,format,args);va_end(args);++info_rows;
}
#define getenv budget_getenv
"""

CONTROL = r"""
static JceSceneRenderer fresh(bool candidate,bool diagnostics) {
    JceSceneRenderer sr={};sr.pak=(JcePakArchive *)&model;
    budget_candidate=candidate;budget_diagnostics=diagnostics;capture=false;
    clock_ns=upload_cost_ns=0;upload_bytes=42;fail_upload=false;
    upload_calls=cpu_consumed=cpu_freed=0;clock_reads=bounds_notes=0;info_rows=0;loading_info[0]=0;
    ++current_frame;return sr;
}
static void queue_three(JceSceneRenderer *sr,unsigned serial) {
    task.terminal=false;task.state=JCE_ASYNC_STATE_SUCCEEDED;
    for(unsigned i=0;i<3;++i) {
        char path[64];snprintf(path,sizeof path,"budget-%u-%u.glb",serial,i);
        if(sr_get_model(sr,path,i))abort();
        SrModelCache *entry=sr_get_model(sr,path,i);
        if(!entry||!entry->pending)abort();
        entry->job->cpu=&cpu;
    }
    task.terminal=true;
}
int main(void) {
    unsigned released=releases;
    JceSceneRenderer sr=fresh(false,false);queue_three(&sr,1);
    sr_model_poll(&sr);
    REQUIRE(sr.model_inflight==2&&upload_calls==1&&releases==released+1);
    sr_model_poll(&sr);REQUIRE(upload_calls==1);
    ++current_frame;sr_model_poll(&sr);REQUIRE(upload_calls==2);
    ++current_frame;sr_model_poll(&sr);REQUIRE(upload_calls==3&&sr.model_inflight==0);
    REQUIRE(!sr.model_loading_stats.enabled&&sr.model_loading_stats.handoffs==0&&info_rows==0&&clock_reads==0);
    jce_scene_renderer_invalidate_model_cache(&sr);

    sr=fresh(true,false);queue_three(&sr,2);sr_model_poll(&sr);
    REQUIRE(sr.model_inflight==0&&upload_calls==3&&sr.model_upload_budget.handoffs==3&&bounds_notes==3&&clock_reads==6);
    queue_three(&sr,3);sr_model_poll(&sr);sr_model_poll(&sr);
    REQUIRE(sr.model_inflight==3&&upload_calls==3);
    ++current_frame;sr_model_poll(&sr);REQUIRE(sr.model_inflight==0&&upload_calls==6);
    queue_three(&sr,4);sr.model_upload_frame_valid=false;sr_model_poll(&sr);
    REQUIRE(upload_calls==9&&sr.model_inflight==0);
    queue_three(&sr,5);current_frame=UINT32_MAX;sr_model_poll(&sr);REQUIRE(upload_calls==12);
    queue_three(&sr,6);current_frame=0;sr_model_poll(&sr);REQUIRE(upload_calls==15);
    jce_scene_renderer_invalidate_model_cache(&sr);
    REQUIRE(!sr.model_upload_frame_valid&&sr.model_upload_budget.handoffs==0);

    sr=fresh(true,false);upload_cost_ns=1000000;queue_three(&sr,7);sr_model_poll(&sr);
    REQUIRE(upload_calls==1&&sr.model_inflight==2&&sr.model_upload_budget.elapsed_ns==1000000);
    sr_model_poll(&sr);REQUIRE(upload_calls==1);
    ++current_frame;sr_model_poll(&sr);REQUIRE(upload_calls==2);
    jce_scene_renderer_invalidate_model_cache(&sr);

    sr=fresh(true,false);upload_bytes=UINT64_C(4194304);queue_three(&sr,8);sr_model_poll(&sr);
    REQUIRE(upload_calls==1&&sr.model_inflight==2&&sr.model_upload_budget.bytes==upload_bytes);
    jce_scene_renderer_invalidate_model_cache(&sr);
    sr=fresh(true,false);upload_bytes=UINT64_C(3145728);queue_three(&sr,9);sr_model_poll(&sr);
    REQUIRE(upload_calls==2&&sr.model_inflight==1&&sr.model_upload_budget.bytes==UINT64_C(6291456));
    jce_scene_renderer_invalidate_model_cache(&sr);
    sr=fresh(true,false);upload_bytes=0;queue_three(&sr,10);sr_model_poll(&sr);
    REQUIRE(upload_calls==3&&sr.model_inflight==0&&sr.model_upload_budget.handoffs==3);
    jce_scene_renderer_invalidate_model_cache(&sr);

    sr=fresh(true,true);queue_three(&sr,11);task.terminal=false;sr_model_poll(&sr);
    REQUIRE(upload_calls==0&&sr.model_inflight==3&&sr.model_upload_budget.handoffs==0);
    task.terminal=true;task.state=0;released=releases;sr_model_poll(&sr);
    REQUIRE(upload_calls==0&&sr.model_inflight==0&&cpu_freed==3&&releases==released+3);
    REQUIRE(sr.model_loading_stats.handoffs==3&&sr.model_loading_stats.upload_calls==0);
    for(uint32_t i=0;i<sr.model_cache_capacity;++i)if(sr.model_cache[i])REQUIRE(sr.model_cache[i]->failed);
    jce_scene_renderer_invalidate_model_cache(&sr);

    sr=fresh(true,true);queue_three(&sr,111);task.terminal=false;released=releases;
    jce_scene_renderer_invalidate_model_cache(&sr);
    REQUIRE(upload_calls==0&&cpu_freed==3&&releases==released+3&&
        sr.model_inflight==0&&!sr.model_cache&&sr.model_cache_generation==1);

    sr=fresh(true,true);fail_upload=true;queue_three(&sr,12);sr_model_poll(&sr);
    REQUIRE(upload_calls==3&&cpu_consumed==3&&cpu_freed==0&&sr.model_inflight==0);
    REQUIRE(sr.model_loading_stats.handoffs==3&&sr.model_loading_stats.upload_calls==3&&
        sr.model_loading_stats.upload_successes==0&&sr.model_loading_stats.upload_bytes==0);
    jce_scene_renderer_invalidate_model_cache(&sr);

    sr=fresh(true,true);queue_three(&sr,13);
    REQUIRE(sr_get_model(&sr,"deferred.glb",50)==NULL);
    REQUIRE(sr.model_loading_stats.attempts==4&&sr.model_loading_stats.admitted==3&&
        sr.model_loading_stats.deferred==1);
    sr_model_poll(&sr);REQUIRE(info_rows==1&&strstr(loading_info,"pending=3 resident=0"));
    REQUIRE(sr.model_loading_stats.handoffs==3&&sr.model_loading_stats.upload_calls==3&&
        sr.model_loading_stats.upload_successes==3&&sr.model_loading_stats.upload_bytes==126);
    for(unsigned i=0;i<29;++i){++current_frame;sr_model_poll(&sr);}REQUIRE(info_rows==1);
    ++current_frame;sr_model_poll(&sr);
    REQUIRE(info_rows==2&&strstr(loading_info,"pending=0 resident=3")&&
        strstr(loading_info,"handoffs=3 upload_calls=3 upload_successes=3 upload_bytes=126")&&
        strstr(loading_info,"epoch=0")&&strstr(loading_info,"count_complete=1 final=0"));
    sr.model_loading_stats.attempts=UINT64_MAX;
    sr_model_loading_add(&sr.model_loading_stats,&sr.model_loading_stats.attempts,1);
    REQUIRE(sr.model_loading_stats.saturated&&sr.model_loading_stats.attempts==UINT64_MAX);
    jce_scene_renderer_invalidate_model_cache(&sr);
    REQUIRE(info_rows==3&&strstr(loading_info,"count_complete=0 final=1")&&
        sr.model_cache_generation==1&&!sr.model_loading_stats.configured&&sr.model_loading_stats.attempts==0);
    puts("Model upload actual-owner controls PASS");return 0;
}
"""

C_CONTROL = r"""
#include <stdio.h>
#include "middleware/scene/jce_sr_model_upload_budget.h"
#define CHECK(value) do {if(!(value)){fprintf(stderr,"budget numeric failed %d\n",__LINE__);return 4;}}while(0)
int main(void) {
    SrModelUploadBudget budget={0};
    CHECK(sr_model_upload_budget_allows(&budget));
    sr_model_upload_budget_charge(&budget,0,4,4);
    sr_model_upload_budget_charge(&budget,0,4,4);
    CHECK(sr_model_upload_budget_allows(&budget));
    sr_model_upload_budget_charge(&budget,0,4,4);
    CHECK(!sr_model_upload_budget_allows(&budget)&&budget.handoffs==3);
    budget=(SrModelUploadBudget){0};sr_model_upload_budget_charge(&budget,0,9,8);
    CHECK(budget.saturated&&budget.elapsed_ns==UINT64_MAX&&!sr_model_upload_budget_allows(&budget));
    budget=(SrModelUploadBudget){0};budget.bytes=UINT64_MAX-2;
    budget.elapsed_ns=UINT64_MAX-2;sr_model_upload_budget_charge(&budget,4,0,4);
    CHECK(budget.saturated&&budget.bytes==UINT64_MAX&&budget.elapsed_ns==UINT64_MAX);
    SrModelLoadingStats stats={0};stats.attempts=UINT64_MAX;
    sr_model_loading_add(&stats,&stats.attempts,1);CHECK(!stats.saturated);
    stats.enabled=true;sr_model_loading_add(&stats,&stats.attempts,1);
    CHECK(stats.saturated&&stats.attempts==UINT64_MAX);
    return 0;
}
"""


def replace_once(code,old,new):
    if code.count(old)!=1:raise AssertionError("Expected one exact production/typed-port wire: "+old)
    return code.replace(old,new,1)


def probe(mutation=None):
    code=replace_once(RECOVERY.model_probe(),RECOVERY.MODEL_CONTROL,CONTROL)
    code=replace_once(code,'#define LOG_TAG "controlled-cache-owner"',PORTS+'#define LOG_TAG "controlled-cache-owner"')
    code=replace_once(code,'#define LOG_INFO(...) ((void)0)','#define LOG_INFO budget_info')
    code=replace_once(code,'static uint64_t jce_time_ticks_ns(void) {return 0;}',
        'static uint64_t jce_time_ticks_ns(void) {++clock_reads;return clock_ns;}')
    code=replace_once(code,'static uint64_t jce_model_gpu_bytes(JceModel *value) {(void)value;return 42;}',
        'static uint64_t jce_model_gpu_bytes(JceModel *value) {(void)value;return upload_bytes;}')
    code=replace_once(code,'static JceModel *jce_model_upload_gltf_cpu(JceModelCpu *value) {(void)value;return fail_upload?NULL:&model;}',
        'static JceModel *jce_model_upload_gltf_cpu(JceModelCpu *value) {(void)value;++upload_calls;++cpu_consumed;clock_ns+=upload_cost_ns;return fail_upload?NULL:&model;}')
    code=replace_once(code,'static void jce_model_gltf_cpu_free(JceModelCpu *value) {(void)value;}',
        'static void jce_model_gltf_cpu_free(JceModelCpu *value) {(void)value;++cpu_freed;}')
    code=replace_once(code,'(void)path;(void)ready;if(sr->model_bounds_enabled) abort();',
        '(void)path;(void)ready;++bounds_notes;if(sr->model_bounds_enabled) abort();')
    if mutation=='old_candidate_ignored':
        code=replace_once(code,'const bool candidate = sr->model_loading_stats.candidate;','const bool candidate = false;')
    elif mutation=='missing_shared_round':
        code=replace_once(code,'if (!sr->model_upload_frame_valid || sr->model_upload_frame != frame) {','if (true) {')
    elif mutation=='missing_charge':
        code=replace_once(code,'sr_model_upload_budget_charge(&sr->model_upload_budget, e->vram_bytes,\n                begin, jce_time_ticks_ns());','(void)begin;')
    return code


class ModelUploadBudgetTests(unittest.TestCase):
    def test_actual_poll_default_candidate_budget_and_diagnostics(self):
        RECOVERY.execute(self,probe())

    def test_c99_numeric_budget_zero_clock_rewind_and_saturation(self):
        C_RUN.execute(self,C_CONTROL)

    def test_ordinary_negative_controls(self):
        for mutation in ('old_candidate_ignored','missing_shared_round','missing_charge'):
            with self.subTest(mutation=mutation):
                RECOVERY.execute(self,probe(mutation),True,negative_exit=4,
                    negative_marker='cache recovery failed ')


if __name__ == "__main__":unittest.main()

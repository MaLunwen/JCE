// Desktop control for the real editor audio/roll translation units and ImGui.
// Only the audio transport and score ports are substituted. No audio device is opened.
#include "jce_fv_common.h"
#include <jce/api_audio.h>
#include <algorithm>
#include <jce/api_core.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>

static void require(bool passed, const char *condition, int line)
{
    if (passed) return;
    std::fprintf(stderr, "line %d: %s\n", line, condition);
    std::exit(1);
}

#define REQUIRE(condition) require((condition), #condition, __LINE__)

struct JceAudioFile { double time = 0.0; bool midi = true; };
struct JceAudio {};
static JceAudio engine;
static JceAudioFile source;
static int plays, pauses, resumes, stops, seeks, closes, queries;
static bool paused, forced_dense, missing_index, empty_score;
static double from_sec, to_sec;
static ImVec2 loop_pos, roll_min, roll_max;
static float strike;
static bool dense_notice, empty_notice, unavailable_notice;
static FvTab tab{};
static const JceMidiRollNote notes[] = {
    {1000, 2000, 60, 96, 0, 1, 0}, {1250, 2500, 64, 96, 1, 2, 40},
    {1400, 2300, 61, 96, 2, 3, 0}, {3000, 3600, 67, 90, 9, 3, 0}
};

extern "C" {
JceAudio *jce_audio_create() { return &engine; }
void jce_audio_destroy(JceAudio *) {}
void jce_audio_stop(JceAudio *, JceVoice) { ++stops; paused = true; }
void jce_audio_pause(JceAudio *, JceVoice) { ++pauses; paused = true; }
void jce_audio_resume(JceAudio *, JceVoice) { ++resumes; paused = false; }
JceVoice jce_audio_play_stream(JceAudio *, JceAudioStreamPullFn, void *, uint16_t, uint32_t, float, float)
{ ++plays; paused = false; return 1; }
JceAudioFile *jce_audio_file_open(const char *) { return &source; }
void jce_audio_file_close(JceAudioFile *) { ++closes; }
bool jce_audio_file_format(const JceAudioFile *, uint32_t *ch,uint32_t *hz,double *dur)
{ *ch = 2; *hz = 1000; *dur = 9.0; return true; }
void jce_audio_file_seek(JceAudioFile *, double t) { ++seeks; source.time = t; }
double jce_audio_file_time(const JceAudioFile *) { return source.time; }
bool jce_audio_file_eof(const JceAudioFile *) { return source.time >= 9.0; }
uint32_t jce_audio_file_pull(JceAudioFile *,int16_t *, uint32_t) { return 0; }
bool jce_audio_file_waveform(JceAudioFile *,uint8_t *p,size_t n,float *progress)
{ memset(p, 32, n); *progress = 1.0f; return true; }
JceMidiRollStatus jce_audio_file_midi_roll(JceAudioFile *,JceMidiRollInfo *info)
{ *info = {empty_score ? 0u : 4u,1000,4,0x207,48,83}; return !source.midi ? JCE_MIDI_ROLL_NOT_MIDI :
    (missing_index ? JCE_MIDI_ROLL_UNAVAILABLE : JCE_MIDI_ROLL_READY); }
size_t jce_audio_file_midi_notes(JceAudioFile *,double first,double last,JceMidiRollNote *out,size_t cap,bool *truncated)
{
    if (last - first > 0.01) { ++queries; from_sec=first; to_sec=last; }
    if (truncated) *truncated=forced_dense;
    size_t n=0;
    for (auto note : notes) if (note.end_frame > first*1000 && note.start_frame < last*1000 && n<cap) out[n++]=note;
    return n;
}
uint64_t jce_time_ticks_ms() { return 0; }
void jce_log_write(JceLogLevel,const char *,const char *,int,const char *,...) {}
const char *jce_editor_i18n(const char *key) {
    if (!strcmp(key,"animationEditor.field.loop")) { loop_pos=ImGui::GetCursorScreenPos(); return "Loop"; }
    if (!strcmp(key,"viewer.midi.dense")) dense_notice=true;
    if (!strcmp(key,"viewer.midi.empty")) empty_notice=true;
    if (!strcmp(key,"viewer.midi.unavailable")) unavailable_notice=true;
    return key;
}
}

static void frame()
{
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0,0});
    ImGui::SetNextWindowSize({760,480});
    ImGui::SetNextWindowFocus();
    ImGui::Begin("File Viewer", nullptr, ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoScrollbar);
    fv_render_audio(&tab);
    roll_min = ImGui::GetItemRectMin();
    roll_max = ImGui::GetItemRectMax();
    strike = roll_max.y - 2.05f * ImGui::GetFontSize();
    ImGui::End();
    ImGui::Render();
}

static std::vector<ImU32> key_fills()
{
    // White-key bases terminate exactly at the bottom of the roll. Gather their actual
    // ImGui vertex colors, excluding the window border, text and rect antialias fringes.
    std::vector<ImU32> colors;
    ImDrawData *data=ImGui::GetDrawData();
    for (auto *list : data->CmdLists)
        for (auto &v : list->VtxBuffer)
            if (fabs(v.pos.y-roll_max.y)<0.02 && v.pos.x>=roll_min.x && v.pos.x<roll_max.x-1) {
                unsigned r = (v.col >> IM_COL32_R_SHIFT)&255;
                unsigned g = (v.col >> IM_COL32_G_SHIFT)&255;
                unsigned b = (v.col >> IM_COL32_B_SHIFT)&255;
                if (std::max(r,std::max(g,b))-std::min(r,std::min(g,b)) > 70 &&
                    std::find(colors.begin(),colors.end(),v.col)==colors.end()) colors.push_back(v.col);
            }
    return colors;
}

static bool distinct_chord_lanes()
{
    std::vector<std::pair<float, float>> lanes;
    const float sample_y = strike - 4;
    for (auto *dl : ImGui::GetDrawData()->CmdLists) {
        const auto &vertices = dl->VtxBuffer;
        for (int i = 0; i + 3 < vertices.Size; ++i) {
            const ImDrawVert &a = vertices[i], &b = vertices[i+1], &c = vertices[i+2], &d = vertices[i+3];
            if (a.col != b.col || a.col != c.col || a.col != d.col || a.pos.y != b.pos.y ||
                c.pos.y != d.pos.y || a.pos.x != d.pos.x || b.pos.x != c.pos.x ||
                a.pos.y >= sample_y || c.pos.y <= sample_y || a.pos.x >= b.pos.x) continue;
            unsigned r = (a.col >> IM_COL32_R_SHIFT)&255, g = (a.col >> IM_COL32_G_SHIFT)&255;
            unsigned blue = (a.col >> IM_COL32_B_SHIFT)&255;
            if (std::max({r,g,blue}) - std::min({r,g,blue}) > 70)
                lanes.emplace_back(a.pos.x, b.pos.x);
        }
    }
    std::sort(lanes.begin(),lanes.end());
    return lanes.size()==3 && lanes[0].second < lanes[1].first && lanes[1].second < lanes[2].first;
}

static void move(float x, float y) { ImGui::GetIO().AddMousePosEvent(x,y); }
static void mouse(bool down) { ImGui::GetIO().AddMouseButtonEvent(0,down); frame(); }
static void key(ImGuiKey k,bool down) { ImGui::GetIO().AddKeyEvent(k,down); frame(); }
static bool close_enough(double a,double b) { return fabs(a-b)<0.0001; }

int main()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto &io=ImGui::GetIO();
    io.DisplaySize={800,500};
    io.DeltaTime=1.0f/60.0f;
    io.IniFilename=nullptr;
    unsigned char *font=nullptr; int width=0,height=0;
    io.Fonts->GetTexDataAsRGBA32(&font,&width,&height);
    strcpy(tab.path,"fixture.mid");
    strcpy(tab.display_name,"fixture.mid");
    frame(); frame();
    REQUIRE(plays==0 && queries==2 && close_enough(from_sec,0) && close_enough(to_sec,5));
    REQUIRE(key_fills().empty());
    fv_audio_request_play(tab.path);
    source.time=1.5;
    frame();
    auto colors=key_fills();
    REQUIRE(plays==1 && close_enough(from_sec,1.5) && colors.size()==2 && colors[0]!=colors[1]);
    REQUIRE(distinct_chord_lanes());
    key(ImGuiKey_Space,true); key(ImGuiKey_Space,false);
    REQUIRE(paused);
    for(int i=0;i<8;++i) frame();
    REQUIRE(close_enough(from_sec,1.5) && key_fills()==colors);
    key(ImGuiKey_Space,true); key(ImGuiKey_Space,false);
    REQUIRE(!paused && resumes==1);
    float x=(roll_min.x+roll_max.x)/2, y=(roll_min.y+roll_max.y)/2;
    move(x,y); frame();
    io.AddMouseWheelEvent(0,1); frame();
    REQUIRE(close_enough(to_sec-from_sec,4.0));
    const int old_seeks=seeks;
    mouse(true);
    REQUIRE(paused && seeks==old_seeks);
    move(x,y-60); frame();
    const double candidate=from_sec;
    REQUIRE(candidate>1.5 && seeks==old_seeks);
    mouse(false); frame();
    REQUIRE(!paused && seeks==old_seeks+1 && close_enough(source.time,candidate));
    move(loop_pos.x+5,loop_pos.y+5); frame(); mouse(true); mouse(false);
    source.time=9; frame(); frame();
    REQUIRE(!paused && close_enough(source.time,0) && close_enough(from_sec,0));
    forced_dense=true; frame();
    REQUIRE(dense_notice);
    forced_dense=false;
    fv_audio_update_focus(nullptr,false);
    REQUIRE(closes==1 && paused);
    source.midi=false; const int old_queries=queries;
    frame(); REQUIRE(queries==old_queries);
    fv_audio_close_tab(&tab);
    source.midi=true; missing_index=true; frame();
    REQUIRE(unavailable_notice && queries==old_queries);
    fv_audio_close_tab(&tab);
    missing_index=false; empty_score=true; frame();
    REQUIRE(empty_notice && queries==old_queries);
    fv_audio_close_tab(&tab);
    ImGui::DestroyContext();
    printf("PASS real ImGui/production viewer: silent open; two simultaneously held track colors; PCM cursor; paused freezes; space resumes; wheel zoom; drag commits one seek and resumes; loop rewinds; bounded dense notice; tab release; waveform-only, unavailable and empty states.\n");
}

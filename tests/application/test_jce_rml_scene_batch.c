/* Complete production-header CPU controls. The tag registry and tag-find
 * owner are extracted unchanged; ECS iteration, UI, input and clocks are
 * counted typed ports. These are operation/semantic checks, not FPS tests. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "rml_scene_legacy_cases.h"

static unsigned failures;
#define CHECK(expression) do { if (!(expression)) { \
    fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#expression); ++failures; \
} } while (0)

static void reset_counts(void)
{
    port_scene_walks=port_entity_visits=port_tag_reads=port_text_reads=0;
}

static void make_bulk(JceRmlSceneOverlay *o,JceScene *s)
{
    char manifest[8192];size_t used=0;
    reset_ports();memset(s,0,sizeof *s);port_element_count=0;
    for (int i=0;i<77;++i) {
        snprintf(port_ids[port_element_count++],64,"element_%d",i);
        if (i<58) {
            const char *kind=i<52?"text":i<57?"visible":"modal";
            used+=(size_t)snprintf(manifest+used,sizeof manifest-used,"%s|element_%d|value_%d\n",kind,i,i);
            snprintf(s->tags[i+1],64,"value_%d",i);
            snprintf(s->text[i+1].text,512,"content_%d",i);
        } else {
            used+=(size_t)snprintf(manifest+used,sizeof manifest-used,"command|element_%d|commands\n",i);
        }
    }
    used+=(size_t)snprintf(manifest+used,sizeof manifest-used,"key|67|commands\n");
    const int keys[]={41,80,79,82,81,40};
    for (int i=0;i<6;++i)
        used+=(size_t)snprintf(manifest+used,sizeof manifest-used,"modal-key|%d|commands\n",keys[i]);
    snprintf(s->tags[59],64,"commands");s->dummy_count=2018-59;
    CHECK(open_overlay(o,manifest));CHECK(o->bind_count==84);
}

static void budget_and_input(void)
{
    JceRmlSceneOverlay o;JceScene s;JceInput input;memset(&input,0,sizeof input);
    make_bulk(&o,&s);reset_counts();
    jce_rml_scene_overlay_sync(&o,&s);
    printf("sync walks=%u visits=%u tag_reads=%u\n",port_scene_walks,port_entity_visits,port_tag_reads);
    CHECK(port_scene_walks==1);CHECK(port_entity_visits==2018);CHECK(port_text_writes==52);
    for (int i=0;i<52;++i) CHECK(!strcmp(port_text[i],s.text[i+1].text));
    const int previous_writes=port_text_writes;
    jce_rml_scene_overlay_sync(&o,&s);CHECK(port_text_writes==previous_writes);
    reset_counts();CHECK(!jce_rml_scene_overlay_wants_input(&o,&s));
    printf("wants_input walks=%u text_reads=%u\n",port_scene_walks,port_text_reads);
    CHECK(port_scene_walks==1);CHECK(port_text_reads==1);
    reset_counts();jce_rml_scene_overlay_prepare_input(&o,&s,&input);
    printf("idle_prepare walks=%u\n",port_scene_walks);CHECK(port_scene_walks==0);
    const int keys[]={41,80,79,82,81,40};
    for (int i=0;i<6;++i) input.keys[keys[i]]=true;
    reset_counts();jce_rml_scene_overlay_prepare_input(&o,&s,&input);
    CHECK(port_scene_walks==1);CHECK(!s.text[59].text[0]);
    for (int i=78;i<84;++i) CHECK(o.binds[i].key_held);
    s.toggle[58].is_on=true;reset_counts();
    jce_rml_scene_overlay_prepare_input(&o,&s,&input);
    CHECK(!s.text[59].text[0]);CHECK(port_scene_walks==0);
    memset(&input,0,sizeof input);jce_rml_scene_overlay_prepare_input(&o,&s,&input);
    for (int i=0;i<6;++i) input.keys[keys[i]]=true;
    reset_counts();jce_rml_scene_overlay_prepare_input(&o,&s,&input);
    printf("six_modal_edges walks=%u\n",port_scene_walks);
    CHECK(port_scene_walks==2);CHECK(!strcmp(s.text[59].text,"key:41"));
    s.text[59].text[0]=0;jce_rml_scene_overlay_prepare_input(&o,&s,&input);
    CHECK(!s.text[59].text[0]);
    jce_rml_scene_overlay_close(&o);
}

static void dynamic_first_match(void)
{
    JceRmlSceneOverlay o;JceScene a,b;memset(&a,0,sizeof a);memset(&b,0,sizeof b);
    reset_ports();CHECK(open_overlay(&o,"text|value|dup\n"));
    snprintf(a.tags[1],64,"dup");snprintf(a.tags[2],64,"dup");
    snprintf(a.text[1].text,512,"first");snprintf(a.text[2].text,512,"second");
    jce_rml_scene_overlay_sync(&o,&a);CHECK(!strcmp(port_text[2],"first"));
    a.missing_text[1]=true;snprintf(a.text[2].text,512,"must not select second");
    int writes=port_text_writes;jce_rml_scene_overlay_sync(&o,&a);CHECK(writes==port_text_writes);
    snprintf(a.tags[1],64,"retagged");jce_rml_scene_overlay_sync(&o,&a);
    CHECK(!strcmp(port_text[2],"must not select second"));
    a.tags[2][0]=0;jce_rml_scene_overlay_sync(&o,&a);
    a.generations[2]=7;snprintf(a.tags[2],64,"dup");snprintf(a.text[2].text,512,"recreated");
    jce_rml_scene_overlay_sync(&o,&a);CHECK(!strcmp(port_text[2],"recreated"));
    snprintf(b.tags[2],64,"dup");snprintf(b.text[2].text,512,"other scene");
    jce_rml_scene_overlay_sync(&o,&b);CHECK(!strcmp(port_text[2],"other scene"));
    jce_rml_scene_overlay_close(&o);CHECK(!o.ui&&!o.scene&&!o.bind_count);
    CHECK(open_overlay(&o,"text|value|later\n"));jce_rml_scene_overlay_sync(&o,&a);
    snprintf(a.tags[3],64,"later");snprintf(a.text[3].text,512,"appeared");
    jce_rml_scene_overlay_sync(&o,&a);CHECK(!strcmp(port_text[2],"appeared"));
    jce_rml_scene_overlay_close(&o);

    reset_ports();memset(&a,0,sizeof a);CHECK(open_overlay(&o,"modal|panel|dup\n"));
    snprintf(a.tags[1],64,"dup");snprintf(a.tags[2],64,"dup");
    a.missing_toggle[1]=true;a.toggle[2].is_on=true;
    CHECK(!jce_rml_scene_overlay_wants_input(&o,&a));
    a.tags[1][0]=0;CHECK(jce_rml_scene_overlay_wants_input(&o,&a));
    jce_rml_scene_overlay_close(&o);
}

static void untagged_and_failure(void)
{
    JceRmlSceneOverlay o;JceScene s;memset(&s,0,sizeof s);reset_ports();
    s.present[1]=true;snprintf(s.text[1].text,512,"untagged first");
    CHECK(open_overlay(&o,"text|value|Untagged\n"));
    jce_rml_scene_overlay_sync(&o,&s);CHECK(!strcmp(port_text[2],"untagged first"));
    jce_rml_scene_overlay_close(&o);reset_ports();
    /* Exercise the actual process tag registry refusing a new name. */
    for (int i=1;i<JCE_TAG_REGISTRY_MAX;++i) {
        s_tags[i].in_use=true;snprintf(s_tags[i].name,JCE_TAG_NAME_MAX,"occupied_%d",i);
    }
    CHECK(open_overlay(&o,"text|value|cannot_intern\n"));reset_counts();
    jce_rml_scene_overlay_sync(&o,&s);CHECK(port_text_writes==0);CHECK(port_text_reads==0);
    jce_rml_scene_overlay_close(&o);s_tags_initialized=0;
}

static void legacy_optional_targets(void)
{
    JceRmlSceneOverlay o;JceScene s;JceInput input;
    reset_ports();memset(&s,0,sizeof s);memset(&input,0,sizeof input);
    snprintf(s.tags[3],64,"value");snprintf(s.tags[4],64,"commands");
    CHECK(open_overlay(&o,"text|value|value\nkey|12|commands\nkey|16|commands\n"));
    /* Declarative I/M mailboxes must not activate missing legacy pages. */
    const int keys[]={JCE_KEY_F1,JCE_KEY_M,JCE_KEY_I};
    const char *commands[]={"","key:16","key:12"};
    for (int i=0;i<3;++i) {
        input.keys[keys[i]]=true;
        jce_rml_scene_overlay_prepare_input(&o,&s,&input);
        CHECK(!strcmp(s.text[4].text,commands[i]));
        jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
        CHECK(!o.open_page&&!o.help_visible);
        s.text[4].text[0]=0;memset(&input,0,sizeof input);
        jce_rml_scene_overlay_prepare_input(&o,&s,&input);
        CHECK(!jce_rml_scene_overlay_wants_input(&o,&s));
    }
    jce_rml_scene_overlay_close(&o);

    /* The same hotkeys retain legacy help, pages, toggles and dismissal. */
    reset_ports();memset(&s,0,sizeof s);
    const char *legacy[]={"rml_overlay_panel","rml_help_panel","rml_help_button",
        "rml_help_close","rml_page_journal","rml_page_map","rml_page_pack"};
    for (int i=0;i<7;++i) snprintf(port_ids[port_element_count++],64,"%s",legacy[i]);
    CHECK(open_overlay(&o,"text|value|value\n"));
    input.keys[JCE_KEY_F1]=true;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
    CHECK(o.help_visible&&jce_rml_scene_overlay_wants_input(&o,&s));
    memset(&input,0,sizeof input);input.keys[JCE_KEY_ESCAPE]=true;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
    CHECK(!o.help_visible&&!jce_rml_scene_overlay_wants_input(&o,&s));
    memset(&input,0,sizeof input);input.keys[JCE_KEY_M]=true;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
    CHECK(o.open_page==2&&!strcmp(port_display[o.pages[1].idx],"block"));
    CHECK(jce_rml_scene_overlay_wants_input(&o,&s));
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
    CHECK(!o.open_page&&!jce_rml_scene_overlay_wants_input(&o,&s));
    memset(&input,0,sizeof input);input.keys[JCE_KEY_I]=true;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
    CHECK(o.open_page==3&&!strcmp(port_display[o.pages[2].idx],"block"));
    memset(&input,0,sizeof input);input.keys[JCE_KEY_ESCAPE]=true;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,&input);
    CHECK(!o.open_page&&!jce_rml_scene_overlay_wants_input(&o,&s));
    jce_rml_scene_overlay_close(&o);
}

static void profiling(void)
{
    JceRmlSceneOverlay o;JceScene s;setup(&o,&s);
    port_profile_enabled=0;port_phase_count=0;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,NULL);
    CHECK(port_phase_count==0);port_profile_enabled=1;
    jce_rml_scene_overlay_frame(&o,&s,250,1280,720,.016f,false,0,0,false,NULL);
    CHECK(port_phase_count==2);CHECK(!strcmp(port_phases[0],"rml_sync"));
    CHECK(!strcmp(port_phases[1],"rml_render"));port_profile_enabled=0;
    jce_rml_scene_overlay_close(&o);
}

static void explicit_content_source(void)
{
    JceRmlSceneOverlay o;JceFileSystem fs={0};JcePakArchive shader_pak={0};
    const char *markup="<rml><head><link href=\"styles/hud.rcss\"/></head><body><img src=\"map.png\"/></body></rml>";
    const char *bindings="text|value|value\n";
    reset_ports();memset(&o,0,sizeof o);
    port_create_count=port_create_fs_count=port_destroy_count=0;port_fail_document=false;
    port_doc_url[0]=port_doc_markup[0]=0;
    CHECK(jce_rml_scene_overlay_open(&o,&renderer,&shader_pak,markup,strlen(markup),
        bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==1&&port_create_fs_count==0);
    CHECK(port_content_fs==NULL&&port_shader_pak==&shader_pak);
    CHECK(!strcmp(port_doc_name,"scene-hud")&&!strcmp(port_doc_url,"ui/hud.rml"));
    CHECK(!strcmp(port_doc_markup,markup));
    jce_rml_scene_overlay_close(&o);CHECK(port_destroy_count==1);
    CHECK(jce_rml_scene_overlay_open_with_fs(&o,&renderer,&shader_pak,&fs,JCE_UI_CONTENT_PAK_ONLY,
        markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_fs_count==1&&port_content_fs==&fs&&port_content_policy==JCE_UI_CONTENT_PAK_ONLY);
    CHECK(port_shader_pak==&shader_pak&&!strcmp(port_doc_url,"ui/hud.rml"));
    CHECK(!strcmp(port_doc_markup,markup));
    jce_rml_scene_overlay_close(&o);CHECK(port_destroy_count==2);
    CHECK(!jce_rml_scene_overlay_open_with_fs(&o,&renderer,&shader_pak,NULL,JCE_UI_CONTENT_PAK_ONLY,
        markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==2&&!o.ui);
    CHECK(!jce_rml_scene_overlay_open_with_fs(&o,&renderer,&shader_pak,&fs,2u,
        markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==2&&!o.ui);
    CHECK(!jce_rml_scene_overlay_open_with_fs(&o,&renderer,&shader_pak,&fs,JCE_UI_CONTENT_PAK_ONLY,
        markup,strlen(markup),"bad-binding",11,1280,720));
    CHECK(port_create_count==2&&!o.ui);
    port_fail_document=true;
    CHECK(!jce_rml_scene_overlay_open_with_fs(&o,&renderer,&shader_pak,&fs,JCE_UI_CONTENT_PAK_ONLY,
        markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==3&&port_destroy_count==3&&!o.ui);
    port_fail_document=false;
}

static void explicit_host_content_source(void)
{
    JceRmlSceneOverlay o;JcePakArchive shader_pak={0};
    const char *markup="<rml><body><span id=\"value\"/></body></rml>";
    const char *bindings="text|value|value\n";
    reset_ports();memset(&o,0,sizeof o);
    port_create_count=port_create_host_count=port_destroy_count=0;
    port_fail_document=false;port_fail_host_create=false;
    port_content_host_root[0]=0;
    CHECK(jce_rml_scene_overlay_open_with_host_root(&o,&renderer,&shader_pak,
        "/admitted/assets",markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_host_count==1&&port_create_count==1);
    CHECK(!strcmp(port_content_host_root,"/admitted/assets"));
    CHECK(port_content_fs==NULL&&port_shader_pak==&shader_pak);
    CHECK(!strcmp(port_doc_url,"ui/hud.rml"));
    CHECK(!strcmp(port_doc_markup,markup));
    jce_rml_scene_overlay_close(&o);CHECK(port_destroy_count==1);
    CHECK(!jce_rml_scene_overlay_open_with_host_root(&o,&renderer,&shader_pak,
        NULL,markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(!jce_rml_scene_overlay_open_with_host_root(&o,&renderer,&shader_pak,
        "",markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==1&&port_create_host_count==1&&!o.ui);
    port_fail_host_create=true;
    CHECK(!jce_rml_scene_overlay_open_with_host_root(&o,&renderer,&shader_pak,
        "/refused",markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==1&&port_create_host_count==2&&!o.ui);
    port_fail_host_create=false;port_fail_document=true;
    CHECK(!jce_rml_scene_overlay_open_with_host_root(&o,&renderer,&shader_pak,
        "/admitted/assets",markup,strlen(markup),bindings,strlen(bindings),1280,720));
    CHECK(port_create_count==2&&port_create_host_count==3&&port_destroy_count==2&&!o.ui);
    port_fail_document=false;
}

int main(int argc,char **argv)
{
    if (argc>1&&!strcmp(argv[1],"--budget-only")) { budget_and_input();return failures?1:0; }
    if (argc>1&&!strcmp(argv[1],"--source-only")) { explicit_content_source();return failures?1:0; }
    if (argc>1&&!strcmp(argv[1],"--host-source-only")) { explicit_host_content_source();return failures?1:0; }
    CHECK(legacy_semantics()==0);budget_and_input();dynamic_first_match();
    untagged_and_failure();legacy_optional_targets();profiling();explicit_content_source();explicit_host_content_source();
    if (failures) { fprintf(stderr,"RML_BATCH_CPU_FAIL failures=%u\n",failures);return 1; }
    puts("RML_BATCH_CPU_OK: complete C header; counted dependency ports; no native UI/FPS claim");
    return 0;
}

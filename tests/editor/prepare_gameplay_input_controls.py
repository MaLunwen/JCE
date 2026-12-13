"""Strict extracts of actual Editor input owners for existing focused fixtures."""
import argparse,json,pathlib
def span(text,start,end):
    if text.count(start)!=1 or text.count(end)!=1:raise ValueError('unique owner boundary required: '+start)
    first,last=text.index(start),text.index(end)
    if last<=first:raise ValueError('owner boundaries reversed')
    return text[first:last]
def once(text,before,after):
    if text.count(before)!=1:raise ValueError('unique mutation wire required: '+before)
    return text.replace(before,after)
def write(path,text):
    path.parent.mkdir(parents=True,exist_ok=True)
    if not path.exists() or path.read_text(encoding='utf-8')!=text:path.write_text(text,encoding='utf-8',newline='\n')
def main():
    parser=argparse.ArgumentParser();parser.add_argument('--root',type=pathlib.Path,required=True);parser.add_argument('--out',type=pathlib.Path,required=True);args=parser.parse_args()
    root,out=args.root,args.out
    read=lambda name:(root/name).read_text(encoding='utf-8')
    play=read('editor/src/core/jce_editor_play.cpp');main=read('editor/src/jce_editor_main.cpp');panel=read('editor/src/panels/jce_panel_game_view.cpp')
    manager=read('editor/src/panels/jce_panel_input_manager.cpp');editor=read('editor/src/core/jce_editor.cpp')
    header=read('editor/src/core/jce_editor_gameplay_input.h')
    begin=main.index('    jce_editor_play_input_begin_frame();');zero=main.index('    if (real_dt == 0.0f) return;')
    prepare=main.index('        jce_editor_play_prepare_frame_input();');commit=main.index('        (void)jce_editor_game_input_bridge_commit(')
    if not begin<zero<prepare<commit:raise ValueError('actual begin/precommit input order is broken')
    if 'getenv("JCE_INPUT_REPLAY")' in panel:raise ValueError('replay admission still uses cached environment request')
    step=span(play,'void jce_state_play_mode_tick(float dt)','/* ── External hooks (game view / scene render)')
    step=step[step.index('        const bool document_blocked ='):step.index('        if (jce_runtime_quit_requested')]
    paused=span(play,'void jce_state_step(float dt)','void jce_state_play_mode_tick(float dt)')
    paused=paused[paused.index('        const float step_dt ='):paused.index('        jce_editor_play_module_tick')]
    if not paused.index('jce_editor_play_prepare_frame_input')<paused.index('jce_editor_game_render_prepare_document_input')<paused.index('jce_runtime_step'):raise ValueError('paused Step input order')
    for body in (step,paused):
        if not body.index('jce_editor_game_render_prepare_document_input')<body.index('jce_runtime_set_actions')<body.index('jce_runtime_step')<body.rindex('consume_edges'):raise ValueError('postcommit document/actions fence missing')
    stop=span(play,'bool jce_editor_play_advance_stop(uint32_t timeout_ms)','void jce_state_stop(void)')
    if not stop.index('jce_editor_game_view_release_play_input')<stop.index('jce_editor_play_prepare_frame_input')<stop.index('jce_runtime_destroy'):raise ValueError('Stop borrow retirement order')
    write(out/'bind_types.inc.h',span(manager,'struct EditBinding {','/* Mirror of an engine SchemeEntry'))
    write(out/'scancode.inc.h',span(editor,'static ImGuiKey jce_key_to_imgui_key(JceKey sc)','/* ── Clipboard (JCE <-> ImGui)'))
    binding=span(manager,'static int input_action_scancodes(', '/* Synthesize the authored action map')
    owner=span(play,'static bool play_replay_input_admitted(void)','void jce_state_step(float dt)')
    variants=['current','old_gameplay_mask','missing_modal_fence','old_gameplay_numeric','missing_binding_lookup','old_gameplay_origin','duplicate_edges']
    for variant in variants:
        h,b,o=header,binding,owner
        if variant=='old_gameplay_mask':h=once(h,'document_blocked || (free_pointer && !replay_admitted)','document_blocked || free_pointer')
        if variant=='missing_modal_fence':h=once(h,'document_blocked || (free_pointer && !replay_admitted)','free_pointer && !replay_admitted')
        if variant=='old_gameplay_numeric':o=once(o,'auto keys = jce_editor_gameplay_keys(input,true);','auto keys = jce_editor_gameplay_keys(input,false);')
        if variant=='missing_binding_lookup':b=once(b,'if (a.name != name) continue;','if (true) continue; /* old query loses owned rebind */')
        if variant=='old_gameplay_origin':o=once(o,'jce_input_snapshot_was_replayed(jce_editor_engine_input()),','true, /* old requested replay admitted live state */')
        if variant=='duplicate_edges':h=once(h,'if (edges_consumed) {','if (false) {')
        write(out/(variant+'_header.h'),h);write(out/(variant+'_bindings.inc.h'),b);write(out/(variant+'_prepare.inc.h'),o)
    write(out/'step.inc.h',step);write(out/'paused.inc.h',paused)
    write(out/'wires.json',json.dumps({'status':'actual source wiring validated','main_begin_before_zero_dt':True,'precommit_before_pointer':True,'both_modal_action_fences':True,'stop_borrow_retired_before_destroy':True,'variants':variants},indent=2)+'\n')
if __name__=='__main__':main()

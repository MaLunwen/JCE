"""Source wiring checks only; no VM, SDK, Editor, GPU or persistence proof."""
import argparse
from pathlib import Path
import unittest

parser = argparse.ArgumentParser()
parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[3])
options, remaining = parser.parse_known_args()
ROOT = options.root.resolve()

def body(text, marker):
    if marker not in text: raise AssertionError('missing owner function: ' + marker)
    start = text.index(marker)
    begin = text.index('{', start)
    depth, quote, escape, line_comment, block_comment = 0, None, False, False, False
    index = begin
    while index < len(text):
        char = text[index]
        following = text[index:index + 2]
        if line_comment:
            if char == '\n': line_comment = False
        elif block_comment:
            if following == '*/': block_comment = False; index += 1
        elif quote:
            if escape: escape = False
            elif char == '\\': escape = True
            elif char == quote: quote = None
        elif following == '//': line_comment = True; index += 1
        elif following == '/*': block_comment = True; index += 1
        elif char in ('"', "'"): quote = char
        elif char == '{': depth += 1
        elif char == '}':
            depth -= 1
            if depth == 0: return text[begin:index + 1]
        index += 1
    raise AssertionError('unterminated owner function: ' + marker)

class HostSourceControls(unittest.TestCase):
    def read(self, path):
        source = ROOT / path
        self.assertTrue(source.is_file(), str(source) + ' is missing')
        return source.read_text(encoding='utf-8')

    def test_stock_actual_capability_same_identity_and_independent_stats(self):
        text = self.read('engine/include/jce/application/jce_default_store_host.inc.h')
        create = body(text, 'static void default_create_runtime(')
        self.assertIn('identity_status == JCE_PROJECT_IDENTITY_VALID && jce_engine_has_app_prepare_exit()', create)
        self.assertLess(create.index('project_identity_load_pak'), create.index('jce_host_store_open_owned'))
        self.assertLess(create.index('jce_host_store_open_owned'), create.index('jce_runtime_create_with_store'))
        self.assertIn('stats_configured ? s_runtime_host.stats : NULL', create)
        self.assertIn('s_default_host.store_ready ? s_default_host.store : NULL', create)
        self.assertNotIn('jce_host_store_release', create)

    def test_stock_retirement_keeps_store_through_final_script_callbacks(self):
        text = self.read('engine/include/jce/application/jce_default_store_host.inc.h')
        retire = body(text, 'static bool app_prepare_exit(')
        self.assertLess(retire.index('jce_world_streamer_destroy'), retire.index('jce_runtime_destroy'))
        self.assertLess(retire.index('jce_runtime_destroy'), retire.index('default_store_close'))
        self.assertIn('if (s_default_host.preparing_exit) return false', retire)
        self.assertIn('JCE_HOST_STORE_DRAIN', body(text, 'static bool default_store_close('))
        self.assertNotIn('JCE_HOST_STORE_ABORT', text)

    def test_editor_admission_uses_one_content_identity_and_independent_stats(self):
        text = self.read('editor/src/core/jce_editor_play.cpp')
        begin = body(text, 'static void play_begin_ready(')
        self.assertIn('s_play_host.stop_pending || s_play_host.store', begin)
        self.assertLess(begin.index('play_read_identity('), begin.index('jce_host_store_open_owned'))
        self.assertLess(begin.index('jce_host_store_open_owned'), begin.index('jce_runtime_create_with_store'))
        self.assertIn('configured && capable ? s_play_host.runtime_stats.stats : NULL', begin)
        self.assertIn('s_play_host.store_ready ? s_play_host.store : nullptr', begin)
        self.assertIn('if (s_play_host.stop_pending) return false', begin)

    def test_editor_stop_order_retains_snapshot_until_store_retires(self):
        text = self.read('editor/src/core/jce_editor_play.cpp')
        stop = body(text, 'bool jce_editor_play_advance_stop(')
        ordered = ['s_play_host.stop_detached = true', 'jce_editor_play_module_end',
            'play_streaming_end', 'jce_runtime_destroy', 'play_close_store',
            'jce_editor_play_restore', 's.play_state = JCE_PLAY_STOPPED']
        positions = [stop.index(wire) for wire in ordered]
        self.assertEqual(positions, sorted(positions))
        self.assertIn('s_play_host.constructing || s_play_host.stop_advancing', stop)
        self.assertIn('return false;', stop[stop.index('if (!play_close_store'):stop.index('bool restored')])
        self.assertNotIn('jce_host_store_release', text)
        self.assertNotIn('jce_host_store_cancel', text)

    def test_editor_pending_band_advances_without_a_second_stop_click(self):
        text = self.read('editor/src/jce_editor_main.cpp')
        update = body(text, 'static void editor_app_update(')
        self.assertIn('if (jce_editor_play_cleanup_pending()) (void)jce_editor_play_advance_stop(0)', update)
        self.assertLess(update.index('jce_editor_play_advance_stop(0)'), update.index('real_dt == 0.0f'))
        prepare = body(text, 'static bool editor_app_prepare_exit(')
        self.assertIn('return jce_editor_play_prepare_exit(25)', prepare)
        play = self.read('editor/src/core/jce_editor_play.cpp')
        self.assertIn('store_status_reported || s_play_host.store_status != status', play)

    def test_descriptor_closure_includes_new_reset_eject_stock_and_editor(self):
        for path, wire in [
            ('engine/templates/empty/src/main.c', 'd.prepare_exit  = app_prepare_exit;'),
            ('engine/src/application/jce_project.c', 'd.prepare_exit  = app_prepare_exit;'),
            ('tools/runtime/main.c', 'desc.prepare_exit = app_prepare_exit;'),
            ('editor/src/jce_editor_main.cpp', 'desc.prepare_exit = editor_app_prepare_exit;')]:
            with self.subTest(path=path): self.assertTrue(wire in self.read(path), path + ': prepare_exit assignment missing')

    def test_new_play_scene_swap_and_terminal_discard_keep_pending_owners(self):
        text = self.read('editor/src/core/jce_editor_play.cpp')
        request = body(text, 'void jce_state_play(')
        self.assertIn('s_play_host.stop_pending || s_play_host.store', request)
        module = body(text, 'void jce_editor_play_set_module(')
        self.assertIn('s_play_host.stop_pending || s_play_host.constructing || s_play_host.stop_advancing', module)
        swap = body(text, 'bool stop_play_before_scene_swap(')
        self.assertIn('!s_play_host.stop_pending && !s_play_host.store', swap)
        terminal = body(text, 'void jce_editor_play_finish_shutdown(')
        self.assertLess(terminal.index('jce_editor_play_prepare_exit'), terminal.index('s_play_snapshot_valid = false'))

    def test_main_include_keeps_hard_file_cap_and_one_stock_owner(self):
        main = self.read('engine/include/jce/application/jce_default_main.inc.h')
        self.assertLessEqual(len(main.splitlines()), 3000)
        self.assertEqual(main.count('#include <jce/application/jce_default_store_host.inc.h>'), 1)
        self.assertEqual(main.count('default_create_runtime(&rd, svc, &create_options)'), 1)

if __name__ == '__main__':
    unittest.main(argv=[__file__] + remaining)

"""CPU ownership controls against actual host-tool links and the matrix.

These invoke the existing dependency gate, not a compiler, packer or GPU.
"""
import copy
import io
import json
from contextlib import redirect_stdout
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.audit import check_dependency_boundaries as gate


class HostPakDependencyOwnership(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rules = gate.build_rules(gate.load_ownership())

    def test_dependency_matrix_builtin_yaml_parser_matches_real_ownership(self):
        # Offline runs must not require PyYAML to understand block and
        # wrapped-flow lists in the checked-in ownership matrix.
        source = (ROOT / 'contracts/dependency-ownership.yml').read_text(encoding='utf-8')
        fallback = gate.build_rules(gate._mini_yaml_load(source))
        for capability in ('ecs', 'json', 'image-decode-ldr', 'sdl-portability-substrate'):
            self.assertEqual(fallback[capability], self.rules[capability], capability)
        self.assertEqual(gate.check_links(fallback), [])

    def test_actual_host_links_and_existing_header_owners_pass(self):
        self.assertEqual(gate.check_links(self.rules), [])
        self.assertIn('jce_pak', self.rules['image-decode-ldr']['link_whitelist'])
        self.assertIn('jce_pak', self.rules['json']['link_whitelist'])
        self.assertEqual(self.rules['image-decode-ldr']['include_whitelist'],
                         ['engine/src/renderer/'])
        self.assertIn('engine/src/resource/jce_bundle_loader.c',
                      self.rules['json']['include_whitelist'])
        self.assertFalse(any(path.startswith('tools/') for path in
                             self.rules['json']['include_whitelist']))

    def test_removing_each_actual_tool_permission_rejects_its_real_direct_link(self):
        for capability, dep in (('image-decode-ldr', 'sdl_image'), ('json', 'cjson')):
            with self.subTest(capability=capability):
                rules = copy.deepcopy(self.rules)
                rules[capability]['link_whitelist'].remove('jce_pak')
                violations = gate.check_links(rules)
                self.assertTrue(any(item['file'] == 'CMake target jce_pak' and
                                    item['dep'] == dep and item['kind'] == 'link'
                                    for item in violations), violations)

    def test_new_tool_or_project_target_does_not_inherit_the_permissions(self):
        source = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
        blocks = [match.group(0) for match in gate._TLL_RE.finditer(source)
                  if match.group(1) == 'jce_pak']
        self.assertEqual(len(blocks), 1)
        with tempfile.TemporaryDirectory(prefix='jce-pak-owner-') as directory:
            root = Path(directory)
            # Mutate the real declaration; do not reproduce the link scanner.
            (root / 'CMakeLists.txt').write_text(
                blocks[0].replace('jce_pak', 'unsanctioned_consumer', 1), encoding='utf-8')
            with patch.object(gate, 'REPO_ROOT', root), \
                    patch.object(gate, 'CMAKE_FILES', ['CMakeLists.txt']):
                violations = gate.check_links(self.rules)
        refused = {item['dep'] for item in violations
                   if item['file'] == 'CMake target unsanctioned_consumer'}
        self.assertTrue({'sdl_image', 'cjson'}.issubset(refused), violations)

    def test_public_tool_facades_do_not_permit_direct_decoder_or_json_headers(self):
        with tempfile.TemporaryDirectory(prefix='jce-pak-header-owner-') as directory:
            root = Path(directory)
            (root / 'tools').mkdir()
            (root / 'tools/bypass.c').write_text(
                '#include <SDL3_image/SDL_image.h>\n#include <cjson/cJSON.h>\n', encoding='utf-8')
            with patch.object(gate, 'REPO_ROOT', root), \
                    patch.object(gate, 'SCAN_ROOTS', ['tools']):
                violations = gate.check_includes(self.rules)
        self.assertEqual({item['dep'] for item in violations}, {'sdl_image', 'cjson'})
        self.assertTrue(all(item['file'] == 'tools/bypass.c' for item in violations))


    def _scan_json_fixture(self, sources, missing_matrix=False):
        # Keep new gate workspaces with the other generated test products.
        directory_root = ROOT / 'build/tests'
        directory_root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='json-parser-owner-',
                                         dir=directory_root) as directory:
            root = Path(directory)
            for relative, source in sources.items():
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(source, encoding='utf-8')
            matrix = root / 'contracts/absent.yml' if missing_matrix else gate.OWNERSHIP_FILE
            output = io.StringIO()
            with patch.object(gate, 'REPO_ROOT', root), \
                    patch.object(gate, 'SCAN_ROOTS', ['engine/src']), \
                    patch.object(gate, 'CMAKE_FILES', []), \
                    patch.object(gate, 'OWNERSHIP_FILE', matrix), \
                    patch.object(sys, 'argv', ['dependency-boundaries', '--json']), \
                    redirect_stdout(output):
                status = gate.main()
            report = json.loads(output.getvalue())
            return status, report.get('violations', []) if isinstance(report, dict) else report

    def test_json_parser_owner_accepts_core_and_existing_node_bridge(self):
        calls = ('cJSON_Parse(text);\ncJSON_ParseWithOpts(text, &end, 0);\n'
                 'cJSON_ParseWithLength(text, size);\n'
                 'cJSON_ParseWithLengthOpts(text, size, &end, 0);\n')
        bridge = ('#include <cjson/cJSON.h>\n'
                  'cJSON *copy = cJSON_Duplicate(node, 1);\n'
                  'cJSON_ReplaceItemInObjectCaseSensitive(root, "value", copy);\n')
        status, violations = self._scan_json_fixture({
            'engine/src/os/core/jce_json.c': calls,
            'engine/src/resource/jce_bundle_loader.c': bridge,
        })
        self.assertEqual(status, 0, violations)
        self.assertEqual(violations, [])

    def test_json_parser_owner_rejects_include_whitelisted_raw_parsing(self):
        bridge = ('#include <cjson/cJSON.h>\n'
                  'cJSON *a = cJSON_Parse(text);\n'
                  'cJSON *b = cJSON_ParseWithOpts(text, &end, 0);\n'
                  'cJSON *c = cJSON_ParseWithLength(text, size);\n'
                  'cJSON *d = cJSON_ParseWithLengthOpts(text, size, &end, 0);\n')
        status, violations = self._scan_json_fixture({
            'engine/src/resource/jce_bundle_loader.c': bridge,
        })
        self.assertEqual(status, 1, violations)
        self.assertEqual(len(violations), 4, violations)
        self.assertTrue(all(item['kind'] == 'json-parse' and
                            item['dep'] == 'cjson' and
                            item['file'] == 'engine/src/resource/jce_bundle_loader.c'
                            for item in violations), violations)
        self.assertEqual([item['line'] for item in violations], [2, 3, 4, 5])

    def test_json_parser_owner_ignores_prose_and_keeps_real_call_line(self):
        lines = [
            '#include <cjson/cJSON.h>',
            '// cJSON_Parse(comment);',
            '/* cJSON_ParseWithOpts(block, &end, 0);',
            '   cJSON_ParseWithLength(block, size); */',
            'const char *ordinary = "cJSON_Parse(quoted)";',
            "const char escaped = '\\\'';",
            'const char *raw = u8R"note(cJSON_Parse(raw);',
            'cJSON_ParseWithLengthOpts(raw, size, &end, 0);)note";',
            'cJSON *actual = cJSON_ParseWithLength /* explanation */ (text, size);',
        ]
        status, violations = self._scan_json_fixture({
            'engine/src/resource/jce_bundle_loader.c': '\n'.join(lines) + '\n',
        })
        self.assertEqual(status, 1, violations)
        self.assertEqual(len(violations), 1, violations)
        self.assertEqual(violations[0]['kind'], 'json-parse')
        self.assertEqual(violations[0]['line'], len(lines))

    def test_json_parser_owner_is_exact_file_not_same_basename(self):
        status, violations = self._scan_json_fixture({
            'engine/src/resource/jce_json.c': 'cJSON_Parse(text);\n',
        })
        self.assertEqual(status, 1, violations)
        self.assertEqual(len(violations), 1, violations)
        self.assertEqual(violations[0]['kind'], 'json-parse')

    def test_json_parser_owner_remains_active_without_optional_matrix(self):
        status, violations = self._scan_json_fixture({
            'engine/src/resource/jce_bundle_loader.c': 'cJSON_Parse(text);\n',
        }, missing_matrix=True)
        self.assertEqual(status, 1, violations)
        self.assertEqual(len(violations), 1, violations)
        self.assertEqual(violations[0]['kind'], 'json-parse')


if __name__ == '__main__':
    unittest.main()

"""Actual driver/cache controls with counted public-tool ports, never crypto proof."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.build import asset_pack_cache as cache
from tools.tests import test_build_driver as driver_fixtures


class AssetPackCacheTests(unittest.TestCase):
    def setUp(self):
        workspace = ROOT / 'build/tests/asset-pack-cache-r1/cases'
        workspace.mkdir(parents=True, exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(dir=workspace)
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.driver = driver_fixtures.BuildDriverTests.driver(self, 'asset_cache_driver')
        self.delivery = self.driver._delivery_module()
        self.project, self.manifest, self.tools = driver_fixtures.BuildDriverTests.dist_fixture(self, self.root)
        (self.project / 'jce_project.json').write_text(json.dumps(self.manifest))
        self.key = self.project / '.jce/pak_key.hex'
        self.key.parent.mkdir()
        self.key.write_text('00' * 32)
        self.sdk = self.root / 'sdk'
        self.sdk.mkdir()
        for name in ('jce-sdk-product.json', 'VERSION.txt', 'delivery-profile.json', 'sdk-build-options.json'):
            (self.sdk / name).write_text('{}')
        target = self.sdk / 'lib/Release/jce-sdk-target.json'
        target.parent.mkdir(parents=True)
        target.write_text('{}')
        self.stock = self.sdk / 'share/jce/engine_ui'
        self.stock.mkdir(parents=True)
        (self.stock / 'font.bin').write_bytes(b'stock')
        self.build = self.project / 'build/release'
        self.gen = self.build / 'jce_generated'
        self.pak = self.gen / 'project_assets.pak'
        self.bom = self.gen / 'project_assets.bom.json'
        self.packs = self.graphs = self.inspections = self.shares = 0
        self.inspection_fault = None
        self.fail_pack = False
        self.mutate_during_inspection = False
        self.messages = []

    def tool(self, command, **kwargs):
        if '--inspect' in command:
            self.inspections += 1
            self.assertIn('--verify', command)
            self.assertEqual(command[command.index('--key-file') + 1], str(self.key))
            report = json.loads(self.bom.read_text())
            report.update(sources_verified=False, sources=[], selected_source=None, selected_sources=[])
            for entry in report['entries']:
                entry['path'] = None
            if self.inspection_fault == 'auth':
                report['header']['auth_verified'] = False
            elif self.inspection_fault == 'entry':
                report['entries'][0]['content_crc'] = 'changed'
            elif self.inspection_fault == 'short':
                report['totals']['verified_count'] -= 1
            elif self.inspection_fault == 'exit':
                raise SystemExit(7)
            Path(command[command.index('--json') + 1]).write_text(json.dumps(report))
            if self.mutate_during_inspection:
                (self.stock / 'font.bin').write_bytes(b'changed during inspector')
                self.mutate_during_inspection = False
            return
        if '--scene' in command:
            self.graphs += 1
            driver_fixtures.BuildDriverTests.dist_tool_port(self, command, **kwargs)
            output = Path(command[command.index('--out') + 1])
            archive = output / 'admission.jbundle'
            scene = Path(command[command.index('--scene') + 1]).read_bytes()
            archive.write_bytes(archive.read_bytes() + hashlib.sha256(scene).digest())
            sidecar = output / 'admission.jbundle.json'
            metadata = json.loads(sidecar.read_text())
            metadata['archive_size'] = archive.stat().st_size
            metadata['content_hash'] = hashlib.sha256(archive.read_bytes()).hexdigest()[:16]
            authored = json.loads((self.project / 'jce_project.json').read_text())
            if 'project_id' in authored:
                metadata['project_id'] = authored['project_id']
            sidecar.write_text(json.dumps(metadata))
            return
        self.packs += 1
        if self.fail_pack:
            self.pak.write_bytes(b'failed pack partial output')
            raise SystemExit(9)
        driver_fixtures.BuildDriverTests.dist_tool_port(self, command, **kwargs)
        for flag in ('--header-file', '--manifest-file'):
            Path(command[command.index(flag) + 1]).write_text(flag)
        report = json.loads(self.bom.read_text())
        report['entries'] = [dict(index=i, path=row['path'], original_size=row['size'],
                                  content_crc=str(i), verified=True)
                             for i, row in enumerate(report['sources'])]
        self.bom.write_text(json.dumps(report))

    def invoke(self, *, web=False, project_key=bytes(32)):
        emit = self.driver._write_pak_key_shares_c

        def share(*args):
            self.shares += 1
            emit(*args)
        with patch.object(self.driver, 'run', side_effect=self.tool), \
                patch.object(self.driver, '_delivery_module', return_value=self.delivery), \
                patch.object(self.driver, '_project_pak_key', return_value=project_key), \
                patch.object(self.driver, '_write_pak_key_shares_c', side_effect=share), \
                patch.object(self.driver, 'log', side_effect=self.messages.append):
            return self.driver._dist_prebuilt_assets(self.project,
                dict(host='windows', arch='x64', eng_arch='x64', emscripten=web), self.build,
                self.manifest, {}, self.sdk, self.tools, variant='release')

    def test_sdk_notice_is_incremental_and_optional_for_legacy_sdk(self):
        notice = self.sdk / 'share/jce/THIRD_PARTY_LICENSES.md'
        staged = self.gen / 'sdk_notices' / cache.SDK_NOTICE
        for web in (False, True):
            with self.subTest(web=web):
                notice.write_bytes(b'first')
                self.invoke(web=web)
                baseline = self.packs
                self.assertEqual(staged.read_bytes(), b'first')
                rows = json.loads(self.bom.read_bytes())['sources']
                self.assertEqual([r['selected'] for r in rows if r['path'] == cache.SDK_NOTICE], [False])
                os.utime(staged, (1000000000, 1000000000))
                self.invoke(web=web)
                self.assertEqual(self.packs, baseline)
                self.assertEqual(staged.stat().st_mtime, 1000000000)
                notice.write_bytes(b'other')
                self.invoke(web=web)
                self.assertEqual(self.packs, baseline + 1)
                self.assertEqual(staged.read_bytes(), b'other')
                notice.unlink()
                self.invoke(web=web)
                self.assertEqual(self.packs, baseline + 2)
                self.assertNotIn(cache.SDK_NOTICE, self.bom.read_text())

    def test_sdk_notice_requires_proof_and_accepts_canonical_pak_address(self):
        notice = self.sdk / 'share/jce/THIRD_PARTY_LICENSES.md'
        notice.write_bytes(b'notice')
        roots = []
        cache.stage_sdk_notices(self.sdk, self.gen, roots, [], dry_run=True)
        self.assertFalse(roots[0].exists())
        self.invoke()
        report = json.loads(self.bom.read_bytes())
        for row in report['sources']:
            row['path'] = row['path'].lower()
        cache.verify_sdk_notice(self.sdk, self.gen, roots, report)
        with self.assertRaisesRegex(ValueError, 'missing or changed'):
            cache.verify_sdk_notice(self.sdk, self.gen, roots, {'sources': []})
        notice.write_bytes(b'change')
        with self.assertRaisesRegex(ValueError, 'missing or changed'):
            cache.verify_sdk_notice(self.sdk, self.gen, roots, report)

    def test_sdk_notice_rejects_collisions_and_extra_staged_files(self):
        notice = self.sdk / 'share/jce/THIRD_PARTY_LICENSES.md'
        notice.write_bytes(b'notice')
        with self.assertRaisesRegex(ValueError, 'selected asset conflicts'):
            cache.stage_sdk_notices(self.sdk, self.gen, [], [cache.SDK_NOTICE.lower()])
        conflict = self.stock / cache.SDK_NOTICE.lower()
        conflict.parent.mkdir()
        conflict.write_bytes(b'collision')
        with self.assertRaises(SystemExit):
            self.invoke()
        conflict.unlink()
        extra = self.gen / 'sdk_notices' / 'leftover.txt'
        extra.parent.mkdir(exist_ok=True)
        extra.write_bytes(b'unexpected')
        with self.assertRaises(SystemExit):
            self.invoke()
        self.assertEqual(extra.read_bytes(), b'unexpected')
        self.assertEqual(self.packs, 0)

    def test_web_cache_tracks_optional_native_sdk_request_stamp(self):
        stamp = self.sdk / 'sdk-build-options.json'
        stamp.unlink()
        self.invoke(web=True)
        self.invoke(web=True)
        self.assertEqual((self.packs, self.inspections), (1, 1))
        stamp.write_text('{"schema": 1}')
        self.invoke(web=True)
        self.assertEqual(self.packs, 2)
        stamp.unlink()
        self.invoke(web=True)
        self.assertEqual(self.packs, 3)

    def test_warm_main_only_change_reuses_after_inspection_and_original_selected_gate(self):
        delivery = self.delivery
        with patch.object(delivery, 'verify_selected_pack', wraps=delivery.verify_selected_pack) as gate:
            self.invoke()
            state = self.gen / 'project_assets.cache.json'
            self.assertTrue(state.is_file())
            before = {p: (cache.digest(p), p.stat().st_mtime_ns) for p in
                      (self.pak, self.bom, self.gen / 'project_assets.obj',
                       self.gen / 'project_assets.receipt.json', self.gen / 'jce_pak_key.c')}
            source = self.project / 'src/main.c'
            source.parent.mkdir()
            source.write_text('ordinary main-only edit')
            self.invoke()
            self.assertEqual((self.graphs, self.packs, self.inspections, self.shares), (2, 1, 1, 1))
            self.assertEqual(gate.call_count, 2)
            self.assertEqual(before, {p: (cache.digest(p), p.stat().st_mtime_ns) for p in before})
            self.assertTrue(any('HIT: authenticated' in message for message in self.messages))

    def test_changed_inputs_and_output_bytes_miss_without_mtime_permission(self):
        self.invoke()
        for path in (self.tools['jce_pak'], self.tools['jce_bundle_pack'],
                     self.sdk / 'jce-sdk-product.json', self.stock / 'font.bin', self.key,
                     self.project / 'resources/scenes/start.scene.json',
                     self.gen / 'project_assets.obj', self.bom):
            with self.subTest(path=path.name):
                prior_packs = self.packs
                times = path.stat()
                path.write_bytes(path.read_bytes() + b' ')
                os.utime(path, ns=(times.st_atime_ns, times.st_mtime_ns))
                self.invoke()
                self.assertEqual(self.packs, prior_packs + 1)
        settings = self.project / '.jce/project-settings.json'
        for action in ('add', 'change', 'remove'):
            prior_packs = self.packs
            if action == 'remove': settings.unlink()
            else: settings.write_text('{"x":' + ('1' if action == 'add' else '2') + '}')
            self.invoke()
            self.assertEqual(self.packs, prior_packs + 1)

    def test_verified_repack_keeps_byte_identical_embed_and_key_source(self):
        self.invoke()
        embed = self.gen / 'project_assets.obj'
        source = self.gen / 'jce_pak_key.c'
        for p in (embed, source):
            os.utime(p, ns=(p.stat().st_atime_ns, 1_700_000_000_000_000_000))
        before = [(p.stat().st_ino, p.stat().st_mtime_ns) for p in (embed, source)]
        (self.sdk / 'jce-sdk-product.json').write_text('{"changed": true}')
        self.invoke()
        self.assertEqual(self.packs, 2)
        self.assertEqual(self.shares, 1)
        self.assertEqual(before, [(p.stat().st_ino, p.stat().st_mtime_ns) for p in (embed, source)])
        self.assertTrue(any('kept original linker input' in message for message in self.messages))

    def test_changed_embed_keeps_new_verified_bytes(self):
        self.invoke(web=True)
        archived = self.pak.read_bytes()
        # Existing cache proof flags the mismatch even if timestamps are unchanged.
        mtime = self.pak.stat().st_mtime_ns
        self.pak.write_bytes(archived + b'x')
        os.utime(self.pak, ns=(self.pak.stat().st_atime_ns, mtime))
        self.invoke(web=True)
        self.assertEqual(self.packs, 2)
        self.assertEqual(self.pak.read_bytes(), archived)
        self.assertFalse(any('kept original linker input' in message for message in self.messages))

    def test_key_rotation_and_noncanonical_source_regenerate_the_shares(self):
        self.invoke()
        source = self.gen / 'jce_pak_key.c'
        stable_key = bytes(32)
        new_key = b'a' * 32
        self.assertTrue(cache.key_source_current(source, stable_key))
        self.key.write_text(new_key.hex())
        self.invoke(project_key=new_key)
        self.assertEqual((self.packs, self.shares), (2, 2))
        self.assertFalse(cache.key_source_current(source, stable_key))
        self.assertTrue(cache.key_source_current(source, new_key))
        source.write_bytes(source.read_bytes() + b'\n/* noncanonical */\n')
        self.invoke(project_key=new_key)
        self.assertEqual((self.packs, self.inspections, self.shares), (2, 1, 3))
        self.assertTrue(cache.key_source_current(source, new_key))

    def test_authentication_refusal_forces_real_pack_instead_of_reuse(self):
        self.invoke()
        self.inspection_fault = 'auth'
        self.invoke()
        self.assertEqual((self.packs, self.inspections), (2, 1))
        self.assertTrue(any('authentication/deep verification incomplete' in message for message in self.messages))

    def test_changed_live_entry_incomplete_verify_and_inspector_exit_rebuild(self):
        self.invoke()
        for fault in ('entry', 'short', 'exit'):
            with self.subTest(fault=fault):
                self.inspection_fault = fault
                previous = self.packs
                self.invoke()
                self.assertEqual(self.packs, previous + 1)

    def test_missing_corrupt_and_duplicate_cache_proof_rebuild(self):
        self.invoke()
        state = self.gen / 'project_assets.cache.json'
        for data in (None, b'bad-json', b'{"schema":1,"schema":1}'):
            if data is None: state.unlink()
            else: state.write_bytes(data)
            previous = self.packs
            self.invoke()
            self.assertEqual(self.packs, previous + 1)

    def test_changed_identity_options_and_complete_stock_file_set_invalidate(self):
        self.invoke()
        self.manifest['project_id'] = '1' * 32
        (self.project / 'jce_project.json').write_text(json.dumps(self.manifest))
        self.invoke()
        self.assertEqual(self.packs, 2)
        extra = self.stock / 'new.bin'
        extra.write_bytes(b'new')
        self.invoke()
        extra.unlink()
        self.invoke()
        self.assertEqual(self.packs, 4)
        original = cache.fingerprint
        def changed(**kwargs):
            kwargs['options'] = dict(kwargs['options'], extra_cook_option='changed')
            return original(**kwargs)
        with patch.object(cache, 'fingerprint', side_effect=changed):
            self.invoke()
        self.assertEqual(self.packs, 5)

    def test_failed_rebuild_restores_preimages_by_rename_and_retains_failure(self):
        self.invoke()
        known = [self.pak, self.bom, self.gen / 'project_assets.obj',
                 self.gen / 'project_assets.receipt.json', self.gen / 'project_assets.cache.json']
        before = {p: cache.digest(p) for p in known}
        (self.stock / 'font.bin').write_bytes(b'miss')
        self.fail_pack = True
        with self.assertRaises(SystemExit):
            self.invoke()
        self.assertEqual(before, {p: cache.digest(p) for p in known})
        failed = list(self.gen.glob('.asset-pack-txn-*/failed/project_assets.pak'))
        self.assertEqual(len(failed), 1)
        self.assertEqual(failed[0].read_bytes(), b'failed pack partial output')

    def test_inputs_changing_during_inspection_never_hit(self):
        self.invoke()
        self.mutate_during_inspection = True
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke()
        self.assertEqual(self.packs, 2)
        self.assertTrue(any('changed during verification' in message for message in self.messages))


if __name__ == '__main__':
    if '--omit-auth-control' in sys.argv:
        sys.argv.remove('--omit-auth-control')
        source = Path(cache.__file__).read_text(encoding='utf-8')
        wire = '        verify_inspection(read_json(inspection), packed, pak)'
        assert source.count(wire) == 1
        exec(compile(source.replace(wire, '        pass  # ordinary omitted auth wire'),
                     '<asset-pack-cache-omitted-auth>', 'exec'), cache.__dict__)
    unittest.main()

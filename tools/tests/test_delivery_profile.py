"""CPU delivery admission and shared static configure controls; no native build."""
import importlib.util
import inspect
import json
import subprocess
import shutil
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

ROOT=Path(__file__).resolve().parents[2]


def load(name,path):
    spec=importlib.util.spec_from_file_location(name,path)
    module=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


policy=load('delivery_policy_test',ROOT/'tools/build/delivery.py')
standalone=load('delivery_recipe_test',ROOT/'tools/build/standalone.py')


def write_single_admission(output, address='main.scene.json', startup='main.scene.json'):
    asset = {'asset_id': '0000000000000001', 'content_id': '0000000000000002',
             'size': 2, 'dependencies': []}
    graph = {'contract': {'name': 'jce.bundle.graph', 'major': 1, 'minor': 0},
             'assets': [{'address': address, **asset}]}
    metadata = {'contract': {'name': 'jce.bundle', 'major': 1, 'minor': 1},
                'id': 'admission', 'scene_path': startup, 'archive_size': 4,
                'assets': [{'path': address, **asset, 'type': 'scene', 'representation': 'json.utf8'}]}
    (output / 'admission.jbundle').write_bytes(b'JPAK')
    (output / 'admission.jbundle.json').write_text(json.dumps(metadata))
    (output / 'bundle_graph.json').write_text(json.dumps(graph))
    return metadata, graph


class DeliveryControls(unittest.TestCase):
    def test_selected_closure_and_declared_required_languages(self):
        self.assertEqual(policy.admit({},['scenes/main.scene.json','scripts/main.lua'],'embedded',['lua']),['lua'])
        for manifest,addresses,available in (({'required_languages':['python']},[],['lua','python']),
                ({},['scripts/main.py'],['lua','python']),
                ({},['scripts/game.jcec'],['lua','c']),
                ({'required_languages':['cpp']},[],['lua','cpp']),
                ({'required_languages':['js']},[],['lua']),
                ({'required_languages':'lua'},[],['lua'])):
            with self.assertRaises(ValueError):policy.admit(manifest,addresses,'embedded',available)
        self.assertEqual(policy.admit({'required_languages':['python']},[], 'authoring',['python']),['python'])
        with self.assertRaises(ValueError):policy.admit({'required_languages':['python']},[],'authoring',['lua'])

    def test_official_script_extensions_and_typed_unknown_fail_closed(self):
        self.assertEqual(policy.admit({},['game.jcejs'],'embedded',['js']),['js'])
        self.assertEqual(policy.admit({},['authoring.js','assembly.dll'],'embedded',[]),[])
        for path in ('game.jcejs','game.class'):
            with self.assertRaises(ValueError):policy.admit({},[path],'embedded',[])
        typed={'path':'opaque.jceasset','type':'script','representation':'js.source'}
        self.assertEqual(policy.admit({},['opaque.jceasset'],'embedded',['js'],[typed]),['js'])
        for asset in ({**typed,'representation':'binary.raw'},
                      {**typed,'path':'game.lua'}):
            with self.assertRaises(ValueError):policy.admit({},[asset['path']],'embedded',['js','lua'],[asset])
        self.assertEqual(policy.admit({},['data.dll'],'embedded',[],[
            {'path':'data.dll','type':'binary','representation':'binary.raw'}]),[])

    def test_project_uses_public_graph_not_unused_authoring_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory); sdk=root/'sdk'; project=root/'project'
            resources=project/'resources'; resources.mkdir(parents=True)
            (resources/'main.scene.json').write_text('{}')
            (resources/'unused.py').write_text('print("authoring only")')
            (sdk/'bin').mkdir(parents=True)
            (sdk/'bin/jce_bundle_pack.exe').touch()
            manifest={'startup_scene':'main.scene.json'}
            driver=SimpleNamespace(HOST='windows',ROOT=root,DRY_RUN=False,
                                   sdk_shipped_script_backends=lambda sdk:[],run=Mock())
            def resolve(command,**kwargs):
                output=Path(command[command.index('--out')+1])
                write_single_admission(output)
            driver.run.side_effect=resolve
            args=SimpleNamespace(delivery_profile='embedded',standalone=False)
            self.assertEqual(policy.admit_project(driver,args,project,manifest,sdk),[])
            self.assertIn('--single-file',driver.run.call_args.args[0])
            command = driver.run.call_args.args[0]
            self.assertEqual(command[command.index('--id') + 1], 'admission')
            stock=sdk/'verified-stock'
            with patch.object(policy, 'shader_stock_root', return_value=stock):
                self.assertEqual(policy.admit_project(driver,args,project,manifest,sdk,target={'host':'windows','emscripten':True}),[])
            command=driver.run.call_args.args[0]
            self.assertEqual(command[command.index('--target')+1], 'web')
            self.assertEqual(command[command.index('--shader-root')+1], str(stock))
            def unsupported(command,**kwargs):
                output=Path(command[command.index('--out')+1])
                metadata, graph = write_single_admission(output)
                script = {'asset_id': '0000000000000003', 'content_id': '0000000000000004',
                          'size': 1, 'dependencies': []}
                metadata['assets'].append({'path': 'selected.py', **script,
                                           'type': 'script', 'representation': 'python.source'})
                graph['assets'].append({'address': 'selected.py', **script})
                (output / 'admission.jbundle.json').write_text(json.dumps(metadata))
                (output / 'bundle_graph.json').write_text(json.dumps(graph))
            driver.run.side_effect=unsupported
            with self.assertRaises(ValueError):policy.admit_project(driver,args,project,manifest,sdk)
            (resources/'main.scene.json').unlink()
            driver.run.reset_mock()
            with self.assertRaises(ValueError):policy.admit_project(driver,args,project,manifest,sdk)
            driver.run.assert_not_called()

    def test_single_admission_actual_shape_and_negative_controls(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            metadata, graph = write_single_admission(output)
            addresses, assets = policy._single_admission_assets(output, 'main.scene.json')
            self.assertEqual(addresses, ['main.scene.json'])
            self.assertEqual(assets[0]['type'], 'scene')
            for mutation in ('contract', 'id', 'startup', 'size', 'duplicate', 'traversal',
                             'missing_type', 'content', 'missing_graph_asset', 'dependency'):
                metadata, graph = write_single_admission(output)
                if mutation == 'contract':
                    metadata['contract']['major'] = 2
                elif mutation == 'id':
                    metadata['id'] = '../other'
                elif mutation == 'startup':
                    metadata['scene_path'] = 'different.scene.json'
                elif mutation == 'size':
                    metadata['archive_size'] = 5
                elif mutation == 'duplicate':
                    metadata['assets'].append(dict(metadata['assets'][0]))
                elif mutation == 'traversal':
                    metadata['assets'][0]['path'] = '../escape.lua'
                elif mutation == 'missing_type':
                    del metadata['assets'][0]['type']
                elif mutation == 'content':
                    metadata['assets'][0]['content_id'] = '0000000000000003'
                elif mutation == 'missing_graph_asset':
                    graph['assets'] = []
                else:
                    dependency = {'address': 'missing.lua', 'asset_id': '0000000000000004'}
                    metadata['assets'][0]['dependencies'] = [dependency]
                    graph['assets'][0]['dependencies'] = [dependency]
                (output / 'admission.jbundle.json').write_text(json.dumps(metadata))
                (output / 'bundle_graph.json').write_text(json.dumps(graph))
                with self.subTest(mutation=mutation), self.assertRaises(ValueError):
                    policy._single_admission_assets(output, 'main.scene.json')
            for missing in ('admission.jbundle', 'admission.jbundle.json', 'bundle_graph.json'):
                write_single_admission(output)
                (output / missing).unlink()
                with self.assertRaises(ValueError):
                    policy._single_admission_assets(output, 'main.scene.json')

    def test_bundle_target_is_platform_explicit_and_stock_requires_catalog(self):
        for target, expected in (({'host':'windows'}, 'windows'), ({'host':'linux'}, 'linux'),
                                 ({'host':'macos'}, 'macos'), ({'host':'android'}, 'android'),
                                 ({'host':'ios'}, 'ios'), ({'host':'windows','emscripten':True}, 'web')):
            self.assertEqual(policy.bundle_platform(target), expected)
        with self.assertRaises(ValueError):
            policy.bundle_platform({'host':'unknown'})
        with tempfile.TemporaryDirectory() as directory:
            sdk=Path(directory)
            self.assertIsNone(policy.shader_stock_root(sdk))
            stock=sdk/'share/jce/shaders'; stock.mkdir(parents=True)
            (stock/'unknown.bin').write_bytes(b'unverified')
            with self.assertRaises((ValueError, FileNotFoundError)):
                policy.shader_stock_root(sdk)

    def test_darwin_alias_has_exact_macos_target(self):
        try:
            actual=policy.bundle_platform({'host':'darwin'})
        except ValueError:
            actual=None
        self.assertEqual(actual,'macos')

    def test_smoke_shared_api_profile_contract_preserves_authoring(self):
        with tempfile.TemporaryDirectory() as directory:
            sdk=Path(directory); stamp=sdk/'delivery-profile.json'
            self.assertTrue(policy.smoke_requires_shared_api(sdk,['c'],True))
            stamp.write_text(json.dumps({'profile':'authoring'}))
            self.assertTrue(policy.smoke_requires_shared_api(sdk,['c'],True))
            stamp.write_text(json.dumps({'profile':'embedded','external_vm_allowed':False}))
            self.assertFalse(policy.smoke_requires_shared_api(sdk,['c','cpp','js'],True))
            with self.assertRaises(ValueError):policy.smoke_requires_shared_api(sdk,['python'],True)
            stamp.write_text(json.dumps({'profile':'embedded','external_vm_allowed':True}))
            with self.assertRaises(ValueError):policy.smoke_requires_shared_api(sdk,['c'],True)

    def test_embedded_sdk_lock_scope_contains_both_nested_smoke_resources(self):
        driver=load('delivery_lock_driver_test',ROOT/'tools/build/jce.py')
        args=SimpleNamespace(arch='x64',variant='dist',standalone=False,
                             delivery_profile='embedded',smoke=True)
        target=driver.resolve_target(args.arch)
        prefix=driver.sdk_install_dir(target,args.variant)
        prefix=prefix.with_name(prefix.name+'-single')
        resources=driver._standalone_sdk_cache_paths({'args':args})
        nested={'t':target,'sdk':prefix,'variant':args.variant}
        for scripting in (False,True):
            self.assertTrue(set(driver._smoke_cache_paths(nested,scripting)) <= set(resources))
        args.smoke=False
        self.assertNotIn(driver._smoke_cache_paths(nested)[0],
                         driver._standalone_sdk_cache_paths({'args':args}))

    def test_wasm_embedded_reuses_web_sdk_route_and_canonical_prefix(self):
        driver=load('delivery_web_driver_test',ROOT/'tools/build/jce.py')
        target={'host':driver.HOST,'arch':'wasm32','key':'wasm','emscripten':True}
        args=SimpleNamespace(arch='wasm',delivery_profile='embedded',standalone=False,
            variant='dist',clean=False,no_debug=True,smoke=False,sdk=None)
        with patch.object(driver,'resolve_target',return_value=target), \
             patch.object(driver,'_sdk_one') as sdk, \
             patch.object(driver,'_sdk_standalone') as native:
            driver.cmd_sdk(args)
        native.assert_not_called()
        call = inspect.signature(driver._sdk_one).bind(*sdk.call_args.args, **sdk.call_args.kwargs)
        self.assertEqual(call.arguments['delivery_profile'], 'embedded')
        self.assertEqual(driver.sdk_install_dir(target,'dist').name,'wasm-dist')

    def test_html_audit_inline_and_external_negative_controls(self):
        with tempfile.TemporaryDirectory() as directory:
            html=Path(directory)/'game.html'
            inline='<html><script>var wasmBinary="data:application/wasm;base64,AGFzbQ=="; var vpath="/game_assets.pak";</script></html>'
            html.write_text(inline)
            self.assertEqual(policy.audit_html(html)['offline_browser_relocation'],'NOT VERIFIED')
            for bad in (inline+'<script src="game.js"></script>',
                        inline+'<img src="texture.png">',
                        '<script>var wasmBinaryFile="game.wasm";</script>',
                        '<html><script>console.log(1)</script></html>'):
                html.write_text(bad)
                with self.assertRaises(ValueError):policy.audit_html(html)

    def test_html_audit_checks_both_sides_of_large_inline_module(self):
        module = '"AGFzbQ' + 'A' * 200000 + '=="'
        script = '<script>const wasmBinary=' + module + ';</script>'
        with tempfile.TemporaryDirectory() as directory:
            html = Path(directory) / 'game.html'
            for prefix in ('', 'data:application/wasm;base64,', 'data:application/octet-stream;base64,'):
                html.write_text(script.replace('AGFzbQ', prefix + 'AGFzbQ'), encoding='utf-8')
                self.assertEqual(policy.audit_html(html)['static_dependencies'], 'PASS')
            for shell in ('<img src="a.png">' + script,
                          script + '<script>load("level.data")</script>',
                          '<script>const wasmBinary=' + module[:-1] + '.wasm";</script>'):
                html.write_text(shell, encoding='utf-8')
                with self.assertRaises(ValueError):
                    policy.audit_html(html)

    def test_compact_web_blocks_preserve_adjacent_external_dependency_checks(self):
        blocks = '["!' + 'A' * 4096 + '","' + 'B' * 4096 + '"]'
        script = '<script>let wasmBinary=' + blocks + ';</script>'
        with tempfile.TemporaryDirectory() as directory:
            html = Path(directory) / 'game.html'
            html.write_text(script)
            self.assertEqual(policy.audit_html(html)['static_dependencies'], 'PASS')
            for shell in ('<script src="before.js"></script>' + script,
                          script + '<script>load("after.wasm")</script>'):
                html.write_text(shell)
                with self.assertRaises(ValueError):
                    policy.audit_html(html)

    def test_shared_configure_static_flags_are_platform_scoped(self):
        shared=load('delivery_system_package_driver_test',ROOT/'tools/build/jce.py')
        for host in ('windows','linux','macos'):
            with tempfile.TemporaryDirectory() as directory:
                root=Path(directory)
                driver=SimpleNamespace(ROOT=root,HOST=host,DRY_RUN=True,
                    host_arch=lambda: 'x86_64',
                    die=Mock(side_effect=ValueError),sync_conan_hooks=Mock(),
                    export_conan_recipes=Mock(),find_vs_install=Mock(return_value=None),
                    host_build_profile=lambda:'native',bgfx_graphics_conan_args=lambda env:[],codec_overrides=lambda args:[],
                    system_package_conan_args=shared.system_package_conan_args,
                    build_jobs=lambda env:env['CMAKE_BUILD_PARALLEL_LEVEL'],run=Mock())
                target={'host':host,'cross':False,'key':host+'-x64','arch':'x64','profile':'native'}
                standalone._configure(driver,SimpleNamespace(variant='dist',clean=False),target,
                    {'CMAKE_BUILD_PARALLEL_LEVEL':'2'})
                commands=[call.args[0] for call in driver.run.call_args_list]
                conan=next(command for command in commands if command[0]=='conan')
                self.assertIn('*:shared=False',conan)
                self.assertEqual(conan[conan.index('-c:a')+1],'tools.build:jobs=2')
                self.assertIn('tools.system.package_manager:mode=check',conan)
                self.assertIn('tools.system.package_manager:sudo=False',conan)
                self.assertEqual('compiler.runtime=static' in conan,host=='windows')
                configure=next(command for command in commands if command[0]=='cmake')
                self.assertIn('-DJCE_DELIVERY_PROFILE=embedded',configure)
                self.assertIn('-DJCE_ENABLE_PROFILING=OFF',configure)
                self.assertIn('-DJCE_BUILD_SCRIPT_VM_PYTHON=OFF',configure)
                self.assertEqual(driver.find_vs_install.called,host=='windows')

    def test_actual_cmake_profile_forces_embedded_and_honors_authoring_choice(self):
        cmake=shutil.which('cmake')
        if not cmake:self.skipTest('CMake unavailable')
        root=ROOT/'build/tests/delivery-profile'; root.mkdir(parents=True,exist_ok=True)
        with tempfile.TemporaryDirectory(dir=root) as directory:
            script=Path(directory)/'policy.cmake'
            include=(ROOT/'cmake/JCEDeliveryProfile.cmake').as_posix()
            for value, java, expected in (('embedded','ON','OFF'),('authoring','OFF','OFF'),('typo','ON',None)):
                script.write_text('set(JCE_DELIVERY_PROFILE "'+value+'" CACHE STRING "")\n'+
                    'set(JCE_BUILD_SCRIPT_JAVA '+java+' CACHE BOOL "")\n'+
                    'include("'+include+'")\nmessage(STATUS "ACTUAL_JAVA=${JCE_BUILD_SCRIPT_JAVA}")\n')
                result=subprocess.run([cmake,'-P',str(script)],capture_output=True,text=True)
                if expected is None:self.assertNotEqual(result.returncode,0)
                else:
                    self.assertEqual(result.returncode,0,result.stderr)
                    self.assertIn('ACTUAL_JAVA='+expected,result.stdout)

    def test_actual_cmake_sdk_admission_and_deferred_target_link(self):
        cmake=shutil.which('cmake')
        if not cmake:self.skipTest('CMake unavailable')
        root=ROOT/'build/tests/delivery-profile'; root.mkdir(parents=True,exist_ok=True)
        template=(ROOT/'cmake/JCEConfig.cmake.in').read_text(encoding='utf-8')
        admission=template[template.index('# Target metadata travels'):
                           template.index('# ---- Engine-side runtime resources')]
        tail=template[template.index('# Shipping admission is checked'):]
        # project(NONE): compiler identity is modeled; archive bytes only prove
        # presence. Consume the real package admission/module and deferred-link
        # block, with no VERSION/profile injection or native compiler execution.
        controls=(('js',True,'embedded',True,True),
                  ('',True,'embedded',True,False),
                  ('js',False,'embedded',True,False),
                  ('js',True,'authoring',True,False),
                  ('js',True,'embedded',False,False))
        for available,target,delivery,has_metadata,expected in controls:
            with self.subTest(available=available,target=target,delivery=delivery,metadata=has_metadata), \
                    tempfile.TemporaryDirectory(dir=root) as directory:
                directory=Path(directory)
                library=directory/'lib/Release'; library.mkdir(parents=True)
                (library/'jce_engine_core.lib').write_bytes(b'PRESENCE_ONLY_NOT_ABI')
                if has_metadata:
                    metadata={'schema':1,'system':'Windows','arch':'x86_64','pointer_bits':64,
                              'config':'Release','variant':'dist','delivery':delivery,
                              'crt':'MultiThreaded' if delivery=='embedded' else 'MultiThreadedDLL',
                              'archive':'jce_engine_core.lib'}
                    (library/'jce-sdk-target.json').write_text(json.dumps(metadata),encoding='utf-8')
                shutil.copyfile(ROOT/'cmake/JCESDKTarget.cmake',directory/'JCESDKTarget.cmake')
                content=('cmake_minimum_required(VERSION 3.20)\nproject(DeliveryFixture NONE)\n'+
                    'set(MSVC TRUE)\nset(CMAKE_SYSTEM_NAME Windows)\n'+
                    'set(CMAKE_CXX_COMPILER_ARCHITECTURE_ID x64)\nset(CMAKE_SIZEOF_VOID_P 8)\n'+
                    'set(CMAKE_BUILD_TYPE Release)\nset(CMAKE_CONFIGURATION_TYPES Release)\n'+
                    'set(JCE_BUILD_VARIANT dist)\nset(JCE_DELIVERY_PROFILE embedded)\n'+
                    'set(_jce_lib_dir "${CMAKE_CURRENT_SOURCE_DIR}/lib")\n'+
                    'set(JCE_SCRIPT_LANGUAGES "'+available+'")\n'+
                    'set(JCE_REQUIRED_SCRIPT_LANGUAGES js)\nset(JCE_REQUIRED_SCRIPT_TARGET consumer)\n'+
                    'function(jce_script_enable target)\nfile(WRITE "${CMAKE_BINARY_DIR}/linked.txt" "${target};${ARGN}")\nendfunction()\n'+
                    admission+tail+('\nadd_custom_target(consumer)\n' if target else ''))
                (directory/'CMakeLists.txt').write_text(content,encoding='utf-8')
                result=subprocess.run([cmake,'-S',str(directory),'-B',str(directory/'configured')],
                                      capture_output=True,text=True,timeout=30)
                self.assertEqual(result.returncode==0,expected,result.stdout+result.stderr)
                linked=directory/'configured/linked.txt'
                if expected:self.assertEqual(linked.read_text(),'consumer;LANGUAGES;js;REQUIRED;NO_STAGE')
                else:self.assertFalse(linked.exists(),'rejected admission must not consume the link port')

    def test_authoring_flags_preserve_explicit_java_off(self):
        flags=policy.cmake_flags('authoring',java=False,restore_authoring=True)
        self.assertIn('-DJCE_BUILD_SCRIPT_JAVA=OFF',flags)
        self.assertIn('-DJCE_BUILD_SCRIPT_VM_PYTHON=ON',flags)
        self.assertEqual(policy.cmake_flags('authoring'),['-DJCE_DELIVERY_PROFILE=authoring'])
        self.assertEqual(policy.profile(SimpleNamespace(standalone=True,delivery_profile='authoring')),'embedded')
        with self.assertRaises(ValueError):policy.cmake_flags('typo')


if __name__=='__main__':unittest.main()

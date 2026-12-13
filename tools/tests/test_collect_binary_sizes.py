"""Release inventory integration with real CMake targets, deletions and incomplete metadata."""
from contextlib import redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import struct
import tempfile
import unittest

from tools.collect_binary_sizes import cmake_true, main


class CollectorTests(unittest.TestCase):
    def setUp(self):
        area = tempfile.TemporaryDirectory()
        self.addCleanup(area.cleanup)
        self.area = Path(area.name)
        self.repo = self.area/"engine = 用户"
        self.repo.mkdir()

    def collect(self, dest, *extra, expected=0):
        out = self.area/dest
        with redirect_stdout(io.StringIO()):
            result = main(["--repo",str(self.repo),"--output",str(out),*map(str,extra)])
        self.assertEqual(result, expected)
        return json.loads((out/"consumers.json").read_bytes()), (out/"overview.md").read_text(encoding="utf-8")

    def test_full_deletion_and_before_after_bytes(self):
        build = self.repo/"build"
        dist = self.repo/"dist"
        build.mkdir();dist.mkdir()
        exe = build/"jce_editor.exe"
        exe.write_bytes(b"example artifact")
        (dist/"companion.txt").write_bytes(b"two")
        child = self.repo/"game"
        (child/"dist").mkdir(parents=True)
        (child/"jce_project.json").write_text("{}")
        (child/"dist"/"main.js").write_bytes(b"game")
        report, md = self.collect("before")
        root = report["projects"][0]
        self.assertEqual(report["status"],"complete")
        self.assertEqual(root["locations"]["build"]["bytes"],len(exe.read_bytes()))
        self.assertEqual(root["locations"]["dist"]["bytes"],3)
        self.assertIn("build/jce_editor.exe",md)
        self.assertIsNone(root["editors"][0]["delta_bytes"])
        before = self.area/"before"
        exe.write_bytes(b"small")
        report, md = self.collect("second","--compare",before)
        editor = report["projects"][0]["editors"][0]
        self.assertEqual((editor["before_bytes"],editor["after_bytes"],editor["delta_bytes"]), (16,5,-11))
        unchanged = next(r for r in report["projects"] if r["project"]=="game")
        self.assertEqual(unchanged["locations"]["dist"]["delta_bytes"],0)
        shutil.rmtree(dist);shutil.rmtree(build);shutil.rmtree(child)
        report, md = self.collect("empty","--compare",before)
        a,b = report["projects"]
        self.assertEqual((a["state"], b["state"]), ("no_built_artifacts","project_removed"))
        self.assertEqual((a["editors"][0]["status"],a["editors"][0]["delta_bytes"]),("removed",-16))
        inv = json.loads((self.area/"empty"/a["inventory"]).read_bytes())
        self.assertEqual(inv["total_file_bytes"],0)
        self.assertEqual(inv["comparison"]["total_delta"],-19)
        self.assertIn("未找到已构建的产物",md)

    def test_index_traversal_symlink_and_bom_errors(self):
        out=self.repo/"build";reports=out/"reports";reports.mkdir(parents=True)
        (out/"CMakeCache.txt").write_text("JCE_EMIT_LINK_MAP:BOOL=Yes\n")
        exe=out/"exact-output";exe.write_bytes(b"dummy")
        other=self.area/"external";other.mkdir()
        secret=other/"other.exe";secret.write_bytes(b"x")
        idx=reports/"size-targets-Release.tsv"
        absent=out/"not built"
        badidx=["malformed row",f"escaped\tEXECUTABLE\t{out}/../../external/other.exe\t",
                f"source\tEXECUTABLE\t{self.repo}/src/tool\t", f"missing\tEXECUTABLE\t{absent}\t",
                f"JCE_Editor\tEXECUTABLE\t{exe}\t{reports}/../map.map"]
        try:
            (out/"linked").symlink_to(other,target_is_directory=True)
        except OSError:
            pass
        else:
            badidx.append(f"linked\tEXECUTABLE\t{out}/linked/other.exe\t")
        idx.write_text("\n".join(badidx)+"\n",encoding="utf-8")
        (out/"broken_bom.json").write_text("{")
        (out/"partial_bom.json").write_text(json.dumps({"schema":"jce.pakbom.v1","entries":[{}],"totals":{},"file_size":4}))
        (out/"libJCE.so.3.1").write_bytes(b"versioned name")
        (out/"debugger.elf").write_bytes(b"explicit ELF name")
        report, _ = self.collect("observed")
        project = report["projects"][0]; issues="\n".join(project["issues"])
        self.assertEqual(report["status"],"partial")
        self.assertIn("expected target",issues)
        self.assertIn("refused artifact",issues)
        self.assertIn("refused map",issues)
        self.assertIn("broken_bom",issues)
        self.assertIn("incomplete PAK entry",issues)
        self.assertEqual(project["editors"][0]["path"],"build/exact-output")
        self.assertEqual(project["missing_configured_outputs"][0]["target"],"missing")
        self.assertEqual(project["files"],3)
        self.collect("strict","--strict",expected=1)

    def test_skip_owned_build_caches_and_retain_malformed_sibling(self):
        build = self.repo/"build"
        cache = build/"compat/conan-xp-llvm-msvcrt-store"
        vendor = cache/"b/bullet/b/src/examples/ThirdPartyLibs/openvr/bin/osx64"
        vendor.mkdir(parents=True)
        (vendor/"libopenvr_api.a").write_bytes(b"vendor only")
        overlay = build/"legacy-config"
        overlay.mkdir()
        (overlay/".jce-toolchain-overlay.json").write_text("{}")
        (overlay/"cache-only.a").write_bytes(b"cache")
        exe = build/"jce_editor.exe"
        exe.write_bytes(b"editor")
        broken = build/"broken.a"
        broken.write_bytes(b"!<arch>\nxx")
        (self.repo/"dist").mkdir()
        (self.repo/"dist"/"cache-only.a").write_bytes(b"shipped")
        report, _ = self.collect("mixed")
        record = report["projects"][0]
        self.assertEqual(report["status"], "partial")
        self.assertEqual(set(record["excluded_build_caches"]), {cache.relative_to(self.repo).as_posix(), "build/legacy-config"})
        inv = json.loads((self.area/"mixed"/record["inventory"]).read_bytes())
        rows = {r["path"]: r for r in inv["files"]}
        self.assertEqual(set(rows), {"build/jce_editor.exe","build/broken.a","dist/cache-only.a"})
        self.assertEqual(record["editors"][0]["after_bytes"], len(b"editor"))
        self.assertIn("layout_error", rows["build/broken.a"])
        self.assertEqual(rows["build/broken.a"]["sha256"], hashlib.sha256(broken.read_bytes()).hexdigest())
        self.assertEqual(inv["total_file_bytes"], len(b"editorshipped") + broken.stat().st_size)
        self.collect("strict-mixed", "--strict", expected=1)

    def test_unreadable_product_preserves_other_rows_and_unknown_delta(self):
        from unittest.mock import patch
        from tools.binary_layout import inspect_file
        build = self.repo/"build"
        build.mkdir()
        exe = build/"jce_editor.exe"
        exe.write_bytes(b"editor")
        blocked = build/"library.a"
        blocked.write_bytes(b"ordinary")
        self.collect("original")
        def deny_one(path, **opts):
            if path == blocked:
                raise PermissionError("file locked")
            return inspect_file(path, **opts)
        with patch("tools.binary_inventory.inspect_file", side_effect=deny_one):
            report, _ = self.collect("locked", "--compare", self.area/"original")
        record = report["projects"][0]
        inv = json.loads((self.area/"locked"/record["inventory"]).read_bytes())
        self.assertEqual(report["status"], "partial")
        self.assertEqual(record["editors"][0]["status"], "unchanged")
        self.assertIsNone(record["locations"]["build"]["delta_bytes"])
        self.assertIsNone(inv["comparison"]["total_delta"])
        self.assertEqual(inv["comparison"]["files"], [])
        self.assertEqual(inv["unmeasured_files"], {"build/library.a":"file locked"})
        restored, _ = self.collect("restored", "--compare", self.area/"locked")
        inv = json.loads((self.area/"restored"/restored["projects"][0]["inventory"]).read_bytes())
        self.assertEqual(inv["comparison"]["uncompared_paths"], ["build/library.a"])

    def test_required_msvc_editor_map_with_optional_maps_off(self):
        target = self.repo/"build/desktop/windows-x64"
        exe = target/"release/jce_editor.exe"
        obj = target/"obj/release"
        reports = obj/"reports"
        reports.mkdir(parents=True)
        exe.parent.mkdir()
        pe = bytearray(160)
        pe[:2] = b"MZ"
        struct.pack_into("<I", pe, 60, 64)
        pe[64:68] = b"PE\0\0"
        struct.pack_into("<I", pe, 72, 0xC0FFEE)
        exe.write_bytes(pe)
        (obj/"CMakeCache.txt").write_text(f"JCE_EMIT_LINK_MAP:BOOL=OFF\nJCE_EDITOR_ARTIFACT_DIR:PATH={exe.parent}\n")
        mp = reports/"JCE_Editor.map"
        from tools.collect_binary_sizes import discover
        mp.write_text(" Timestamp is c0ffee (fixture)\n")
        self.assertEqual(discover(self.repo)[1], {exe: mp})
        mp.write_text(" Timestamp is beef (obsolete fixture)\n")
        self.assertEqual(discover(self.repo)[1], {})

    def test_truth_and_empty_external(self):
        for value in ["ON","1","yes","True","Y"]:
            self.assertTrue(cmake_true(value))
        for value in ["","NO","0","False","OFF","SOMEPATH-NOTFOUND"]:
            self.assertFalse(cmake_true(value))
        extra=self.area/"my stock";extra.mkdir()
        report,_=self.collect("empty","--project",extra)
        self.assertEqual([r["state"] for r in report["projects"]],["no_built_artifacts"]*2)
        second,_=self.collect("omitted","--compare",self.area/"empty")
        self.assertEqual(second["projects"][-1]["state"],"outside_current_selection")
        new = self.repo/"additional"
        (new/"dist").mkdir(parents=True)
        (new/"jce_project.json").write_text("{}")
        (new/"dist"/"main.js").write_bytes(b"asset")
        gained,_=self.collect("added","--compare",self.area/"empty")
        project=next(r for r in gained["projects"] if r["project"]=="additional")
        inventory=json.loads((self.area/"added"/project["inventory"]).read_bytes())
        self.assertEqual(inventory["comparison"]["total_delta"],5)
        self.assertEqual(inventory["comparison"]["files"][0]["state"],"added")

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja") and shutil.which("cc") and os.name=="posix", "needs native CMake/Ninja/C compiler")
    def test_actual_generic_cmake_editor_and_sdk_consumer(self):
        helpers = Path(__file__).resolve().parents[2]/"cmake"/"JCESDKHelpers.cmake"
        self.repo.joinpath("CMakeLists.txt").write_text(
            f'cmake_minimum_required(VERSION 3.20)\nproject(measure C)\ninclude("{helpers.as_posix()}")\n'
            'add_library(app_sdk STATIC module.c)\nadd_executable(JCE_Editor entry.c)\n'
            'set_target_properties(JCE_Editor PROPERTIES OUTPUT_NAME "renamed editor")\n'
            'target_link_libraries(JCE_Editor PRIVATE app_sdk)\nadd_executable(external_game entry.c)\n'
            'target_link_libraries(external_game PRIVATE app_sdk)\n')
        self.repo.joinpath("entry.c").write_text("int value(void); int main(void){return value()!=72;}\n")
        self.repo.joinpath("module.c").write_text("int value(void){return 72;}\n")
        build=self.repo/"build"/"native"
        def run(*cmd):
            subprocess.run(list(map(str,cmd)),check=True,capture_output=True)
        run("cmake","-S",self.repo,"-B",build,"-G","Ninja","-DJCE_EMIT_LINK_MAP=TRUE","-DCMAKE_BUILD_TYPE=Release")
        run("cmake","--build",build)
        run(build/"renamed editor");run(build/"external_game")
        report,md=self.collect("sources","--strict");record=report["projects"][0]
        editor=record["editors"][0]
        self.assertEqual(editor["path"],"build/native/renamed editor")
        self.assertEqual(editor["after_bytes"],(build/"renamed editor").stat().st_size)
        self.assertEqual(editor["map_status"],"available")
        self.assertTrue(editor["largest_mapped_modules"])
        self.assertIn("libapp_sdk",md)
        inventory=json.loads((self.area/"sources"/record["inventory"]).read_bytes())
        for r in inventory["files"]:
            self.assertEqual(r["file_bytes"],sum(span["bytes"] for span in r["ranges"]))
        expected = "Mach-O" if sys.platform == "darwin" else "ELF"
        self.assertEqual({r["format"] for r in inventory["files"]},{expected,"ar"})
        self.assertIsInstance(editor["target"]["machine"],str)
        self.assertIn(editor["target"]["bits"],(32,64))
        mp = self.repo/editor["map_path"]
        old_ns = (build/"renamed editor").stat().st_mtime_ns-60_000_000_000
        os.utime(mp,ns=(old_ns,old_ns))
        aged,md=self.collect("stale","--strict",expected=1)
        editor=aged["projects"][0]["editors"][0]
        self.assertEqual(editor["map_freshness"],"possibly_stale")
        self.assertIn("归属可能来自旧构建",md)


if __name__=="__main__":
    unittest.main()

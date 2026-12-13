#!/usr/bin/env python3
"""Build and run the SDL, editor router and shared scene drop fixtures using the completed embedded Editor's dependencies."""
from __future__ import annotations

import argparse
import json
import re
import shutil
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.build import jce, standalone


def run_probe(source: Path, output: Path, cache: dict[str, str], env: dict) -> list[dict]:
    cmake = cache.get("CMAKE_COMMAND") or shutil.which("cmake", path=env.get("PATH"))
    if not cmake:
        raise ValueError("CMake is required to build the desktop drop probe")
    # These are the Editor Conan recipes' cmake_file_name properties.
    # Some generators omit a cached *_DIR after direct package redirection.
    # All configs are still provided beside this Editor's Conan toolchain.
    generators = Path(cache["CMAKE_TOOLCHAIN_FILE"]).parent
    options = [f"-D{package}_DIR={cache.get(package + '_DIR') or generators}"
               for package in ("SDL3", "mimalloc", "imgui")]
    for key in ("CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "CMAKE_MAKE_PROGRAM", "CMAKE_BUILD_TYPE",
                "CMAKE_TOOLCHAIN_FILE", "JCE_DROP_MSVC_ARCH"):
        if cache.get(key):
            options.append(f"-D{key}={cache[key]}")
    subprocess.run([cmake, "-S", str(source), "-B", str(output), "-G", "Ninja",
                    *options], env=env, check=True)
    subprocess.run([cmake, "--build", str(output), "--parallel", "2"], env=env, check=True)

    records = []
    sdl = ["layout", "queue", "lifetime", "motion"]
    router = [
        "OS document batches precede companion previews and preserve native order and data lifetime",
        "active and paused Play refuse replacement and cancellation drops companion files",
        "real ImGui hit-testing admits only a visible Asset Browser and exclusive copies preserve source and collision",
        "windowless open never imports and invalid or over-budget requests cannot partly enter",
        "legacy project markers and case-sensitive POSIX manifest names",
    ]
    if sys.platform in ("linux", "darwin"):
        router.append("special files and symlinked destination ancestors are refused before opening or copying")
    scene_route = "presented Scene canvas uses delivered coordinates and refuses foreign, unsupported, Play and stale drops"
    router.extend(["windowless document open and the window drag gesture retain separate in-flight selections", scene_route])
    scene = ["actual shared asset commit scopes one undo operation and preserves the captured ray"]
    for name, cases, expected, failed in (
        ("drop_current", sdl, 0, set()),
        ("drop_old_file", sdl, 2, {"queue", "lifetime"}),
        ("test_jce_editor_external_files", router, 0, set()),
        ("test_jce_editor_external_files_old_preview", router, 1, {scene_route}),
        ("test_jce_editor_external_scene_commit", scene, 0, set()),
        ("test_jce_editor_external_scene_commit_no_history", scene, 1, set(scene)),
    ):
        binary = output / (name + (".exe" if sys.platform == "win32" else ""))
        proc = subprocess.run([str(binary)], cwd=output, env=env, capture_output=True,
                              text=True, errors="replace", timeout=30)
        print(f"{name} (exit {proc.returncode})\n{proc.stdout}", end="", flush=True)
        if proc.stderr:
            print(proc.stderr, end="", file=sys.stderr)
        expected_lines = [key + (" FAIL" if key in failed else " PASS") for key in cases]
        if proc.returncode != expected or proc.stdout.splitlines() != expected_lines:
            raise ValueError(f"{name} did not produce its expected exit and case results")
        if name.endswith("_no_history"):
            expressions = [line.rsplit(": ", 1)[-1] for line in proc.stderr.splitlines()]
            if expressions != ["ports.starts == 1", "ports.ends == 1", "ports.starts == 5",
                               "ports.ends == 5", "ports.starts == 5", "ports.ends == 5"]:
                raise ValueError("Removed history scopes failed at unexpected assertions")
        if name.endswith("_old_preview") and ('"place "+mesh' not in proc.stderr or
                                              len(proc.stderr.splitlines()) != 1):
            raise ValueError("Historical preview-only routing failed at unexpected assertions")
        records.append({"binary": str(binary), "exit": proc.returncode, "cases": expected_lines,
                        "diagnostics": proc.stderr.splitlines()})
    return records


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=("x64", "x86", "arm64"))
    parser.add_argument("--variant", choices=("release", "dist"), default="release")
    args = parser.parse_args()
    target = jce.resolve_target(args.arch)
    output = ROOT / "build/validation/desktop-drop" / target["key"] / args.variant
    output.mkdir(parents=True, exist_ok=True)
    receipt = {"status": "failed", "target": target["key"], "variant": args.variant}
    try:
        plan = standalone.native_cache_plan(jce, args, target, exact_variant=True)
        cache_file = plan["build"] / "CMakeCache.txt"
        cache = {}
        for line in cache_file.read_text(encoding="utf-8").splitlines():
            if line and not line.startswith(("#", "//")) and "=" in line:
                typed, value = line.split("=", 1)
                cache[typed.split(":", 1)[0]] = value
        for lang in ("C", "CXX"):
            key = "CMAKE_" + lang + "_COMPILER"
            if cache.get(key):
                continue
            version = ".".join(cache["CMAKE_CACHE_" + part + "_VERSION"]
                               for part in ("MAJOR", "MINOR", "PATCH"))
            compiler_file = plan["build"] / "CMakeFiles" / version / f"CMake{lang}Compiler.cmake"
            compiler = re.search(r'^set\(' + key + r' "([^"]+)"\)',
                                 compiler_file.read_text(encoding="utf-8"), re.MULTILINE)
            if not compiler:
                raise ValueError(f"Editor {lang} compiler missing from compiler-generated metadata")
            cache[key] = compiler[1]
        if target["host"] == "windows":
            cache["JCE_DROP_MSVC_ARCH"] = {"x64": "x64", "x86": "X86",
                                            "arm64": "ARM64"}[target["eng_arch"]]
        receipt["editor_cache"] = str(cache_file)
        source = ROOT / "tests/os/platform/drop_probe"
        receipt["probes"] = run_probe(source, output / "obj", cache, jce.msvc_env(target))
        receipt["status"] = "passed"
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        receipt["error"] = str(error)
        print(str(error), file=sys.stderr)
    report = output / "result.json"
    report.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(str(report))
    return 0 if receipt["status"] == "passed" else 1


if __name__ == "__main__":
    raise SystemExit(main())

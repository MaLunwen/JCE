#!/usr/bin/env python3
"""Run the existing F3 CPU controls without configuring the full engine tree."""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys


PROJECT = "JceF3OverlayControls"
FILTER = "^test_jce_engine_perf_overlay"
C_TESTS = {
    "test_jce_engine_perf_overlay" + suffix
    for suffix in ("", "_old_scale", "_fixed_cap", "_web", "_web_old_scale", "_web_fixed_cap")
}
JS_TESTS = {
    "test_jce_engine_perf_overlay_web_adapter",
    "test_jce_engine_perf_overlay_web_adapter_double_dpr",
}


def load_driver(root):
    """Compiler environment, cache leases and live commands keep one owner."""
    path = root / "tools/build/jce.py"
    spec = importlib.util.spec_from_file_location("jce_f3_check_driver", path)
    if spec is None or spec.loader is None:
        raise ValueError("Cannot load the repository build driver: " + str(path))
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    if module.ROOT.resolve() != root:
        raise ValueError("Build driver belongs to a different repository")
    return module


def required_tool(name, env):
    path = env.get("PATH") or env.get("Path") or ""
    found = shutil.which(name, path=path)
    if not found:
        raise ValueError("Required existing tool is unavailable: " + name)
    return Path(found).resolve()


def read_text(path):
    with path.open("rb") as stream:
        data = stream.read(1048577)
    if len(data) > 1048576:
        raise ValueError("Focused cache metadata exceeds 1 MiB: " + str(path))
    return data.decode("utf-8-sig")


def cache_values(path):
    values = {}
    for line in read_text(path).splitlines():
        if line.startswith(("#", "//")) or "=" not in line:
            continue
        typed, value = line.split("=", 1)
        if ":" not in typed:
            continue
        key = typed.split(":", 1)[0]
        if key in values:
            raise ValueError("Duplicate focused cache field: " + key)
        values[key] = value
    return values


def ordinary_cache_path(root, build):
    """Never configure through an aliased generated-output directory."""
    current = root
    for part in build.relative_to(root).parts:
        current /= part
        try:
            info = current.lstat()
        except FileNotFoundError:
            continue
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
            raise ValueError("Focused cache traverses a link or reparse point: " + str(current))
        if not stat.S_ISDIR(info.st_mode):
            raise ValueError("Focused cache parent is not a directory: " + str(current))


def admit_cache(root, source, build, compiler, host):
    """Refuse foreign or incompatible caches before CMake can mutate them."""
    ordinary_cache_path(root, build)
    cache = build / "CMakeCache.txt"
    if not cache.is_file():
        if build.exists() and any(build.iterdir()):
            raise ValueError("Focused cache is nonempty without CMake identity; it was preserved")
        return
    values = cache_values(cache)
    for key, expected in (("CMAKE_HOME_DIRECTORY", source),
                          ("CMAKE_CACHEFILE_DIR", build),
                          ("CMAKE_C_COMPILER", compiler)):
        value = values.get(key)
        if not value or Path(value).resolve() != expected.resolve():
            raise ValueError("Focused cache identity mismatch: " + key)
    for key, expected in (("CMAKE_PROJECT_NAME", PROJECT), ("CMAKE_GENERATOR", "Ninja"),
                          ("CMAKE_BUILD_TYPE", "Release")):
        if values.get(key) != expected:
            raise ValueError("Focused cache identity mismatch: " + key)
    if values.get("CMAKE_TOOLCHAIN_FILE"):
        raise ValueError("Focused CPU cache must not adopt an engine or cross toolchain")
    version = [values.get("CMAKE_CACHE_" + part + "_VERSION", "")
               for part in ("MAJOR", "MINOR", "PATCH")]
    if not all(re.fullmatch(r"[0-9]+", value) for value in version):
        raise ValueError("Focused cache has no active CMake metadata version")
    metadata = build / "CMakeFiles" / ".".join(version)
    text = read_text(metadata / "CMakeCCompiler.cmake")
    if not re.search(r'^set\(CMAKE_C_SIZEOF_DATA_PTR\s+"?8"?\)', text, re.M):
        raise ValueError("Focused CPU cache is not an x64 compiler configuration")
    if host == "windows":
        if ('set(CMAKE_C_COMPILER_ID "MSVC")' not in text or not re.search(
                r'^set\(CMAKE_C_COMPILER_ARCHITECTURE_ID\s+"?x64"?\)', text, re.M)):
            raise ValueError("Focused Windows cache requires the selected x64 MSVC compiler")
    else:
        if not re.search(r'^set\(CMAKE_C_COMPILER_ID\s+"(?:GNU|Clang)"\)', text, re.M):
            raise ValueError("Focused Linux cache requires a native GNU or Clang compiler")
        system = read_text(metadata / "CMakeSystem.cmake")
        if not re.search(r'^set\(CMAKE_SYSTEM_PROCESSOR\s+"(?:x86_64|amd64|AMD64)"\)', system, re.M):
            raise ValueError("Focused Linux cache has a different target architecture")


def check_inventory(driver, ctest, build, env):
    command = [str(ctest), "--test-dir", str(build), "--show-only=json-v1", "-R", FILTER]
    driver.log("F3 test registration: " + subprocess.list2cmdline(command))
    result = subprocess.run(command, env=env, cwd=driver.ROOT, stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            encoding="utf-8", errors="replace", timeout=30, check=False)
    if result.returncode:
        print(result.stdout, end="")
        print(result.stderr, end="", file=sys.stderr)
        raise ValueError("CTest could not enumerate the focused test registration")
    records = json.loads(result.stdout).get("tests", [])
    names = [record["name"] for record in records]
    found = set(names)
    if len(found) != len(names) or not C_TESTS.issubset(found) or found - C_TESTS not in (set(), JS_TESTS):
        raise ValueError("Unexpected or incomplete F3 test registration: " + ", ".join(sorted(found)))
    path = env.get("PATH") or env.get("Path") or ""
    node_available = shutil.which("node", path=path) or shutil.which("nodejs", path=path)
    if node_available and not JS_TESTS.issubset(found):
        raise ValueError("Node is available but the Web adapter controls were not registered")
    driver.log("F3 CPU registration: %u C controls, %u JavaScript controls" %
               (len(C_TESTS), len(found & JS_TESTS)))
    if not (found & JS_TESTS):
        driver.log("F3 JavaScript adapter: UNAVAILABLE (Node.js was not found by CMake)")
    return bool(found & JS_TESTS)


def run_checks(root, arch="x64", variant="release", driver=None):
    root = Path(root).resolve()
    source = root / "tests/application/perf_overlay"
    if arch != "x64" or variant != "release":
        raise ValueError("Focused F3 checks currently support native x64 Release only")
    if not (source / "CMakeLists.txt").is_file():
        raise ValueError("Focused F3 CMake entry is absent: " + str(source))
    driver = driver or load_driver(root)
    target = driver.resolve_target(arch)
    if driver.HOST not in ("windows", "linux") or target.get("cross"):
        raise ValueError("Focused F3 checks require native Windows or Linux x64")
    # The shared MSVC activation intentionally narrows PATH. Retain only this
    # already discovered optional test host when that activation omits it.
    original_node = shutil.which("node") or shutil.which("nodejs")
    env = driver.msvc_env(target)
    active_path = env.get("PATH") or env.get("Path") or ""
    active_node = shutil.which("node", path=active_path) or shutil.which("nodejs", path=active_path)
    if original_node and not active_node:
        env = dict(env)
        path_key = "PATH" if env.get("PATH") or not env.get("Path") else "Path"
        node_dir = str(Path(original_node).absolute().parent)
        env[path_key] = os.pathsep.join(part for part in (active_path, node_dir) if part)
        driver.log("F3 optional Node: preserved existing executable " + original_node)
    if env.get("CMAKE_TOOLCHAIN_FILE"):
        raise ValueError("Focused CPU checks cannot use an ambient CMAKE_TOOLCHAIN_FILE")
    cmake = required_tool("cmake", env)
    ninja = required_tool("ninja", env)
    compiler = required_tool("cl" if driver.HOST == "windows" else env.get("CC") or "cc", env)
    ctest = cmake.with_name("ctest.exe" if driver.HOST == "windows" else "ctest")
    if not ctest.is_file():
        raise ValueError("Selected CMake installation has no matching CTest: " + str(ctest))
    build = root / "build/validation/f3-overlay" / (target["key"] + "-" + variant)
    with driver._cache_scope([build]):
        admit_cache(root, source, build, compiler, driver.HOST)
        driver.run([str(cmake), "-S", str(source), "-B", str(build), "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=" + compiler.as_posix(),
                    "-DCMAKE_MAKE_PROGRAM=" + ninja.as_posix()], env=env, cwd=root)
        admit_cache(root, source, build, compiler, driver.HOST)
        driver.run([str(cmake), "--build", str(build), "--target", "jce_f3_overlay_checks",
                    "--parallel", driver.build_jobs(env)], env=env, cwd=root)
        javascript_registered = check_inventory(driver, ctest, build, env)
        driver.run([str(ctest), "--test-dir", str(build), "--output-on-failure",
                    "--no-tests=error", "-R", FILTER], env=env, cwd=root)
    driver.log("F3 focused C controls: PASS; JavaScript adapter: " +
               ("PASS" if javascript_registered else "UNAVAILABLE") +
               "; native/browser visual validation: NOT_RUN")
    return build


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jce-root", type=Path, default=Path(__file__).resolve().parents[3])
    parser.add_argument("--arch", choices=("x64",), default="x64")
    parser.add_argument("--variant", choices=("release",), default="release")
    args = parser.parse_args(argv)
    try:
        run_checks(args.jce_root, args.arch, args.variant)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print("F3_CHECKS_FAILED: " + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

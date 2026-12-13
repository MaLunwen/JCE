"""Opt-in Ninja iteration for an already configured native embedded editor."""
from __future__ import annotations

import glob
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time

# Source, file API and Ninja graph all belong to the same native build tree.
_IMPLICIT = ("contracts/vendor-sources.json", "tools/build/fetch_vendor_sources.py")
_MARKER = ".jce-editor-iteration-v1.json"


def _hash(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True).encode()).hexdigest()


def _content(path):
    if not path.is_file():
        raise ValueError(f"configuration input is not a regular file: {path}")
    with path.open("rb") as source:
        h = hashlib.sha256()
        for data in iter(lambda: source.read(1024 * 1024), b""):
            h.update(data)
    return h.hexdigest()


def _glob_namespace(pattern):
    # Track a conservative namespace, independent of platform case matching
    # and dotfile handling. pathlib does not recurse into directory symlinks.
    path = Path(pattern)
    base = Path(path.anchor)
    parts = list(path.parts[1:])
    while parts and not glob.has_magic(parts[0]):
        base /= parts.pop(0)
    if not parts:
        return [str(base)] if base.exists() else []
    scope = "/".join("**" if part == "**" else "*" for part in parts)
    return sorted(str(entry) for entry in base.glob(scope))


def _snapshot(files, probes, globs, path_info):
    values = {}
    for name in sorted(set(files)):
        path = Path(name)
        values[name] = _content(path)
    for name in sorted(set(probes)):
        path = Path(name)
        values["exists:" + name] = [path.exists(), path.is_dir()]
    for op, name in path_info:
        path = Path(name)
        if op == "REAL_PATH":
            values["real:" + name] = str(path.resolve())
        elif op == "TIMESTAMP":
            values["time:" + name] = path.stat().st_mtime_ns if path.exists() else None
        else:
            raise ValueError("unknown configure-time path observation")
    for pattern in globs:
        values["glob:" + pattern] = _glob_namespace(pattern)
    return _hash(values)


def _cmake_inputs(build, root):
    reply = build / ".cmake/api/v1/reply"
    index = max(reply.glob("index-*.json"), key=lambda p: p.name)
    item = json.loads(index.read_bytes())["reply"]["cmakeFiles-v1"]["jsonFile"]
    api = json.loads((reply / item).read_bytes())
    if Path(api["paths"]["source"]).resolve() != root or Path(api["paths"]["build"]).resolve() != build:
        raise ValueError("CMake file API belongs to a different build")
    paths = {os.path.normpath(root / entry["path"]) for entry in api["inputs"]}
    if str(root / "CMakeLists.txt") not in paths:
        raise ValueError("incomplete CMake file API reply")
    return paths


def _admitted_external_roots(build, toolchain):
    # Distribution-provided modules and the selected Conan packages own their
    # declared CMake inputs. Never infer the behavior of arbitrary user includes.
    from tools.build import embedded_conan
    dirs = {build, toolchain.parent}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        key, _, value = line.partition("=")
        if key in ("CMAKE_ROOT:INTERNAL", "JCE_VENDOR_CACHE:PATH") and Path(value).is_absolute():
            dirs.add(Path(value))
    for data in toolchain.parent.glob("*-data.cmake"):
        dirs.update(Path(os.fsdecode(name)) for name in embedded_conan._PACKAGE.findall(data.read_bytes()))
    return dirs


def _source_modules(root, env):
    names = subprocess.check_output(
        ["git", "-C", str(root), "ls-files", "-z", "--cached", "--others", "--exclude-standard",
         "--", "CMakeLists.txt", "*/CMakeLists.txt", "*.cmake"],
        env=env, stderr=subprocess.DEVNULL, timeout=20)
    paths = set()
    for name in names.split(b"\0"):
        if name:
            path = Path(os.fsdecode(name))
            if len(path.parts) == 1 or path.parts[0] in ("cmake", "engine", "editor", "scripting", "tools"):
                if (root / path).is_file():
                    paths.add(str(root / path))
    return sorted(paths)


def _trace_paths(trace, root):
    files, probes, globs, path_info = set(), set(), set(), set()
    with trace.open(encoding="utf-8") as lines:
        for line in lines:
            row = json.loads(line)
            args = row.get("args", [])
            cmd = row.get("cmd")
            if not args:
                continue
            if cmd == "execute_process":
                # The ordinary route remains available for project-local
                # configure programs without a declared observable input set.
                location = Path(row["file"]).resolve()
                owner = location.relative_to(root).as_posix()
                if args[:1] != ["COMMAND"] or args.count("COMMAND") != 1:
                    raise ValueError(f"opaque configure-time command in {owner}")
                tool = args[1]
                exe = Path(tool).stem.lower()
                known_git = owner == "CMakeLists.txt" and (
                    (exe == "git" and args[2:5] == ["rev-parse", "--short", "HEAD"])
                    or (exe == "cmake" and args[2:5] == ["-E", "env", "TZ=UTC"]
                        and len(args) > 10 and Path(args[5]).stem.lower() == "git"
                        and args[6:9] == ["show", "-s", "--format=%cd"] and args[10] == "HEAD"))
                version = args[2:3] == ["--version"] and owner in ("CMakeLists.txt", "tools/compile_shaders.cmake")
                linux_tool = owner == "engine/CMakeLists.txt" and args[2:3] in (
                    ["-print-file-name=libstdc++.a"], ["-print-file-name=libgcc.a"], ["-print-file-name=libgcc_eh.a"])
                vendor = (owner == "engine/cmake/JCEVendorSources.cmake" and len(args) > 5
                          and Path(args[2]) == root / "tools/build/fetch_vendor_sources.py"
                          and args[4] == "--cache")
                if not (known_git or version or linux_tool or vendor):
                    raise ValueError(f"untracked configure-time program in {owner}")
                if Path(tool).is_absolute():
                    files.add(tool)
            if cmd in ("if", "elseif"):
                for index, keyword in enumerate(args[:-1]):
                    if keyword in ("EXISTS", "IS_DIRECTORY"):
                        probe = args[index + 1]
                        if Path(probe).is_absolute():
                            probes.add(probe)
                        elif probe and not probe.endswith("-NOTFOUND"):
                            raise ValueError("relative configure-time existence probe")
            if cmd == "file":
                op = args[0].upper()
                if op in ("MAKE_DIRECTORY", "REMOVE", "REMOVE_RECURSE"):
                    for name in args[1:]:
                        if not Path(name).is_absolute():
                            raise ValueError("opaque configure-time directory or removal")
                        probes.add(name)
                elif op in ("TIMESTAMP", "REAL_PATH"):
                    if len(args) < 2 or not Path(args[1]).is_absolute():
                        raise ValueError("opaque configure-time input path")
                    path_info.add((op, args[1]))
                elif op not in ("GLOB", "GLOB_RECURSE", "READ", "STRINGS", "SHA256", "SHA1", "MD5",
                                "SIZE", "WRITE", "APPEND", "GENERATE", "CONFIGURE", "TO_CMAKE_PATH"):
                    raise ValueError(f"untracked configure-time file operation: {op}")
            if cmd == "file" and args[0].upper() in ("GLOB", "GLOB_RECURSE") and "CONFIGURE_DEPENDS" not in args:
                # A glob without CONFIGURE_DEPENDS does not get a Ninja verify
                # rule. Track its actual filesystem namespace, including ignored
                # source files, external archives and binary SDK installations.
                i = 2
                while i < len(args):
                    item = args[i]
                    if item in ("RELATIVE", "LIST_DIRECTORIES"):
                        i += 2
                        continue
                    pattern = Path(item)
                    if item == "FOLLOW_SYMLINKS" or not pattern.is_absolute():
                        raise ValueError("opaque configure-time glob")
                    if args[0].upper() == "GLOB_RECURSE":
                        if glob.has_magic(str(pattern.parent)):
                            raise ValueError("opaque recursive configure-time glob")
                        pattern = pattern.parent / "**" / pattern.name
                    globs.add(str(pattern))
                    i += 1
            if cmd == "configure_file" and len(args) >= 2:
                names = args[:2]
            elif cmd == "file" and len(args) >= 2 and args[0].upper() in (
                    "READ", "STRINGS", "SHA256", "SHA1", "MD5", "SIZE", "WRITE", "APPEND"):
                names = [args[1]]
            elif cmd == "file" and args[0].upper() in ("GENERATE", "CONFIGURE") and "OUTPUT" in args:
                names = [args[args.index("OUTPUT") + 1]]
            else:
                continue
            for name in names:
                name = name.replace("$<CONFIG>", "Release")
                if not Path(name).is_absolute() or "$<" in name:
                    raise ValueError("opaque configure-time file path")
                files.add(name)
    return files, probes, globs, path_info


def _request(root, command, env, toolchain):
    git = shutil.which("git", path=env.get("PATH", env.get("Path")))
    cmake = shutil.which(command[0], path=env.get("PATH", env.get("Path")))
    if not git or not cmake:
        raise ValueError("build program or Git not found")
    head = subprocess.check_output([git, "-C", str(root), "rev-parse", "--verify", "HEAD"],
                                   env=env, stderr=subprocess.DEVNULL, timeout=10).strip().decode("ascii")
    if not re.fullmatch(r"[a-fA-F0-9]{40,64}", head):
        raise ValueError("no stable Git revision")
    # Conan's immutable inputs, store and generated metadata have just been
    # re-admitted by embedded_conan.install under the normal driver cache lease.
    receipt = toolchain.parent / ".jce-embedded-conan.json"
    # Contents of normal translation units and assets belong to Ninja. A
    # membership change gets one explicit configure before build, so the
    # next iteration can use the new graph without repeating configuration.
    listing = subprocess.check_output(
        [git, "-C", str(root), "ls-files", "-z", "-t", "--cached", "--deleted", "--others",
         "--exclude-standard", "--", "editor", "engine", "scripting", "cmake", "tools", "contracts"],
        env=env, stderr=subprocess.DEVNULL, timeout=20)
    names, missing = set(), set()
    for entry in listing.split(b"\0"):
        if entry[:2] == b"R ":
            missing.add(entry[2:])
        elif entry:
            names.add(entry[2:])
    membership = hashlib.sha256(b"\0".join(sorted(names - missing))).hexdigest()
    return _hash([command, env, head, membership, str(root), str(cmake), _content(Path(cmake)),
                  _content(receipt), [_content(root / rel) for rel in _IMPLICIT]])


def _tools_and_graph(build, command):
    cache = build / "CMakeCache.txt"
    lines = cache.read_text(encoding="utf-8", errors="strict").splitlines()
    if "CMAKE_GENERATOR:INTERNAL=Ninja" not in lines:
        raise ValueError("not single-configuration Ninja")
    files = {str(cache), str(build / "build.ninja"), str(build / "CMakeFiles/rules.ninja")}
    for line in lines:
        match = re.fullmatch(r"(CMAKE_(?:MAKE_PROGRAM|C_COMPILER|CXX_COMPILER|LINKER|RC_COMPILER)):[^=]+=(.+)", line)
        if match and not match[2].endswith("-NOTFOUND"):
            path = Path(match[2])
            if not path.is_absolute():
                raise ValueError("non-absolute build tool")
            files.add(str(path))
        if line.startswith("CMAKE_SUPPRESS_REGENERATION:") and line.partition("=")[2].upper() in ("ON","YES","TRUE","1"):
            raise ValueError("Ninja regeneration disabled")
    for arg in command:
        if arg.startswith("-DJCE_SHADERC_EXECUTABLE="):
            files.add(arg.partition("=")[2])
    return files


class Iteration:
    """A configure receipt is issued only after a successful verified build."""
    def __init__(self):
        self.pending = None

    def configure(self, driver, command, build, env, toolchain, conan_reused):
        root, build = driver.ROOT.resolve(), build.resolve()
        marker = build / _MARKER
        build.mkdir(parents=True, exist_ok=True)
        api_query = build / ".cmake/api/v1/query/cmakeFiles-v1"
        api_query.parent.mkdir(parents=True, exist_ok=True)
        if not api_query.exists():
            api_query.touch()
        try:
            request = _request(root, command, env, toolchain)
        except (OSError, ValueError, subprocess.SubprocessError):
            request = None
        saved = None
        if request and conan_reused:
            try:
                saved = json.loads(marker.read_bytes())
                if (saved["schema"] == 1 and saved["request"] == request
                        and saved["state"] == _snapshot(saved["files"], saved["probes"], saved["globs"], saved["path_info"])):
                    # Consume first. A failed compile, verification or interrupt
                    # gets a fresh configure on the next iteration.
                    marker.unlink()
                    self.pending = (marker, saved, root, command, env, toolchain)
                    driver.log("Editor iteration: validated configured Ninja graph (reuse)")
                    return
            except (OSError, TypeError, ValueError, KeyError):
                pass
        marker.unlink(missing_ok=True)
        driver.log("Editor iteration: configure and establish an updated graph")
        with tempfile.TemporaryDirectory(prefix="jce-cmake-trace-", dir=build) as scratch:
            trace = Path(scratch) / "configure.jsonl"
            try:
                modules = _source_modules(root, env) if request else []
            except (OSError, ValueError, subprocess.SubprocessError):
                modules = []
            if not modules or sum(len(m) + 16 for m in modules) > 20000:
                driver.run(command, cwd=root, env=env)
                return
            flags = ["--trace-expand", "--trace-format=json-v1", "--trace-redirect=" + str(trace)]
            flags.extend("--trace-source=" + name for name in modules)
            started = time.time_ns()
            driver.run([*command, *flags], cwd=root, env=env)
            if request is None:
                return
            try:
                tracked, probes, globs, path_info = _trace_paths(trace, root)
                active = _cmake_inputs(build, root)
                admitted = _admitted_external_roots(build, toolchain)
                for name in active:
                    p = Path(name)
                    if (not p.is_relative_to(root) and p.suffix.lower() == ".cmake"
                            and not any(p.is_relative_to(base) for base in admitted)):
                        raise ValueError(f"external configure module outside admitted packages: {p.name}")
                    if (p.is_relative_to(root) and not p.is_relative_to(root / "build")
                            and (p.suffix == ".cmake" or p.name == "CMakeLists.txt")
                            and name not in modules):
                        raise ValueError(f"unobserved first-party CMake module: {p.name}")
                tracked.update(active)
                for name in tracked:
                    path = Path(name)
                    if not path.is_relative_to(build):
                        info = path.stat()
                        if max(info.st_mtime_ns, info.st_ctime_ns) >= started:
                            raise ValueError("configure-time inputs changed while configuring")
                tracked.update(_tools_and_graph(build, command))
                record = {"schema": 1, "request": request, "files": sorted(tracked), "probes": sorted(probes),
                          "globs": sorted(globs), "path_info": sorted(path_info),
                          "state": _snapshot(tracked, probes, globs, path_info)}
                self.pending = (marker, record, root, command, env, toolchain)
            except (OSError, TypeError, KeyError, ValueError, IndexError) as exc:
                driver.log(f"Editor iteration: graph receipt unavailable ({exc})")

    def commit(self, log):
        if self.pending is None:
            return
        marker, record, root, command, env, toolchain = self.pending
        try:
            if (_request(root, command, env, toolchain) != record["request"]
                    or _snapshot(record["files"], record["probes"], record["globs"], record["path_info"]) != record["state"]):
                log("Editor iteration: inputs or graph changed during build; defer reuse")
                return
            with tempfile.NamedTemporaryFile(dir=marker.parent, delete=False) as out:
                temp = Path(out.name)
                out.write(json.dumps(record).encode("utf-8"))
            try:
                os.replace(temp, marker)
            finally:
                temp.unlink(missing_ok=True)
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            log(f"Editor iteration: receipt unavailable ({exc})")

"""Content-addressed shader compilation; keep native build outputs isolated."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

# The shader cache is invoked from published SDKs; dynamic Python imports
# must never create __pycache__ entries inside the hashed SDK closure.
sys.dont_write_bytecode = True

_spec = importlib.util.spec_from_file_location(
    "jce_shader_cache_lock", Path(__file__).parent / "build" / "cache_lock.py")
_locks = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_locks)
cache_locks = _locks.cache_locks
_spec = importlib.util.spec_from_file_location(
    "jce_shader_dependencies", Path(__file__).with_name("shader_dependencies.py"))
_dependencies = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_dependencies)

SCHEMA = 2
DEPENDENCY_POLICY = "all-branches-literal-union-fcpp-prefix-v2"


def digest(path):
    value = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1048576), b""):
            value.update(block)
    return value.hexdigest()


def output_arguments(arguments):
    normalized = list(arguments)
    if normalized.count("-o") != 1:
        raise ValueError("exactly one -o output argument is required")
    index = normalized.index("-o") + 1
    if index == len(normalized):
        raise ValueError("missing output argument")
    normalized[index] = "<output>"
    return normalized, index


def file_snapshot(path):
    path = Path(path).resolve()
    before = _dependencies.identity(path.stat())
    checksum = digest(path)
    after = _dependencies.identity(path.stat())
    if before != after:
        raise RuntimeError("shader compilation inputs changed while hashing")
    return str(path), checksum, after


def snapshot(compiler, arguments):
    normalized, index = output_arguments(arguments)
    dependencies, witnesses = _dependencies.discover(arguments)
    compiler_path, compiler_sha, compiler_witness = file_snapshot(compiler)
    record = {"schema": SCHEMA, "policy": DEPENDENCY_POLICY,
              "compiler": [compiler_path, compiler_sha],
              "arguments": normalized, "cwd": str(Path.cwd().resolve()),
              "dependencies": dependencies}
    key = hashlib.sha256(json.dumps(record, sort_keys=True).encode()).hexdigest()
    return key, index, [compiler_witness, witnesses]


def fingerprint(compiler, arguments, inputs):
    # Declared inputs still wake Ninja; only proved actual dependencies key a HIT.
    key, index, _ = snapshot(compiler, arguments)
    return key, index


def unchanged(before, after):
    if before != after:
        raise RuntimeError("shader compilation inputs changed during compilation or cache admission")


def revalidate(before, compiler, arguments):
    try:
        after = snapshot(compiler, arguments)
    except _dependencies.DependencyRefusal as reason:
        raise RuntimeError("shader compilation inputs changed; dependency proof is no longer complete") from reason
    unchanged(before, after)


def coarse_guard(compiler, arguments, inputs):
    """Race witness for an explicitly uncached invocation, never a cache key."""
    values, _ = _dependencies.command_inputs(arguments)
    files = {str(Path(item).resolve()) for item in inputs}
    files.update(str(Path(values[k]).resolve()) for k in ("-f", "--varyingdef") if k in values)
    return [file_snapshot(compiler), [file_snapshot(p) for p in sorted(files)]]


def publish(source, destination):
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(dir=destination.parent, prefix=".shader-")
    os.close(descriptor)
    try:
        shutil.copyfile(source, temporary)
        os.replace(temporary, destination)
    finally:
        Path(temporary).unlink(missing_ok=True)


def publish_output(blob, output, checksum):
    # Ninja restat can keep downstream packs clean when the blob is unchanged.
    if not output.is_file() or digest(output) != checksum:
        publish(blob, output)


def valid_blob(blob, checksum):
    if not blob.is_file() or not checksum.is_file():
        return None
    try:
        value = checksum.read_text(encoding="ascii").strip()
        return value if re.fullmatch(r"[0-9a-f]{64}", value) and digest(blob) == value else None
    except (OSError, UnicodeError):
        return None


def shader_inputs(arguments):
    """Track literal includes transitively, including alternative conditional branches."""
    from shader_lint import strip_comments

    source = Path(arguments[arguments.index("-f") + 1]).resolve()
    varying = Path(arguments[arguments.index("--varyingdef") + 1]).resolve()
    roots = [Path(path) for index, option in enumerate(arguments) if option == "-i"
             for path in arguments[index + 1].split(";")]
    roots.append(source.parent)
    files, directories = set(), set()
    pending = [source, varying]
    literal_only = True
    while pending:
        path = pending.pop().resolve()
        if path in files:
            continue
        files.add(path)
        code = strip_comments(path.read_text(encoding="utf-8", errors="replace")
                              .replace("\\\n", ""))
        for directive in re.finditer(r"^\s*#\s*include\b([^\n]*)", code, re.MULTILINE):
            name = re.fullmatch(r'\s*(?:"([^"]+)"|<([^>]+)>)\s*', directive[1])
            if not name:
                literal_only = False
                continue
            # bgfx tries a quoted include beside its includer first. Both forms
            # then search -i in order, ending with the shader source directory.
            search = [path.parent, *roots, Path.cwd()] if name[1] else roots
            for root in dict.fromkeys(search):
                candidate = (root / (name[1] or name[2])).resolve()
                if candidate.is_file():
                    pending.append(candidate)
                    break
                # A newly created higher-priority file could shadow the current
                # winner. Lower-priority search directories cannot affect it.
                parent = candidate.parent
                while not parent.exists() and parent != parent.parent:
                    parent = parent.parent
                directories.add(parent)
    return files, directories, literal_only


def native_inputs(temporary):
    # shaderc writes one unescaped filename per continuation line (including
    # paths with spaces). The first physical line only holds the output name.
    raw = Path(str(temporary) + ".d")
    if not raw.exists():
        return None
    return {Path(line.strip().rstrip("\\").rstrip()).resolve()
            for line in raw.read_text(encoding="utf-8").splitlines()[1:]
            if line.strip().rstrip("\\").strip()}


def write_depfile(path, output, inputs):
    def escape(item):
        return Path(item).absolute().as_posix().replace("$", "$$").replace(
            "#", "\\#").replace(" ", "\\ ")
    content = escape(output) + ": " + " ".join(escape(i) for i in sorted(inputs)) + "\n"
    Path(path).write_text(content, encoding="utf-8")


def depfile_paths(arguments, temporary):
    """Collect graph edges and check native dependencies before cache admission."""
    files, directories, literal = shader_inputs(arguments)
    observed = native_inputs(temporary)
    if observed is None and not literal:
        raise RuntimeError("shaderc emitted no depfile for an unproved include")
    return (files | directories | (observed or set()),
            literal and (observed is None or observed.issubset(files)), observed is not None)


def _native_shaderc_pe_compatible(shaderc):
    """Reject cross-architecture Windows shaderc.exe before CreateProcess.

    Otherwise Windows can display a modal Machine Type Mismatch dialog that
    blocks unattended builds. We do not execute or alter the inspected file.
    """
    if os.name != "nt" or Path(shaderc).suffix.lower() != ".exe":
        return True
    try:
        with open(shaderc, "rb") as stream:
            dos = stream.read(64)
            if len(dos) != 64 or dos[:2] != b"MZ":
                return False
            pos = int.from_bytes(dos[0x3c:0x40], "little")
            if not 64 <= pos <= 64 * 1024 * 1024:
                return False
            stream.seek(pos)
            header = stream.read(6)
        if len(header) != 6 or header[:4] != b"PE\0\0":
            return False
        machine = int.from_bytes(header[4:6], "little")
        host = (os.environ.get("PROCESSOR_ARCHITEW6432") or
                os.environ.get("PROCESSOR_ARCHITECTURE") or "").upper()
        allowed = ({0x8664, 0x014c} if host in ("AMD64", "X86_64")
                   else {0x014c} if host in ("X86", "I386")
                   else {0xAA64} if host in ("ARM64", "AARCH64")
                   else set())
        return machine in allowed
    except (OSError, ValueError, OverflowError):
        return False


def invoke(compiler, arguments, index, temporary, depfile):
    if not _native_shaderc_pe_compatible(compiler):
        raise RuntimeError("shaderc machine type incompatible with build host: " + str(compiler))
    actual = list(arguments)
    actual[index] = str(temporary)
    if depfile:
        actual.append("--depends")
    subprocess.run([str(compiler), *actual], check=True)
    if not temporary.is_file():
        raise RuntimeError("shader compiler did not produce an output")


def compile_uncached(compiler, arguments, inputs, cache, reason, depfile=None):
    # Unsupported dependency semantics never admit a cache entry. Preserve
    # the original proof owner's guard and publish only a successful compile.
    _, index = output_arguments(arguments)
    output = Path(arguments[index])
    before = coarse_guard(compiler, arguments, inputs)
    with cache_locks([output], cache / "locks"):
        unchanged(before, coarse_guard(compiler, arguments, inputs))
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache, prefix="uncached-") as directory:
            temporary = Path(directory) / "shader.bin"
            invoke(compiler, arguments, index, temporary, depfile)
            if depfile:
                paths, _, have_native = depfile_paths(arguments, temporary)
                if not have_native:
                    raise RuntimeError("shaderc emitted no depfile for an unproved shader")
            unchanged(before, coarse_guard(compiler, arguments, inputs))
            if depfile:
                write_depfile(depfile, output, paths)
            publish_output(temporary, output, digest(temporary))
    print("ShaderCache bypass (no dependency proof): " + str(reason), file=sys.stderr)
    return "miss" if depfile else "bypass"


def compile_cached(compiler, arguments, inputs, cache, depfile=None):
    if not _native_shaderc_pe_compatible(compiler):
        raise RuntimeError("shaderc machine type incompatible with build host: " + str(compiler))
    cache = Path(cache)
    try:
        before = snapshot(compiler, arguments)
    except _dependencies.DependencyRefusal as reason:
        return compile_uncached(compiler, arguments, inputs, cache, reason, depfile)
    key, index, _ = before
    output = Path(arguments[index])
    if depfile:
        # Legacy SCHEMA2 blobs have no shaderc dependency-admission history.
        key = hashlib.sha256(("depfile-v1:" + key).encode("ascii")).hexdigest()
    blob = cache / (key + ".bin")
    checksum = cache / (key + ".sha256")
    with cache_locks([blob, output], cache / "locks"):
        revalidate(before, compiler, arguments)
        blob_checksum = valid_blob(blob, checksum)
        if blob_checksum:
            if depfile:
                files, directories, literal = shader_inputs(arguments)
                if not literal:
                    raise RuntimeError("cached shader no longer has a literal dependency graph")
            revalidate(before, compiler, arguments)
            if depfile:
                write_depfile(depfile, output, files | directories)
            publish_output(blob, output, blob_checksum)
            return "hit"
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache, prefix="compile-") as directory:
            temporary = Path(directory) / "shader.bin"
            invoke(compiler, arguments, index, temporary, depfile)
            cacheable = True
            if depfile:
                paths, cacheable, _ = depfile_paths(arguments, temporary)
            revalidate(before, compiler, arguments)
            if depfile:
                write_depfile(depfile, output, paths)
            blob_checksum = digest(temporary)
            if cacheable:
                stamp = Path(directory) / "checksum"
                stamp.write_text(blob_checksum + "\n", encoding="ascii")
                publish(temporary, blob)
                publish(stamp, checksum)
            publish_output(temporary, output, blob_checksum)
        return "miss"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--cache", required=True)
    parser.add_argument("--depfile")
    parser.add_argument("--input", action="append", default=[])
    parser.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    arguments = args.arguments
    if arguments[:1] == ["--"]:
        arguments = arguments[1:]
    print("ShaderCache:", compile_cached(args.compiler, arguments, args.input, args.cache, args.depfile))


if __name__ == "__main__":
    main()

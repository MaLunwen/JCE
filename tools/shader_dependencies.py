"""Conservative shaderc literal dependency proof; never a preprocessor.

Read every conditional branch. Unsupported syntax refuses fine admission.
Search witnesses cover every candidate on every fresh scan. All existing
candidates are hashed recursively; this intentionally overapproximates lookup.
"""
import hashlib
import os
from pathlib import Path
import re
import stat

MAX_SOURCE = 1024 * 1024
MAX_TOTAL = 16 * 1024 * 1024
MAX_NAMESPACE = 8 * 1024 * 1024
MAX_FILES, MAX_EDGES, MAX_CANDIDATES, MAX_DEPTH = 512, 4096, 32768, 128
VOLATILE = re.compile(r"\b(?:__DATE__|__TIME__|__TIMESTAMP__|__has_include|__has_include_next)\b")


class DependencyRefusal(ValueError):
    """Known output CLI, but source dependencies cannot be completely proved."""


class UnsafeArguments(ValueError):
    """Unknown/indirect command cannot safely use this output owner."""


class DependencyRace(RuntimeError):
    """Observed source mutation must abort, not become a bypass compilation."""


def command_inputs(arguments):
    """Only the explicit shaderc file/output protocol owned by compile_shaders."""
    if len(arguments) > 512 or sum(len(a) for a in arguments) > 131072:
        raise UnsafeArguments("shader command argument budget")
    valued = {"-f", "-o", "--varyingdef", "-i", "--type", "--platform", "-p",
              "--define", "-O"}
    switches = {"--raw", "--debug", "--disasm", "--Werror", "--verbose"}
    values, roots, i = {}, [], 0
    while i < len(arguments):
        option = arguments[i]
        if option in switches:
            i += 1
            continue
        if option not in valued or i + 1 == len(arguments):
            raise UnsafeArguments("unsupported shaderc argument: " + option[:128])
        value = arguments[i + 1]
        if not value or "\0" in value or value.startswith("@"):
            raise UnsafeArguments("empty/indirect shaderc argument: " + option)
        if option == "-i":
            parts = value.split(";")
            if not all(parts):
                raise UnsafeArguments("empty include search directory")
            roots.extend(parts)
        elif option in ("-f", "-o", "--varyingdef"):
            if option in values:
                raise UnsafeArguments("duplicate shaderc file argument: " + option)
            values[option] = value
        i += 2
    if "-f" not in values or "-o" not in values:
        raise UnsafeArguments("explicit -f and -o required")
    if len(roots) > 64:
        raise UnsafeArguments("include search directory budget")
    return values, roots


def identity(info):
    return (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns)


def source_bytes(path):
    try:
        with path.open("rb") as stream:
            before = os.fstat(stream.fileno())
            if not stat.S_ISREG(before.st_mode) or before.st_size > MAX_SOURCE:
                raise DependencyRefusal("source is not a bounded regular file: " + str(path))
            data = stream.read(MAX_SOURCE + 1)
            after = os.fstat(stream.fileno())
        if identity(before) != identity(after):
            raise DependencyRace("shader compilation inputs changed during dependency read: " + str(path))
        if len(data) > MAX_SOURCE:
            raise DependencyRefusal("source exceeds dependency read budget")
        return data, identity(after)
    except OSError as error:
        raise DependencyRefusal("dependency read refused: " + str(path)) from error


def comments(source):
    """Phase-two splicing precedes string-aware comment removal."""
    source = source.replace("\r\n", "\n").replace("\r", "\n")
    logical = re.sub(r"\\\n", "", source)
    if "%:" in logical or "??" in source or "??" in logical:
        raise DependencyRefusal("unsupported digraph/trigraph spelling")
    out, i, quote = list(logical), 0, None
    while i < len(logical):
        char = logical[i]
        if quote:
            if char == "\\":
                if i + 1 == len(logical):
                    raise DependencyRefusal("unterminated literal escape")
                i += 2
                continue
            if char == quote:
                quote = None
            elif char == "\n":
                raise DependencyRefusal("unterminated string/character literal")
        elif char in "\"'":
            quote = char
        elif char == "R" and logical[i + 1:i + 2] == '"':
            raise DependencyRefusal("unsupported raw string literal")
        elif logical.startswith("//", i):
            end = logical.find("\n", i + 2)
            end = len(logical) if end < 0 else end
            out[i:end] = " " * (end - i)
            i = end
            continue
        elif logical.startswith("/*", i):
            end = logical.find("*/", i + 2)
            if end < 0:
                raise DependencyRefusal("unterminated block comment")
            for j in range(i, end + 2):
                if out[j] != "\n":
                    out[j] = " "
            i = end + 2
            continue
        i += 1
    if quote:
        raise DependencyRefusal("unterminated string/character literal")
    return "".join(out)


def include_names(data):
    try:
        text = data.decode("utf-8-sig", errors="strict")
    except UnicodeError as error:
        raise DependencyRefusal("source is not strict UTF8") from error
    if "\0" in text or "\ufeff" in text:
        raise DependencyRefusal("embedded source control/BOM")
    text = comments(text)
    if any(ord(c) > 127 for c in text):
        raise DependencyRefusal("non-ASCII preprocessing token/literal")
    if VOLATILE.search(text):
        raise DependencyRefusal("volatile or namespace-query preprocessor input")
    result = []
    harmless = {"define", "undef", "if", "ifdef", "ifndef", "elif", "else", "endif",
                "line", "error", "version", "extension"}
    for line in text.split("\n"):
        if not re.match(r"^[ \t\v\f]*#", line):
            continue
        directive = re.fullmatch(r"[ \t\v\f]*#[ \t\v\f]*([A-Za-z_]\w*)(.*)", line)
        if not directive:
            raise DependencyRefusal("unsupported preprocessing directive")
        name, tail = directive.groups()
        if name == "include":
            match = re.fullmatch(r'\s*(?:"([^"\\\n]+)"|<([^<>\n]+)>)\s*', tail)
            if not match:
                raise DependencyRefusal("dynamic/unsupported include")
            include = match.group(1) or match.group(2)
            if len(include) > 4096:
                raise DependencyRefusal("include path length budget")
            if "\\" in include or "\0" in include:
                raise DependencyRefusal("unsupported include path spelling")
            result.append(include)
        elif name == "pragma":
            if not re.fullmatch(r"\s*(?:once|warning\s*\([^)]*\))\s*", tail):
                raise DependencyRefusal("unsupported pragma dependency semantics")
        elif name not in harmless:
            raise DependencyRefusal("unsupported preprocessing directive: " + name)
    return result


def candidate(path):
    """Record lexical search position and its current canonical namespace."""
    # abspath/normpath would collapse link/../ before the OS follows link.
    lexical = absolute_spelling(path)
    try:
        resolved = str(Path(lexical).resolve())
        info = Path(lexical).stat()
    except (FileNotFoundError, NotADirectoryError):
        return [lexical, str(Path(lexical).resolve()), "missing"]
    except OSError as error:
        raise DependencyRefusal("include namespace unavailable: " + lexical) from error
    kind = "file" if stat.S_ISREG(info.st_mode) else "directory" if stat.S_ISDIR(info.st_mode) else "other"
    if kind == "other":
        raise DependencyRefusal("non-regular include namespace entry: " + lexical)
    return [lexical, resolved, kind]


def absolute_spelling(path):
    """Anchor relative paths without changing the spelling passed to open()."""
    return path if os.path.isabs(path) else os.path.join(os.getcwd(), path)


def discover(arguments):
    values, roots = command_inputs(arguments)
    if "--varyingdef" not in values:
        raise DependencyRefusal("implicit varying definition is not a dependency proof")
    if any(VOLATILE.search(arg) for arg in arguments):
        raise DependencyRefusal("volatile command macro")
    # shaderc's bx::FilePath-normalized implicit source root and FCPP's raw
    # input spelling have different dot/symlink semantics. Refuse that CLI
    # ambiguity rather than normalize it into a false proof. Literal ../ in an
    # include is safe to retain: FCPP concatenates it and calls fopen directly.
    if any(part in (".", "..") for path in [*roots, values["-f"], values["--varyingdef"]]
           for part in re.split(r"[/\\]", path)):
        raise DependencyRefusal("dot-segment shaderc file/search argument")
    roots = [absolute_spelling(root) for root in roots]
    # Preserve the compiler's lexical includer directory, including a symlinked
    # header's spelling. Canonicalizing before traversal can choose the wrong
    # sibling include. Canonical targets are separate namespace/key witnesses.
    entries = [absolute_spelling(values[key]) for key in ("-f", "--varyingdef")]
    # Pinned shaderc appends the top source directory after ordered -i roots.
    # FCPP looks locally for quoted includes only, using '/' in the raw name;
    # a raw Windows backslash source spelling can fall back to CWD instead.
    # Include both local forms for quotes/angles and recurse ALL existing
    # matches. This is a conservative union, not a claim of first-match parity.
    roots.extend([os.path.dirname(entries[0]), os.getcwd()])
    stack = [(entry, 0) for entry in reversed(entries)]
    files, witnesses, searches = {}, {}, []
    contexts = set()
    total = candidates = namespace_bytes = 0
    while stack:
        path, depth = stack.pop()
        native_directory = os.path.dirname(path)
        # FCPP fpp_hasdirectory uses only the last raw '/', even on Windows.
        # Keep this alongside the native parent: mixed separators can name a
        # different local include namespace. Do not rewrite compiler arguments.
        fcpp_directory = path[:path.rfind("/") + 1] if "/" in path else os.getcwd()
        context = (str(Path(path).resolve()), str(Path(native_directory).resolve()),
                   str(Path(fcpp_directory).resolve()))
        if context in contexts:
            continue
        if depth > MAX_DEPTH or len(files) >= MAX_FILES:
            raise DependencyRefusal("dependency depth/file budget")
        data, witness = source_bytes(Path(path))
        total += len(data)
        if total > MAX_TOTAL:
            raise DependencyRefusal("dependency byte budget")
        files[path] = hashlib.sha256(data).hexdigest()
        witnesses[path] = witness
        contexts.add(context)
        for name in include_names(data):
            if len(searches) >= MAX_EDGES:
                raise DependencyRefusal("include edge budget")
            paths = [os.path.join(native_directory, name)]
            fcpp_candidate = os.path.join(fcpp_directory, name)
            if fcpp_candidate not in paths:
                paths.append(fcpp_candidate)
            paths.extend(os.path.join(root, name) for root in roots)
            candidates += len(paths)
            if candidates > MAX_CANDIDATES:
                raise DependencyRefusal("include candidate budget")
            namespace = [candidate(p) for p in paths]
            namespace_bytes += sum(len(value) for row in namespace for value in row)
            if namespace_bytes > MAX_NAMESPACE:
                raise DependencyRefusal("include namespace byte budget")
            matches = list(dict.fromkeys(p[0] for p in namespace if p[2] == "file"))
            if not matches:
                raise DependencyRefusal("unresolved literal include: " + name)
            searches.append([path, name, namespace, matches])
            stack.extend((match, depth + 1) for match in reversed(matches))
    return ({"entries": [[p, str(Path(p).resolve())] for p in entries],
             "include_roots": [[p, str(Path(p).resolve())] for p in roots],
             "files": sorted(files.items()), "searches": searches}, sorted(witnesses.items()))

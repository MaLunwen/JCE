"""Check the runtime format contracts shared by editor locale tooling."""
from __future__ import annotations

from collections import Counter
import re


# The English string establishes whether a key is a printf format. For example,
# "1% low" and "40% goes to ..." are ordinary UI prose. A space after a
# literal percent must not look like printf's optional space flag and %lo/%g.
PRINTF = re.compile(
    r"%(?:%|(?:[1-9][0-9]*\$)?[-+ #0']*"
    r"(?:[0-9]+|\*(?:[1-9][0-9]*\$)?)?(?:\.(?:[0-9]*|\*(?:[1-9][0-9]*\$)?))?"
    r"(?:hh|ll|I32|I64|[hljztL])?[diouxXfFeEgGaAcspn])"
)
BRACE = re.compile(r"\{(?:[a-zA-Z_][a-zA-Z_0-9.]*|[0-9]+)\}")


def printf_parts(text: str, *, prose: bool) -> tuple[list[str], bool]:
    """Ordered conversion tokens and any unescaped, malformed '%'."""
    conversions = []
    invalid = False
    pos = text.find('%')
    while pos >= 0:
        match = PRINTF.match(text, pos)
        if match is None:
            invalid = True
            pos = text.find('%', pos + 1)
            continue
        directive = match.group()
        if prose and directive.startswith('% '):
            # Digits followed by a spaced percent phrase, or a conversion
            # prefix inside an ordinary word (e.g. "% of" or "% diff").
            if (text[:pos].rstrip()[-1:].isdigit() or
                    (match.end() < len(text) and text[match.end()].isalpha())):
                invalid = True
                pos = text.find('%', pos + 1)
                continue
        if directive != '%%':
            conversions.append(directive)
        pos = text.find('%', match.end())
    return conversions, invalid


# Native dialogs split Qt-style filters at literal ";;" and translate the
# wildcard list in the final ASCII parentheses into SDL/Win32 extensions.
# A wrong extension or group separator changes which files can be selected.
_FILTER_GLOB = r"\*(?:\.(?:\*|[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)*))?"
_FILTER_GROUP = re.compile(
    rf"(?P<name>[^*;\r\n]+?)\((?P<patterns>{_FILTER_GLOB}(?: {_FILTER_GLOB})*)\)"
)


def file_filter_patterns(text: str) -> tuple[str, ...] | None:
    """Return the ordered pattern strings of a complete Qt-style file filter."""
    if not text.endswith(")") or "(*" not in text:
        return None
    patterns = []
    for group in text.split(";;"):
        match = _FILTER_GROUP.fullmatch(group)
        if match is None or not match["name"].strip():
            return None
        patterns.append(match["patterns"])
    return tuple(patterns)


def format_difference(source: str, translated: str) -> str:
    """Compare the source string's file-filter, printf and placeholder contracts."""
    patterns = file_filter_patterns(source)
    if patterns is not None:
        translated_patterns = file_filter_patterns(translated)
        if translated_patterns != patterns:
            return f"file filter patterns {translated_patterns!r}, expected {patterns!r}"

    expected, _ = printf_parts(source, prose=True)
    is_format = bool(expected) or '%%' in source
    actual, malformed = printf_parts(translated, prose=not is_format)
    if expected != actual:
        return f"printf conversions {actual!r}, expected {expected!r}"
    if is_format and malformed:
        return "unescaped or invalid '%' in printf format"
    if Counter(BRACE.findall(source)) != Counter(BRACE.findall(translated)):
        return f"brace placeholders {BRACE.findall(translated)!r}, expected {BRACE.findall(source)!r}"
    return ""

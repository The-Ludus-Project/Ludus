#!/usr/bin/env python3
"""Format Slang with the pinned clang-format, without letting it change a Slang token.

Repository checks import ``format_text``. The editor and the installed SDK run this file as a
program, so all three use one translation, one set of protected ranges and one validation. It
imports the standard library only and also runs with ``python -I -S``.

clang-format reads Slang as C++. Before it runs, constructs that C++ reads differently get
stand-ins of the same width. Afterwards only the whitespace and comments between tokens are taken
from its output, and only when both texts hold the same tokens in the same order. See
docs/architecture/shader-formatting.md#slang-adapter.

Thanks to LLVM, "ClangFormat" and "Clang-Format Style Options", for the standalone tool, the inline
``InheritParentConfig`` base and the ``clang-format off`` markers used here.
https://clang.llvm.org/docs/ClangFormat.html#standalone-tool
https://clang.llvm.org/docs/ClangFormatStyleOptions.html
Thanks to the Slang contributors, "Slang User's Guide", for attributes, ``spirv_asm`` blocks and the
optional semicolon after a type declaration.
https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from typing import NamedTuple

# minimum.clang-format in config/tool_versions.json; test_slang_format.py keeps them equal. A later
# release of the same major is accepted, as in engine.py and the editor.
MINIMUM_CLANG_FORMAT = "23.1.3"
SLANG_SUFFIXES = (".slang", ".slangh")
LUSL_SUFFIXES = (".lusl", ".luslh")
DEFAULT_TIMEOUT_SECONDS = 10.0
MAX_SOURCE_BYTES = 8 * 1024 * 1024
MAX_STYLE_BYTES = 4 * 1024 * 1024
MAX_TOOL_MESSAGE = 2000
# Lines of the leading comment block in which a generator names itself.
GENERATED_HEADER_LINES = 8

# Options that could add, remove, reorder or respell tokens. They follow the project's style, so a
# project cannot turn a protection off.
PROTECTED_STYLE = (
    ("SortIncludes", "{Enabled: false}"),
    ("IncludeBlocks", "Preserve"),
    ("QualifierAlignment", "Leave"),
    ("InsertBraces", "false"),
    ("RemoveBracesLLVM", "false"),
    ("RemoveParentheses", "Leave"),
    ("RemoveSemicolon", "false"),
    ("InsertTrailingCommas", "None"),
    ("EnumTrailingComma", "Leave"),
    ("FixNamespaceComments", "false"),
    ("SortUsingDeclarations", "Never"),
    ("BreakStringLiterals", "false"),
    ("IntegerLiteralSeparator", "{Binary: 0, Decimal: 0, Hex: 0}"),
    ("NumericLiteralCase", "{ExponentLetter: Leave, HexDigit: Leave, Prefix: Leave, Suffix: Leave}"),
)
PROTECTED_KEYS = frozenset(name for name, _ in PROTECTED_STYLE)

STYLE_SOURCE = "Ludus.Slang.StyleSource"
UNSUPPORTED_POLICY = "Ludus.Inheritance.UnsupportedOptions"
DISABLE_MARKER = "Ludus.Overrides.Disable"
ENABLE_MARKER = "Ludus.Overrides.Enable"
UNAVAILABLE_MARKERS = ("Ludus.Overrides.SkipNext", "Ludus.Overrides.KeepLineBreaksNext")
HONORED_OPTIONS = frozenset((STYLE_SOURCE, UNSUPPORTED_POLICY, DISABLE_MARKER, ENABLE_MARKER))
# Guarantees that hold because only whitespace between tokens can change.
HONORED_WHEN_TRUE = frozenset(("Ludus.Declarations.PreserveStructFieldOrder",
                               "Ludus.Comments.PreserveArgumentComments"))
# The closest clang-format option for each shader rule it cannot reproduce exactly.
ALTERNATIVES = (
    ("Ludus.Wrapping.MaxAlignmentColumn", "AlignAfterOpenBracket"),
    ("Ludus.Wrapping.MemberChains", "PenaltyBreakAssignment"),
    ("Ludus.Wrapping.NestedCalls", "PackArguments"),
    ("Ludus.Wrapping.", "PenaltyBreakAssignment"),
    ("Ludus.Declarations.", "AlignConsecutiveDeclarations"),
    ("Ludus.Expressions.MultilineTernary", "BreakBeforeTernaryOperators"),
    ("Ludus.Expressions.ChainedTernary", "BreakBeforeTernaryOperators"),
    ("Ludus.Expressions.", "BreakBeforeBinaryOperators"),
    ("Ludus.Initializers.", "Cpp11BracedListStyle"),
    ("Ludus.Comments.", "ReflowComments"),
)


class SlangFormatError(RuntimeError):
    """Formatting stopped without changing the source; the message names the cause and the repair."""


class StyleRow(NamedTuple):
    """One requested property, as ``luslc format --show-style`` prints it."""

    path: str
    line: int
    key: str
    value: str
    disposition: str


class Style(NamedTuple):
    """An inline clang-format style, the authored override markers and any rules it cannot honor."""

    text: str
    disable: str
    enable: str
    unavailable_markers: tuple[str, ...]
    warnings: tuple[str, ...]


class Edit(NamedTuple):
    """Replace ``source[start:end]``, in characters, with ``text``."""

    start: int
    end: int
    text: str


# --------------------------------------------------------------------------- Style

STYLE_ROW = re.compile(r"^(?P<path>.*?):(?P<line>\d+): (?P<key>[A-Za-z0-9_.]+) = (?P<value>.*?)"
                       r"(?: \[(?P<disposition>translated|protected|inapplicable|unsupported|error)\] .*)?$")
PLAIN_SCALAR = re.compile(r"-?[A-Za-z0-9_][A-Za-z0-9_.]*\Z")


def parse_style_rows(text: str) -> list[StyleRow]:
    """Read the header and rows that ``luslc format --show-style`` and the editor write."""
    rows = []
    for line in text.splitlines()[1:]:
        match = STYLE_ROW.match(line)
        if match is None:
            raise SlangFormatError(f"Unreadable style row '{line[:120]}'. Use the luslc and slang_format.py of one SDK.")
        rows.append(StyleRow(match["path"], int(match["line"]), match["key"], match["value"],
                             match["disposition"] or "compatible"))
    if not rows:
        raise SlangFormatError("The resolved style is empty. Use the luslc and slang_format.py of one SDK.")
    return rows


def _compose(base: str, options: dict) -> str:
    """One inline style. Nested options become flow mappings."""
    def scalar(value):
        if isinstance(value, dict):
            return "{" + ", ".join(f"{name}: {scalar(item)}" for name, item in value.items()) + "}"
        if PLAIN_SCALAR.match(value) or value.startswith("["):
            return value
        return "'" + value.replace("'", "''") + "'"
    entries = [f"BasedOnStyle: {base}"]
    entries += [f"{name}: {scalar(value)}" for name, value in options.items() if name not in PROTECTED_KEYS]
    entries += [f"{name}: {value}" for name, value in PROTECTED_STYLE]
    return "{" + ", ".join(entries) + "}"


def _alternative(key: str) -> str:
    option = next((option for prefix, option in ALTERNATIVES if key.startswith(prefix)), None)
    markers = "keep the authored layout between '// clang-format off' and '// clang-format on'"
    return f"Set {option} for the nearest layout, or {markers}." if option else markers[0].upper() + markers[1:] + "."


def clang_format_style() -> Style:
    """The nearest ``.clang-format``, read by clang-format itself, with the Slang protections added."""
    return Style(_compose("InheritParentConfig", {}), "", "", (), ())


def translate_style(rows: list[StyleRow]) -> Style:
    """An explicit style for the properties that a project's ``.lusl-format`` resolved to.

    The last applicable row of a key wins. Options of an imported ``.clang-format`` that only LUSL
    lacks still apply, because clang-format reads them. Requested shader rules that clang-format
    cannot express are reported; the inherited preset values are not requests.
    """
    options: dict = {}
    values = {}
    requested = {}
    for row in rows:
        if row.disposition in ("protected", "error"):
            continue
        if row.key.startswith("Ludus."):
            values[row.key] = row.value
            if row.line != 0:
                requested[row.key] = row
            continue
        path = row.key.split(".")
        target = options
        for name in path[:-1]:
            if not isinstance(target.get(name), dict):
                target[name] = {}
            target = target[name]
        target[path[-1]] = row.value
    warnings = []
    for key, row in requested.items():
        if key in HONORED_OPTIONS or key in UNAVAILABLE_MARKERS or (key in HONORED_WHEN_TRUE and row.value == "true"):
            continue
        warnings.append(f"{row.path}:{row.line}: clang-format cannot apply {key} = {row.value} to Slang. "
                        + _alternative(key))
    policy = values.get(UNSUPPORTED_POLICY, "Warn")
    if policy == "Error" and warnings:
        raise SlangFormatError("\n".join(warnings))
    style = clang_format_style() if values.get(STYLE_SOURCE) == "ClangFormat" else Style(
        _compose("LLVM", options), "", "", (), tuple(warnings) if policy == "Warn" else ())
    return style._replace(disable=values.get(DISABLE_MARKER, ""), enable=values.get(ENABLE_MARKER, ""),
                          unavailable_markers=tuple(values[key] for key in UNAVAILABLE_MARKERS if key in values))


def keep_comments(style: Style) -> Style:
    """The same style without comment reflow, so a selection can take or leave each gap between tokens."""
    text = re.sub(r"ReflowComments: [^,{}]*, ", "", style.text)
    return style._replace(text=text[:-1] + ", ReflowComments: Never}")


def select_style(rows: list[StyleRow], source: Path, root: Path) -> Style:
    """The style of ``source``: its ``.lusl-format``, else the nearest ``.clang-format``, else Ludus.

    A ``.lusl-format`` can hand Slang back to the ``.clang-format`` with ``Ludus.Slang.StyleSource``.
    Neither search leaves ``root``.
    """
    has_shader_style = any(row.line != 0 for row in rows)
    source_value = next((row.value for row in reversed(rows) if row.key == STYLE_SOURCE), "Shader")
    if has_shader_style is True and source_value != "ClangFormat":
        return translate_style(rows)
    if find_clang_style(source, root) is not None:
        return translate_style(rows) if has_shader_style is True else clang_format_style()
    if has_shader_style is True:
        raise SlangFormatError(f"{STYLE_SOURCE} selects ClangFormat but the project has no .clang-format for "
                               f"{source.name}. Add one, or remove the option to use the shader style.")
    return translate_style(rows)


def find_clang_style(source: Path, root: Path | None = None) -> Path | None:
    """The nearest ``.clang-format`` of ``source``, inside ``root`` when one is given."""
    source = Path(os.path.abspath(source))
    root = Path(os.path.abspath(root)) if root is not None else None
    for directory in source.parents:
        if root is not None and not directory.is_relative_to(root):
            return None
        for name in (".clang-format", "_clang-format"):
            if (directory / name).is_file():
                return directory / name
    return None


# --------------------------------------------------------------------------- Tokens

TOKENS = re.compile(
    r"(?P<space>(?:[ \t\r\f\v\n]|\\\r?\n)+)"
    r"|(?P<comment>//(?:\\\r?\n|[^\r\n]|\r(?!\n))*|/\*.*?(?:\*/|\Z))"
    r'|(?P<literal>R"(?P<delimiter>[^ ()\\\t\r\n]{0,16})\(.*?\)(?P=delimiter)"'
    r'|"(?:\\.|[^"\\\n])*"' r"|'(?:\\.|[^'\\\n])*')"
    r"|(?P<number>\.?[0-9](?:[eEpP][+-]|[A-Za-z0-9_.])*)"
    r"|(?P<word>[A-Za-z_][A-Za-z0-9_]*)"
    r"|(?P<punctuation>.)",
    re.DOTALL,
)
CLANG_MARKER = re.compile(r"(?://[ \t]*clang-format (?P<line>off|on)(?::.*|[ \t\r]*)|"
                          r"/\*[ \t]*clang-format (?P<block>off|on)[ \t]*\*/)\Z", re.DOTALL)
STAND_IN = re.compile(r"/\*\x7f+\*/\Z")
# The rest of these directives is not a token sequence: `<path/file.h>`, or prose with an apostrophe.
OPAQUE_DIRECTIVES = frozenset(("include", "error", "warning", "pragma", "line"))
MULTIPLE_CHARACTER_OPERATORS = frozenset(
    "++ -- << >> <= >= == != && || += -= *= /= %= &= |= ^= :: -> ## // /* */".split())
STATEMENT_KEYWORDS = frozenset(("for", "while", "do", "if", "switch", "return", "case", "default"))
TYPE_KEYWORDS = frozenset(("struct", "class", "enum", "interface"))
VISIBILITY = frozenset(("public", "private", "protected"))


class Unit(NamedTuple):
    """A token that formatting must keep: its place in the source and the text clang-format sees."""

    start: int
    end: int
    kind: str
    text: str
    shown: str
    directive: bool


def scan(source: str) -> list[Unit]:
    """Split source into tokens. Whitespace and ordinary comments stay between them."""
    units = []
    directive = False
    is_line_start = True
    position = 0
    while position < len(source):
        match = TOKENS.match(source, position)
        kind = match.lastgroup if match.lastgroup != "delimiter" else "literal"
        text = match.group()
        position = match.end()
        if kind == "space":
            if "\n" in re.sub(r"\\\r?\n", "", text):
                directive = False
                is_line_start = True
            continue
        if kind == "comment":
            if CLANG_MARKER.match(text) or STAND_IN.match(text):
                units.append(Unit(match.start(), match.end(), "marker" if CLANG_MARKER.match(text) else "stand-in",
                                  text, text, directive))
            continue
        if text == "#" and is_line_start is True:
            directive = True
        is_line_start = False
        units.append(Unit(match.start(), match.end(), kind, text, text, directive))
        if (directive is True and text in OPAQUE_DIRECTIVES and len(units) > 1 and units[-2].text == "#"):
            line = re.compile(r"[ \t]*((?:\\\r?\n|[^\n])*)").match(source, position)
            rest = line[1].rstrip()
            comment = rest.find("//") if text in ("include", "pragma") else -1
            rest = rest[:comment].rstrip() if comment >= 0 else rest
            if rest:
                start = line.start(1)
                units.append(Unit(start, start + len(rest), "opaque", rest, rest, True))
                position = start + len(rest)
    return units


def _line_number(source: str, offset: int) -> int:
    return source.count("\n", 0, offset) + 1


def _matching(units: list[Unit], opening: int) -> int:
    """The index of the bracket that closes ``units[opening]``, or -1."""
    pairs = {"[": "]", "{": "}", "(": ")"}
    stack = []
    for index in range(opening, len(units)):
        text = units[index].text if units[index].kind == "punctuation" else ""
        if text in pairs:
            stack.append(pairs[text])
        elif text in ("]", "}", ")"):
            if not stack or stack.pop() != text:
                return -1
            if not stack:
                return index
    return -1


def _require_balanced(source: str, units: list[Unit]) -> None:
    """Refuse a draft with an unmatched bracket, which would shift the layout of everything after it.

    clang-format's own incomplete status also rejects valid headers of register macros. Each branch
    of a conditional starts from the brackets open at its `#if`.
    """
    pairs = {"[": "]", "{": "}", "(": ")"}
    stack: list[Unit] = []
    branches: list[list[Unit]] = []
    for index, unit in enumerate(units):
        if unit.directive is True:
            if index > 0 and units[index - 1].text == "#":
                if unit.text in ("if", "ifdef", "ifndef"):
                    branches.append(list(stack))
                elif unit.text in ("else", "elif", "elifdef", "elifndef") and branches:
                    stack = list(branches[-1])
                elif unit.text == "endif" and branches:
                    branches.pop()
        elif unit.kind == "punctuation" and unit.text in pairs:
            stack.append(unit)
        elif unit.kind == "punctuation" and unit.text in ("]", "}", ")"):
            if not stack or pairs[stack[-1].text] != unit.text:
                raise SlangFormatError(f"Line {_line_number(source, unit.start)}: '{unit.text}' has no matching opening "
                                       "bracket. Complete the code and format again.")
            stack.pop()
    if stack:
        raise SlangFormatError(f"Line {_line_number(source, stack[-1].start)}: '{stack[-1].text}' has no matching "
                               f"'{pairs[stack[-1].text]}'. Complete the code and format again.")


def _compact_attribute(source: str, units: list[Unit]) -> str:
    """An attribute on one line with a space after each comma. Its other spacing is authored."""
    text = units[0].text
    for previous, unit in zip(units, units[1:]):
        gap = source[previous.end:unit.start]
        if gap.strip() or "\n" in gap:
            return source[units[0].start:units[-1].end]
        if previous.text in ("[", "(") or unit.text in ("]", ")", ","):
            gap = ""
        elif previous.text == ",":
            gap = " "
        text += (" " if gap else "") + unit.text
    return text


def _disabled_flags(units: list[Unit]) -> list[bool]:
    flags = []
    is_disabled = False
    for unit in units:
        if unit.kind == "marker":
            match = CLANG_MARKER.match(unit.shown)
            is_disabled = (match["line"] or match["block"]) == "off"
            flags.append(False)
        else:
            flags.append(is_disabled)
    return flags


def _mark_overrides(source: str, units: list[Unit], style: Style) -> list[Unit]:
    """Show the project's own off/on comments to clang-format as its own markers."""
    shown = {style.disable: "// clang-format off", style.enable: "// clang-format on"}
    shown.pop("", None)
    unavailable = set(style.unavailable_markers) - {""}
    if not any(marker in source for marker in (*shown, *unavailable)):
        return units
    added = []
    open_line = 0
    position = 0
    while position < len(source):
        match = TOKENS.match(source, position)
        position = match.end()
        if match.lastgroup != "comment":
            continue
        text = match.group().rstrip()
        number = _line_number(source, match.start())
        if text in unavailable:
            raise SlangFormatError(f"Line {number}: '{text}' is unavailable for Slang. Put '{style.disable}' before the "
                                   f"code and '{style.enable}' after it to keep its layout.")
        if text not in shown:
            continue
        is_disabling = shown[text].endswith("off")
        if is_disabling is (open_line != 0):
            raise SlangFormatError(f"Line {number}: '{text}' " + (
                f"repeats the marker on line {open_line}. Add '{style.enable}' between them."
                if is_disabling else f"has no '{style.disable}' before it. Remove it or add the opening marker."))
        open_line = number if is_disabling else 0
        added.append(Unit(match.start(), match.start() + len(text), "marker", text, shown[text], False))
    if open_line != 0:
        raise SlangFormatError(f"Line {open_line}: '{style.disable}' is never closed. Add '{style.enable}' after the code.")
    # A project may choose clang-format's own spelling, which scan() has already marked.
    starts = {unit.start for unit in added}
    return sorted([*(unit for unit in units if unit.start not in starts), *added], key=lambda unit: unit.start)


def _present_as_cpp(source: str, units: list[Unit]) -> tuple[list[Unit], set[int]]:
    """Give each construct that C++ reads differently a stand-in.

    Returns the units clang-format is shown and the indices that must start a line. A stand-in
    keeps the width of the text it hides, so wrapped columns stay valid after restoration:

    - An attribute on a declaration becomes a comment. clang-format reads a single-bracket attribute
      as a lambda capture and then breaks the function that follows it incorrectly.
    - `spirv_asm { ... }` becomes one name. Its `%id` operands are not C++ tokens.
    - `public`, `private` and `protected` become comments. C++ reads them as access labels.
    - A type declaration that ends its line gets the semicolon that Slang lets it omit.
    """
    disabled = _disabled_flags(units)
    result = []
    line_starts = set()
    type_braces = set()
    pending_type = False
    index = 0

    def hide(first, last, text):
        width = max(1, max(len(line) for line in text.splitlines()) - len("/**/"))
        result.append(Unit(units[first].start, units[last].end, "stand-in", text, "/*" + "\x7f" * width + "*/",
                           units[first].directive))

    while index < len(units):
        unit = units[index]
        previous = units[index - 1] if index > 0 else None
        starts_element = (previous is None or previous.text in ("{", "}", ";") or previous.kind == "marker"
                          or (previous.directive is True and unit.directive is False)
                          or (result and result[-1].kind == "stand-in"))
        if disabled[index] is True or unit.directive is True:
            result.append(unit)
            index += 1
            continue
        if unit.text == "[" and starts_element and index + 1 < len(units) and units[index + 1].text != "[":
            # Find the end of the whole group: attributes on statements already read correctly.
            group = []
            cursor = index
            while cursor < len(units) and units[cursor].text == "[":
                last = _matching(units, cursor)
                if last < 0:
                    break
                if group and "\n" not in source[units[cursor - 1].end:units[cursor].start]:
                    # Attributes on one line share a stand-in, so `[a][b]` keeps its spacing.
                    group[-1] = (group[-1][0], last)
                else:
                    group.append((cursor, last))
                cursor = last + 1
            following = units[cursor].text if cursor < len(units) else ""
            if group and following not in STATEMENT_KEYWORDS and following not in ("[", "=", "."):
                for first, last in group:
                    if previous is not None and first == index and previous.text in ("{", "}", ";"):
                        line_starts.add(len(result))
                    text = source[units[first].start:units[last].end]
                    hide(first, last, text if any(disabled[first:last + 1])
                         else _compact_attribute(source, units[first:last + 1]))
                index = cursor
                continue
        if unit.text == "spirv_asm" and index + 1 < len(units) and units[index + 1].text == "{":
            last = _matching(units, index + 1)
            if last > 0:
                text = source[unit.start:units[last].end]
                width = max(len(line) for line in text.splitlines())
                result.append(Unit(unit.start, units[last].end, "block", text, "spirv_asm" + "_" * max(0, width - 9),
                                   False))
                index = last + 1
                continue
        if unit.text in VISIBILITY and starts_element and index + 1 < len(units) and units[index + 1].text != ":":
            if previous is not None and previous.text in ("{", "}", ";"):
                line_starts.add(len(result))
            hide(index, index, unit.text)
            index += 1
            continue
        result.append(unit)
        if unit.kind == "word" and unit.text in TYPE_KEYWORDS and starts_element:
            pending_type = True
        elif unit.text in (";", "(", "="):
            pending_type = False
        elif unit.text == "{" and pending_type is True:
            pending_type = False
            last = _matching(units, index)
            if last > 0:
                type_braces.add(last)
        if index in type_braces:
            following = units[index + 1] if index + 1 < len(units) else None
            gap = source[unit.end:following.start if following is not None else len(source)]
            if following is None or (following.text not in (";", ",") and "\n" in gap):
                result.append(Unit(unit.end, unit.end, "added", "", ";", False))
        index += 1
    return result, line_starts


# --------------------------------------------------------------------------- Formatting

def _run(clang_format, arguments, data: bytes, timeout: float) -> bytes:
    try:
        completed = subprocess.run([str(clang_format), *arguments], input=data, capture_output=True, timeout=timeout,
                                   check=False)
    except subprocess.TimeoutExpired as error:
        raise SlangFormatError(f"clang-format did not finish in {timeout:g} seconds. Retry, or choose another "
                               "clang-format executable.") from error
    except OSError as error:
        raise SlangFormatError(f"clang-format could not start: {error}. {_setup_repair()}") from error
    if completed.returncode != 0:
        message = completed.stderr.decode("utf-8", errors="replace").strip()[:MAX_TOOL_MESSAGE]
        raise SlangFormatError(message or f"clang-format failed with exit code {completed.returncode}. {_setup_repair()}")
    return completed.stdout


def _setup_repair() -> str:
    return (f"Install clang-format {MINIMUM_CLANG_FORMAT} or a later release of that major version, or choose its "
            "executable.")


def read_version(clang_format, timeout: float = DEFAULT_TIMEOUT_SECONDS) -> str:
    """The tool's version line. Raises when it is not the pinned major at the pinned release or later."""
    text = _run(clang_format, ["--version"], b"", timeout).decode("utf-8", errors="replace").strip()
    match = re.search(r"(?:^|\s)clang-format version (\d+)\.(\d+)\.(\d+)(?=$|[\s(\-+~])", text)
    pinned = tuple(int(part) for part in MINIMUM_CLANG_FORMAT.split("."))
    actual = tuple(int(part) for part in match.groups()) if match else ()
    if not actual or actual[0] != pinned[0] or actual < pinned:
        raise SlangFormatError(f"'{text[:120]}' is not a supported formatter. {_setup_repair()}")
    return text


def is_generated(source: str) -> bool:
    """True when the leading comments say that a tool wrote the file and owns its layout."""
    for line in source.lstrip("\ufeff").splitlines()[:GENERATED_HEADER_LINES]:
        text = line.strip()
        if text and not text.startswith(("//", "/*", "*")):
            return False
        if "@generated" in text or re.search(r"\bgenerated\b.*\bdo not edit\b", text, re.IGNORECASE):
            return True
    return False


def _comment_text(gap: str) -> str:
    """What a gap's comments say, ignoring layout: whitespace, comment marks and line continuations."""
    return re.sub(r"[\s/*]+", "", re.sub(r"\\\r?\n", "", gap))


def _fuses(left: str, right: str) -> bool:
    if left == "" or right == "":
        return False
    if (left[-1].isalnum() or left[-1] == "_") and (right[0].isalnum() or right[0] == "_"):
        return True
    return left[-1] + right[0] in MULTIPLE_CHARACTER_OPERATORS


def _ends_line(gap: str) -> bool:
    return "\n" in re.sub(r"\\\r?\n", "", gap)


def _layout_edits(source: str, shown: list[Unit], output: str) -> list[Edit]:
    """The gaps that differ, once the output is proven to hold the same tokens."""
    formatted = scan(output)
    disabled = _disabled_flags(shown)

    def reject(index):
        unit = shown[min(index, len(shown) - 1)]
        raise SlangFormatError(f"Line {_line_number(source, unit.start)}: clang-format would change the code near "
                               f"'{unit.text.splitlines()[0][:60] if unit.text else source[unit.start - 1:unit.start]}'. "
                               "Keep this part between '// clang-format off' and '// clang-format on', then retry.")

    for index, unit in enumerate(shown):
        if index >= len(formatted):
            reject(index)
        other = formatted[index]
        same = ("".join(unit.shown.split()) == "".join(other.text.split()) if unit.kind == "opaque"
                else unit.shown == other.text)
        if same is False or unit.directive != other.directive:
            reject(index)
    if len(formatted) != len(shown):
        reject(len(shown))
    edits = []
    position = 0
    pending = ""
    for index in range(len(shown) + 1):
        is_last = index == len(shown)
        end = len(source) if is_last else shown[index].start
        before = source[position:end]
        after = output[formatted[index - 1].end if index > 0 else 0:len(output) if is_last else formatted[index].start]
        if is_last is False and shown[index].kind == "added":
            # The semicolon exists only in the text clang-format saw.
            pending = after
            continue
        after = pending + after
        pending = ""
        neighbours = 0 < index < len(shown)
        is_kept = (is_last is False and disabled[index]) or (is_last and index > 0 and disabled[index - 1])
        if is_kept is False:
            if _comment_text(before) != _comment_text(after):
                reject(index)
            if neighbours and (shown[index - 1].directive or shown[index].directive) and (
                    _ends_line(before) != _ends_line(after)):
                reject(index)
            if neighbours and _fuses(shown[index - 1].text, shown[index].text) and (before == "") != (after == ""):
                # `Outer<Inner<T> >` can close up; every other change here joins or splits an operator.
                if not (after == "" and shown[index - 1].shown == ">" and shown[index].shown == ">"):
                    reject(index)
            if before != after:
                edits.append(Edit(position, end, after))
        if is_last is False:
            unit = shown[index]
            if is_kept is False and source[unit.start:unit.end] != unit.text:
                edits.append(Edit(unit.start, unit.end, unit.text))
            position = unit.end
    return edits


def compute_edits(source: str, filename, clang_format, style: Style, timeout: float = DEFAULT_TIMEOUT_SECONDS) -> list[Edit]:
    """The layout edits for one Slang source, in ascending order. Nothing else in the source changes."""
    if "\x7f" in source or "\0" in source:
        raise SlangFormatError("The source holds a control character that formatting reserves. Remove it and retry.")
    units = scan(source)
    if not units:
        return []
    _require_balanced(source, units)
    units, line_starts = _present_as_cpp(source, _mark_overrides(source, units, style))
    pieces = []
    position = 0
    for index, unit in enumerate(units):
        gap = source[position:unit.start]
        if index in line_starts and "\n" not in gap:
            gap += "\n"
        pieces += [gap, unit.shown]
        position = unit.end
    presented = "".join([*pieces, source[position:]])
    output = _run(clang_format, [f"--style={style.text}", f"--assume-filename={filename}", "--fallback-style=none"],
                  presented.encode("utf-8"), timeout)
    return _layout_edits(source, units, output.decode("utf-8"))


def apply_edits(source: str, edits: list[Edit]) -> str:
    pieces = []
    position = 0
    for edit in edits:
        pieces += [source[position:edit.start], edit.text]
        position = edit.end
    return "".join([*pieces, source[position:]])


def format_text(source: str, filename, clang_format, style: Style | None = None,
                timeout: float = DEFAULT_TIMEOUT_SECONDS) -> str:
    """Format one Slang source. A generated source is returned unchanged: its generator owns the layout.

    Without a style, the nearest ``.clang-format`` applies. Raises SlangFormatError, naming the
    repair, instead of returning a partial result.
    """
    require_slang(filename)
    if is_generated(source) is True:
        return source
    return apply_edits(source, compute_edits(source, filename, clang_format, style or clang_format_style(), timeout))


def require_slang(filename) -> None:
    """Refuse other languages. LUSL must never reach a C++ parser."""
    suffix = Path(filename).suffix.lower()
    if suffix in LUSL_SUFFIXES:
        raise SlangFormatError(f"{Path(filename).name} is LUSL, which has its own formatter. Run 'luslc format'.")
    if suffix not in SLANG_SUFFIXES:
        raise SlangFormatError(f"{Path(filename).name} is not a Slang source. Expected .slang or .slangh.")


# --------------------------------------------------------------------------- Command line

def replacements_xml(source: str, edits: list[Edit]) -> bytes:
    """clang-format's replacement document, with byte offsets into the UTF-8 source."""
    escapes = {"&": "&amp;", "<": "&lt;", ">": "&gt;", "\n": "&#10;", "\r": "&#13;"}
    lines = ["<?xml version='1.0'?>", "<replacements xml:space='preserve' incomplete_format='false'>"]
    offset = 0
    position = 0
    for edit in edits:
        offset += len(source[position:edit.start].encode("utf-8"))
        length = len(source[edit.start:edit.end].encode("utf-8"))
        text = "".join(escapes.get(character, character) for character in edit.text)
        lines.append(f"<replacement offset='{offset}' length='{length}'>{text}</replacement>")
        offset += length
        position = edit.end
    return "\n".join([*lines, "</replacements>", ""]).encode("utf-8")


def inspect_style(luslc, root: Path, source: Path, timeout: float) -> list[StyleRow]:
    """Resolve the project's style with the shared resolver in luslc."""
    relative = os.path.relpath(source, root).replace(os.sep, "/")
    try:
        completed = subprocess.run([str(luslc), "format", "--root", str(root), "--show-style", relative],
                                   capture_output=True, timeout=timeout, check=False)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise SlangFormatError(f"luslc could not resolve the project style: {error}. Repair the SDK or pass --luslc.") from error
    if completed.returncode != 0:
        raise SlangFormatError(completed.stderr.decode("utf-8", errors="replace").strip()[:MAX_TOOL_MESSAGE]
                               or "luslc could not resolve the project style.")
    return parse_style_rows(completed.stdout.decode("utf-8"))


def select_ranges(luslc, root: Path, source: Path, ranges: list[str], layout: str, timeout: float) -> bytes:
    """``source`` with only the statements in ``ranges`` laid out as in ``layout``.

    luslc owns the selection rules, the repairs it prints and the check that no token changed, so LUSL and
    Slang ranges mean the same.
    """
    relative = os.path.relpath(source, root).replace(os.sep, "/")
    arguments = [argument for value in ranges for argument in ("--range", value)]
    try:
        completed = subprocess.run([str(luslc), "format", "--root", str(root), *arguments, "--layout-stdin", relative],
                                   input=layout.encode("utf-8"), capture_output=True, timeout=timeout, check=False)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise SlangFormatError(f"luslc could not select the ranges: {error}. Repair the SDK or pass --luslc.") from error
    if completed.returncode != 0:
        raise SlangFormatError(completed.stderr.decode("utf-8", errors="replace").strip()[:MAX_TOOL_MESSAGE]
                               or "luslc could not select the ranges.")
    return completed.stdout


def find_luslc(explicit=None) -> str | None:
    """The explicit luslc, $LUDUS_LUSLC, or bin/luslc of the SDK this file is installed in."""
    for candidate in (explicit, os.environ.get("LUDUS_LUSLC")):
        if candidate:
            return candidate
    name = "luslc.exe" if os.name == "nt" else "luslc"
    return next((str(parent / "bin" / name) for parent in Path(__file__).resolve().parents
                 if (parent / "bin" / name).is_file()), None)


def find_clang_format() -> str:
    major = MINIMUM_CLANG_FORMAT.split(".")[0]
    from shutil import which
    found = which(f"clang-format-{major}") or which("clang-format")
    if found is None:
        raise SlangFormatError(f"clang-format was not found. {_setup_repair()}")
    return found


def _decode(data: bytes, name: str) -> str:
    if len(data) > MAX_SOURCE_BYTES:
        raise SlangFormatError(f"{name} is larger than {MAX_SOURCE_BYTES // (1024 * 1024)} MiB.")
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError as error:
        raise SlangFormatError(f"{name} is not UTF-8 at byte {error.start}. Convert it to UTF-8 and retry.") from error


def _write(path: Path, data: bytes) -> None:
    """Replace a source atomically, keeping its permissions."""
    descriptor, temporary = tempfile.mkstemp(prefix=".slang-format-", dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
        os.chmod(temporary, path.stat().st_mode & 0o7777)
        os.replace(temporary, path)
    except OSError:
        Path(temporary).unlink(missing_ok=True)
        raise


def _resolve_file_style(options, path: Path, root: Path) -> Style:
    luslc = find_luslc(options.luslc)
    if luslc is not None:
        return select_style(inspect_style(luslc, root, path, options.timeout), path, root)
    if any((directory / ".lusl-format").is_file() for directory in path.parents if directory.is_relative_to(root)):
        raise SlangFormatError("This project has a .lusl-format, which luslc resolves. Pass --luslc or set LUDUS_LUSLC.")
    if find_clang_style(path, root) is None:
        raise SlangFormatError("The Ludus preset comes from luslc. Pass --luslc, set LUDUS_LUSLC or add a .clang-format.")
    return clang_format_style()


def _own_process_tree() -> None:
    """Let the editor stop clang-format together with this process, which alone enforces its deadline.

    On Unix this process leads a group that the editor kills. On Windows it joins a job that ends when
    its only handle closes, which happens however this process stops. Children join the job too.
    """
    if os.name != "nt":
        try:
            os.setsid()
        except PermissionError:
            pass  # Already a group leader, as when a shell starts the tool.
        return
    import ctypes
    from ctypes import wintypes

    class BasicLimit(ctypes.Structure):
        _fields_ = [("process_time", ctypes.c_longlong), ("job_time", ctypes.c_longlong), ("flags", wintypes.DWORD),
                    ("minimum_working_set", ctypes.c_size_t), ("maximum_working_set", ctypes.c_size_t),
                    ("active_process_limit", wintypes.DWORD), ("affinity", ctypes.c_size_t),
                    ("priority", wintypes.DWORD), ("scheduling_class", wintypes.DWORD)]

    class ExtendedLimit(ctypes.Structure):
        _fields_ = [("basic", BasicLimit), ("io_counters", ctypes.c_ulonglong * 6), ("process_memory", ctypes.c_size_t),
                    ("job_memory", ctypes.c_size_t), ("peak_process_memory", ctypes.c_size_t),
                    ("peak_job_memory", ctypes.c_size_t)]

    kill_on_job_close = 0x2000
    extended_limit_information = 9
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateJobObjectW.restype = wintypes.HANDLE
    kernel.CreateJobObjectW.argtypes = (ctypes.c_void_p, wintypes.LPCWSTR)
    kernel.SetInformationJobObject.argtypes = (wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)
    kernel.GetCurrentProcess.restype = wintypes.HANDLE
    kernel.AssignProcessToJobObject.argtypes = (wintypes.HANDLE, wintypes.HANDLE)
    # The handle is not inherited and is left open on purpose: this process closes it by ending.
    job = kernel.CreateJobObjectW(None, None)
    limits = ExtendedLimit()
    limits.basic.flags = kill_on_job_close
    if (not job or not kernel.SetInformationJobObject(job, extended_limit_information, ctypes.byref(limits),
                                                      ctypes.sizeof(limits))
            or not kernel.AssignProcessToJobObject(job, kernel.GetCurrentProcess())):
        raise SlangFormatError(f"Windows could not supervise clang-format (error {ctypes.get_last_error()}). "
                               "Restart the editor and format again.")


def _format_document(options) -> int:
    """The editor's protocol: resolved style rows, then the draft, on stdin; XML or UTF-8 on stdout."""
    data = sys.stdin.buffer.read(MAX_STYLE_BYTES + MAX_SOURCE_BYTES + 1)
    path = Path(options.assume_filename)
    require_slang(path)
    source = _decode(data[options.style_bytes:], path.name)
    if is_generated(source) is True:
        raise SlangFormatError(f"{path.name} is generated. Edit the source its header names and regenerate it.")
    style = select_style(parse_style_rows(_decode(data[:options.style_bytes], "The style")), path, Path(options.root))
    if options.keep_comments is True:
        style = keep_comments(style)
    edits = compute_edits(source, path, options.clang_format, style, options.timeout)
    for warning in style.warnings:
        print(warning, file=sys.stderr)
    if options.verified_layout:
        sys.stdout.buffer.write(apply_edits(source, edits).encode("utf-8"))
    else:
        sys.stdout.buffer.write(replacements_xml(source, edits))
    return 0


def _format_files(options) -> int:
    root = Path(os.path.abspath(options.root))
    status = 0
    warnings = set()
    for name in options.sources:
        path = Path(os.path.abspath(root / name))
        try:
            require_slang(path)
            if not path.is_relative_to(root):
                raise SlangFormatError("The source is outside --root.")
            source = _decode(path.read_bytes(), path.name)
            if is_generated(source) is True:
                print(f"{name}: skipped; it is generated and its generator owns the layout", file=sys.stderr)
                continue
            style = _resolve_file_style(options, path, root)
            warnings.update(dict.fromkeys(style.warnings))
            if options.ranges:
                style = keep_comments(style)
            formatted = apply_edits(source, compute_edits(source, path, options.clang_format, style, options.timeout))
            result = formatted.encode("utf-8")
            if options.ranges:
                luslc = find_luslc(options.luslc)
                if luslc is None:
                    raise SlangFormatError("--range needs luslc to find the statements. Pass --luslc or set LUDUS_LUSLC.")
                result = select_ranges(luslc, root, path, options.ranges, formatted, options.timeout)
            is_changed = result != source.encode("utf-8")
            if options.write is True:
                if is_changed is True:
                    _write(path, result)
            elif options.check is True:
                if is_changed is True:
                    print(f"{name}: not formatted; run slang_format.py --write", file=sys.stderr)
                    status = 1
            else:
                sys.stdout.buffer.write(result)
        except (SlangFormatError, OSError) as error:
            print(f"{name}: {error}", file=sys.stderr)
            status = 1
    for warning in sorted(warnings):
        print(warning, file=sys.stderr)
    return status


def main(arguments=None) -> int:
    parser = argparse.ArgumentParser(description="Format Slang sources with the pinned clang-format.")
    parser.add_argument("--version", action="store_true", help="check and print the clang-format version")
    parser.add_argument("--clang-format", help="clang-format executable; found on PATH by default")
    parser.add_argument("--luslc", help="luslc that resolves the project style; default LUDUS_LUSLC, then this SDK's")
    parser.add_argument("--root", default=".", help="project root; style files above it are ignored")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS, help="seconds for each tool run")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="report sources that are not formatted")
    mode.add_argument("--write", action="store_true", help="format sources in place")
    mode.add_argument("--assume-filename", help="format a draft from stdin and print replacement XML")
    parser.add_argument("--style-bytes", type=int, default=0, help="bytes of resolved style rows before the draft")
    parser.add_argument("--verified-layout", action="store_true",
                        help="verify the tool and return the formatted draft instead of replacement XML")
    parser.add_argument("--keep-comments", action="store_true", help="leave comment text and line breaks as they are")
    parser.add_argument("--range", action="append", dest="ranges", metavar="OFFSET:LENGTH",
                        help="format the complete statements in LENGTH bytes at byte OFFSET, or the statement at OFFSET "
                             "when LENGTH is 0, and leave the rest of the one source as it is; can be repeated")
    parser.add_argument("sources", nargs="*", help="Slang sources, relative to --root")
    options = parser.parse_args(arguments)
    if options.timeout <= 0 or options.style_bytes < 0 or options.style_bytes > MAX_STYLE_BYTES:
        parser.error("--timeout must be positive and --style-bytes within its limit")
    if options.ranges and (options.assume_filename is not None or len(options.sources) != 1):
        parser.error("--range takes one Slang source and no --assume-filename")
    try:
        if options.assume_filename is not None or options.version is True:
            _own_process_tree()
        options.clang_format = options.clang_format or find_clang_format()
        if options.version is True:
            print(read_version(options.clang_format, options.timeout))
            return 0
        if options.assume_filename is not None:
            if options.verified_layout:
                read_version(options.clang_format, options.timeout)
            return _format_document(options)
        if not options.sources:
            parser.error("name at least one Slang source")
        read_version(options.clang_format, options.timeout)
        return _format_files(options)
    except SlangFormatError as error:
        print(error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

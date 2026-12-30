"""Ludus design tokens: one JSON source for the Editor, the init window, the browser editor and the wiki.

``config/design-tokens.json`` owns every colour, spacing, radius and size token and the
contrast pairs that must hold. Consumers:

* the Qt editor reads a header generated from the JSON at configure time
  (``apps/editor/src/internal/design_tokens.h.in``);
* ``init_theme`` builds its palettes from ``colour`` and ``spacing``;
* the browser editor's ``editor.css`` carries a generated block of CSS custom
  properties between the ``BEGIN``/``END`` markers below;
* the wiki's ``wiki.css`` carries a generated block with the accent colours of its
  light and dark schemes.

Refresh both stylesheets with ``python3 scripts/python/design_tokens.py --write``;
``--check`` (and the unit test) fails when either is stale.

Colour names are ``role.name`` (for example ``surface.workspace``); each has a
``dark`` and a ``light`` value as ``#rrggbb``. ``highContrast`` lists replacement
values per appearance for the tokens that change when the system asks for more
contrast; every contrast pair also holds its ``highContrastMinimum`` there.
Every colour must sit in at least one contrast pair, or carry a
``contrastExempt`` reason when it is decorative or only drawn on inactive
controls, so a new token cannot skip the WCAG check.
``type`` holds font-size multipliers of the system font.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
TOKEN_FILE = REPOSITORY_ROOT / "config" / "design-tokens.json"
BROWSER_STYLESHEET = REPOSITORY_ROOT / "apps" / "editor" / "browser" / "editor.css"
WIKI_STYLESHEET = REPOSITORY_ROOT / "docs" / "wiki" / "assets" / "wiki.css"

DARK = "dark"
LIGHT = "light"
APPEARANCES = (DARK, LIGHT)
# Thanks to Rune Madsen, "What is a design system?", Programming Design Systems: define a design's rules once so
# every product draws from them. https://programmingdesignsystems.com/what-is-a-design-system/
# Ludus generates each consumer from the token file and checks it, where the chapter describes manuals and code.
# The wiki keeps the Material theme's reading surfaces, so it takes only the accents and the text drawn on them.
WIKI_COLOURS = ("accent.primary", "accent.primaryActive", "accent.onPrimary")
WIKI_SCHEMES = ((LIGHT, "default"), (DARK, "slate"))

BEGIN_MARKER = "/* BEGIN generated design tokens (scripts/python/design_tokens.py --write) */"
END_MARKER = "/* END generated design tokens */"

COLOUR_PATTERN = re.compile(r"^#[0-9a-f]{6}$")
NAME_PATTERN = re.compile(r"^[a-z]+\.[a-zA-Z]+$")
LINEAR_THRESHOLD = 0.03928
LINEAR_DIVISOR = 12.92
GAMMA_OFFSET = 0.055
GAMMA_SCALE = 1.055
GAMMA_EXPONENT = 2.4
FLARE = 0.05
LUMINANCE_WEIGHTS = (0.2126, 0.7152, 0.0722)
CHANNEL_MAXIMUM = 255.0
CHANNEL_OFFSETS = (1, 3, 5)


class TokenError(ValueError):
    """The token file is malformed."""


def load(path: Path = TOKEN_FILE) -> dict:
    """Read and validate the token file."""
    document = json.loads(path.read_text(encoding="utf-8"))
    validate(document)
    return document


def validate(document: dict) -> None:
    """Raise ``TokenError`` unless names, colours and contrast pairs are well formed."""
    colours = document.get("colours")
    if not isinstance(colours, dict) or not colours:
        raise TokenError("colours must be a non-empty object")
    for name, entry in colours.items():
        if NAME_PATTERN.match(name) is None:
            raise TokenError(f"colour name '{name}' must look like role.name")
        for appearance in APPEARANCES:
            value = entry.get(appearance, "")
            if COLOUR_PATTERN.match(value) is None:
                raise TokenError(f"colour '{name}' {appearance} value '{value}' must be #rrggbb in lowercase")
    for appearance in APPEARANCES:
        for name, value in document.get("highContrast", {}).get(appearance, {}).items():
            if name not in colours:
                raise TokenError(f"highContrast {appearance} names unknown colour '{name}'")
            if COLOUR_PATTERN.match(value) is None:
                raise TokenError(f"highContrast {appearance} '{name}' value '{value}' must be #rrggbb in lowercase")
    for role, scale in document.get("type", {}).items():
        if not isinstance(scale, (int, float)) or not 0.5 <= scale <= 3:
            raise TokenError(f"type role '{role}' needs a scale between 0.5 and 3")
    for pair in document.get("contrast", []):
        for role in ("foreground", "background"):
            if pair.get(role) not in colours:
                raise TokenError(f"contrast pair '{pair.get('label')}' names unknown colour '{pair.get(role)}'")
        if not isinstance(pair.get("minimum"), (int, float)) or pair["minimum"] < 1:
            raise TokenError(f"contrast pair '{pair.get('label')}' needs a minimum of at least 1")
    checked = {pair.get(role) for pair in document.get("contrast", []) for role in ("foreground", "background")}
    for name, entry in colours.items():
        exemption = entry.get("contrastExempt")
        if exemption is not None and (not isinstance(exemption, str) or not exemption.strip()):
            raise TokenError(f"colour '{name}' contrastExempt must give the reason as text")
        if name not in checked and exemption is None:
            raise TokenError(f"colour '{name}' is in no contrast pair; add the pairs it is drawn in, "
                             "or a contrastExempt reason when it is decorative or inactive")
        if name in checked and exemption is not None:
            raise TokenError(f"colour '{name}' is both checked and contrastExempt; remove the exemption")
    for group in ("spacing", "radius", "size"):
        if not all(isinstance(value, int) and value > 0 for value in document.get(group, {}).values()):
            raise TokenError(f"{group} values must be positive integers")


def colour(document: dict, name: str, appearance: str, is_high_contrast: bool = False) -> str:
    """Return ``#rrggbb`` of token ``name`` for ``appearance``, with high-contrast replacements when asked."""
    if is_high_contrast:
        replacement = document.get("highContrast", {}).get(appearance, {}).get(name)
        if replacement is not None:
            return replacement
    return document["colours"][name][appearance]


def relative_luminance(value: str) -> float:
    """WCAG 2 relative luminance of ``#rrggbb``."""
    channels = [int(value[index:index + 2], 16) / CHANNEL_MAXIMUM for index in CHANNEL_OFFSETS]
    linear = [c / LINEAR_DIVISOR if c <= LINEAR_THRESHOLD else ((c + GAMMA_OFFSET) / GAMMA_SCALE) ** GAMMA_EXPONENT
              for c in channels]
    return sum(weight * channel for weight, channel in zip(LUMINANCE_WEIGHTS, linear))


def contrast_ratio(first: str, second: str) -> float:
    lighter, darker = sorted((relative_luminance(first), relative_luminance(second)), reverse=True)
    return (lighter + FLARE) / (darker + FLARE)


def failing_pairs(document: dict) -> list[str]:
    """Descriptions of every contrast pair that fails in either appearance, normal or high contrast."""
    failures = []
    for appearance in APPEARANCES:
        for is_high_contrast in (False, True):
            for pair in document["contrast"]:
                minimum = pair.get("highContrastMinimum", pair["minimum"]) if is_high_contrast else pair["minimum"]
                ratio = contrast_ratio(colour(document, pair["foreground"], appearance, is_high_contrast),
                                       colour(document, pair["background"], appearance, is_high_contrast))
                if ratio < minimum:
                    mode = f"{appearance} high contrast" if is_high_contrast else appearance
                    failures.append(f"{mode}: {pair['label']} is {ratio:.2f}:1, needs {minimum}:1")
    return failures


def css_variable(name: str) -> str:
    """``surface.workspace`` becomes ``--ludus-surface-workspace``; camelCase words are hyphenated."""
    return "--ludus-" + re.sub(r"(?<=[a-z])(?=[A-Z])", "-", name.replace(".", "-")).lower()


def render_css(document: dict) -> str:
    """The generated block, markers included, with dark values by default and light ones on request.

    Each high-contrast block names its colour scheme, so a colour replaced for one appearance keeps its
    normal value in the other, as ``colour`` and the contrast pairs assume.
    """
    # Thanks to Patrick Clancey, "Mobile-First CSS: Is It Time for a Rethink?", A List Apart, "Closed media
    # query ranges in practice": bound an exception to the range it is for instead of overriding it later.
    # https://alistapart.com/article/mobile-first-css-is-it-time-for-a-rethink/
    # Ludus applies the idea to colour schemes; the article discusses viewport widths.
    def declarations(appearance: str, indent: str, is_high_contrast: bool = False) -> list[str]:
        names = document["colours"]
        if is_high_contrast:
            names = [name for name in names if name in document.get("highContrast", {}).get(appearance, {})]
        return [f"{indent}{css_variable(name)}: {colour(document, name, appearance, is_high_contrast)};"
                for name in names]

    lines = [BEGIN_MARKER, ":root {", "  color-scheme: dark light;"]
    lines += declarations(DARK, "  ")
    lines += [f"  --ludus-space-{re.sub(r'(?<=[a-z])(?=[A-Z])', '-', key).lower()}: {value}px;"
              for key, value in document["spacing"].items()]
    lines += [f"  --ludus-radius-{key}: {value}px;" for key, value in document["radius"].items()]
    lines += [f"  --ludus-size-{key}: {value}px;" for key, value in document.get("size", {}).items()]
    lines += ["}", "@media (prefers-color-scheme: light) {", "  :root {"]
    lines += declarations(LIGHT, "    ")
    lines += ["  }", "}", "@media (prefers-contrast: more) and (prefers-color-scheme: dark) {", "  :root {"]
    lines += declarations(DARK, "    ", True)
    lines += ["  }", "}", "@media (prefers-contrast: more) and (prefers-color-scheme: light) {", "  :root {"]
    lines += declarations(LIGHT, "    ", True)
    lines += ["  }", "}", END_MARKER]
    return "\n".join(lines) + "\n"


def render_wiki_css(document: dict) -> str:
    """The wiki's generated block, markers included: ``WIKI_COLOURS`` for each Material colour scheme."""
    lines = [BEGIN_MARKER]
    for is_high_contrast in (False, True):
        indent = "  " if is_high_contrast else ""
        if is_high_contrast:
            lines.append("@media (prefers-contrast: more) {")
        for appearance, scheme in WIKI_SCHEMES:
            lines.append(f'{indent}[data-md-color-scheme="{scheme}"] {{')
            lines += [f"{indent}  {css_variable(name)}: {colour(document, name, appearance, is_high_contrast)};"
                      for name in WIKI_COLOURS]
            lines.append(f"{indent}}}")
        if is_high_contrast:
            lines.append("}")
    lines.append(END_MARKER)
    return "\n".join(lines) + "\n"


# Each stylesheet with a generated block and the function that renders it.
STYLESHEETS = ((BROWSER_STYLESHEET, render_css), (WIKI_STYLESHEET, render_wiki_css))


def stylesheet_is_current(block: str, stylesheet: str) -> bool:
    """Whether ``stylesheet`` carries exactly the generated ``block``."""
    start = stylesheet.find(BEGIN_MARKER)
    end = stylesheet.find(END_MARKER)
    if start < 0 or end < start:
        return False
    return stylesheet[start:end + len(END_MARKER)] + "\n" == block


def write_stylesheet(block: str, path: Path) -> bool:
    """Replace the generated block in ``path`` with ``block``; return whether the file changed."""
    stylesheet = path.read_text(encoding="utf-8")
    start = stylesheet.find(BEGIN_MARKER)
    end = stylesheet.find(END_MARKER)
    if start < 0 or end < start:
        updated = block + stylesheet
    else:
        updated = stylesheet[:start] + block + stylesheet[end + len(END_MARKER) + 1:]
    path.write_text(updated, encoding="utf-8")
    return updated != stylesheet


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--check", action="store_true", help="fail when a contrast pair or a stylesheet is out of date")
    action.add_argument("--write", action="store_true", help="refresh the generated blocks in editor.css and wiki.css")
    arguments = parser.parse_args(argv)
    document = load()
    if arguments.write:
        for path, render in STYLESHEETS:
            print("updated" if write_stylesheet(render(document), path) else "already current", path)
        return 0
    problems = failing_pairs(document)
    problems += [f"{path} is stale; run scripts/python/design_tokens.py --write" for path, render in STYLESHEETS
                 if stylesheet_is_current(render(document), path.read_text(encoding="utf-8")) is False]
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())

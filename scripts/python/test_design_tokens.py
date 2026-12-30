"""config/design-tokens.json: well formed, contrast holds, and every consumer reads it."""
from __future__ import annotations

import json
import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import design_tokens  # noqa: E402
import init_theme  # noqa: E402


class TokenFileTests(unittest.TestCase):
    def setUp(self):
        self.document = design_tokens.load()

    def test_contrast_pairs_hold_in_both_appearances(self):
        self.assertEqual(design_tokens.failing_pairs(self.document), [])

    def test_malformed_tokens_are_rejected(self):
        bad_name = json.loads(json.dumps(self.document))
        bad_name["colours"]["surface"] = bad_name["colours"].pop("surface.workspace")
        with self.assertRaises(design_tokens.TokenError):
            design_tokens.validate(bad_name)
        bad_value = json.loads(json.dumps(self.document))
        bad_value["colours"]["surface.panel"]["dark"] = "#FFF"
        with self.assertRaises(design_tokens.TokenError):
            design_tokens.validate(bad_value)
        unknown = json.loads(json.dumps(self.document))
        unknown["contrast"][0]["foreground"] = "text.missing"
        with self.assertRaises(design_tokens.TokenError):
            design_tokens.validate(unknown)

    def test_a_failing_pair_is_reported(self):
        document = json.loads(json.dumps(self.document))
        document["colours"]["text.primary"]["dark"] = document["colours"]["surface.panel"]["dark"]
        self.assertTrue(any("dark" in failure for failure in design_tokens.failing_pairs(document)))

    def test_every_colour_is_checked_or_exempt(self):
        unchecked = json.loads(json.dumps(self.document))
        unchecked["colours"]["text.unchecked"] = {"dark": "#123456", "light": "#654321", "use": "Nothing"}
        with self.assertRaisesRegex(design_tokens.TokenError, "no contrast pair"):
            design_tokens.validate(unchecked)
        exempt = json.loads(json.dumps(unchecked))
        exempt["colours"]["text.unchecked"]["contrastExempt"] = "Decorative"
        design_tokens.validate(exempt)
        blank = json.loads(json.dumps(unchecked))
        blank["colours"]["text.unchecked"]["contrastExempt"] = " "
        with self.assertRaisesRegex(design_tokens.TokenError, "reason"):
            design_tokens.validate(blank)
        both = json.loads(json.dumps(self.document))
        both["colours"]["text.primary"]["contrastExempt"] = "Not really"
        with self.assertRaisesRegex(design_tokens.TokenError, "both checked"):
            design_tokens.validate(both)

    def test_widget_pairs_meet_wcag_aa(self):
        # Pairs the editor style draws beyond plain text on a surface: focus ring and edges on raised controls,
        # text and the ring on a selected row, and status text on its own banner.
        labels = {pair["label"]: pair for pair in self.document["contrast"]}
        for label, minimum in (("Accent text, links and focus ring on raised", 4.5),
                               ("Control edge on raised", 3),
                               ("Focus ring on a selected row", 3),
                               ("Secondary text on a selected row", 4.5),
                               ("Hint text on a selected row", 4.5),
                               ("Danger text on the error banner", 4.5)):
            with self.subTest(pair=label):
                self.assertIn(label, labels)
                self.assertGreaterEqual(labels[label]["minimum"], minimum)

    def test_high_contrast_pairs_reach_seven_to_one_for_text(self):
        for appearance in design_tokens.APPEARANCES:
            for pair in self.document["contrast"]:
                if pair["minimum"] != 4.5:
                    continue
                with self.subTest(appearance=appearance, pair=pair["label"]):
                    self.assertGreaterEqual(pair["highContrastMinimum"], 7)
                    ratio = design_tokens.contrast_ratio(
                        design_tokens.colour(self.document, pair["foreground"], appearance, True),
                        design_tokens.colour(self.document, pair["background"], appearance, True))
                    self.assertGreaterEqual(ratio, 7)

    def test_high_contrast_never_weakens_a_pair(self):
        for pair in self.document["contrast"]:
            self.assertGreaterEqual(pair["highContrastMinimum"], pair["minimum"], pair["label"])

    def test_a_weak_high_contrast_colour_is_reported(self):
        document = json.loads(json.dumps(self.document))
        document["highContrast"]["dark"]["text.primary"] = document["colours"]["surface.panel"]["dark"]
        self.assertTrue(any("high contrast" in failure for failure in design_tokens.failing_pairs(document)))

    def test_unknown_high_contrast_colour_and_bad_type_scale_are_rejected(self):
        unknown = json.loads(json.dumps(self.document))
        unknown["highContrast"]["light"]["text.missing"] = "#000000"
        with self.assertRaises(design_tokens.TokenError):
            design_tokens.validate(unknown)
        bad_scale = json.loads(json.dumps(self.document))
        bad_scale["type"]["body"] = 0.1
        with self.assertRaises(design_tokens.TokenError):
            design_tokens.validate(bad_scale)

    def test_type_roles_grow_from_caption_to_heading(self):
        scales = self.document["type"]
        self.assertEqual(scales["body"], 1.0)
        self.assertLess(scales["caption"], scales["body"])
        self.assertLess(scales["body"], scales["title"])
        self.assertLess(scales["title"], scales["heading"])

    def test_output_shader_backdrop_matches_the_viewport_tokens(self):
        shader = (design_tokens.REPOSITORY_ROOT / "modules" / "graphics" / "renderer" / "shaders"
                  / "renderer_output.lusl").read_text(encoding="utf-8")
        for constant, token in (("BACKDROP_TOP_SRGB", "surface.viewportTop"),
                                ("BACKDROP_BOTTOM_SRGB", "surface.viewport")):
            value = design_tokens.colour(self.document, token, "dark").lstrip("#")
            channels = ", ".join(f"{int(value[index:index + 2], 16)}.0" for index in (0, 2, 4))
            self.assertIn(f"{constant} = float32x3({channels}) / 255.0", shader, token)

    def test_viewport_stays_dark_in_both_appearances(self):
        viewport = self.document["colours"]["surface.viewport"]
        self.assertEqual(viewport["dark"], viewport["light"])


def displayed_variables(css: str, appearance: str, is_high_contrast: bool) -> dict[str, str]:
    """Custom properties a browser applies from the generated ``css``: later matching blocks win."""
    matching = {f"(prefers-color-scheme: {appearance})"}
    if is_high_contrast:
        matching.add("(prefers-contrast: more)")
    variables = {}
    blocks = re.findall(r"(?:@media ([^{]+) \{\s*)?:root \{([^}]*)\}", css)
    for query, body in blocks:
        if all(condition in matching for condition in query.split(" and ") if condition):
            variables.update(re.findall(r"(--[\w-]+): ([^;]+);", body))
    return variables


class ConsumerTests(unittest.TestCase):
    def setUp(self):
        self.document = design_tokens.load()

    def test_browser_stylesheet_carries_the_current_tokens(self):
        stylesheet = design_tokens.BROWSER_STYLESHEET.read_text(encoding="utf-8")
        self.assertTrue(design_tokens.stylesheet_is_current(design_tokens.render_css(self.document), stylesheet),
                        "run python3 scripts/python/design_tokens.py --write")

    def test_stale_stylesheet_is_detected(self):
        for path, render in design_tokens.STYLESHEETS:
            with self.subTest(stylesheet=path.name):
                stylesheet = path.read_text(encoding="utf-8")
                block = render(self.document)
                stale = stylesheet.replace(self.document["colours"]["accent.primary"]["dark"], "#000000", 1)
                self.assertNotEqual(stale, stylesheet)
                self.assertFalse(design_tokens.stylesheet_is_current(block, stale))
                self.assertFalse(design_tokens.stylesheet_is_current(block, "body {}"))

    def test_wiki_stylesheet_carries_the_current_tokens(self):
        stylesheet = design_tokens.WIKI_STYLESHEET.read_text(encoding="utf-8")
        self.assertTrue(design_tokens.stylesheet_is_current(design_tokens.render_wiki_css(self.document), stylesheet),
                        "run python3 scripts/python/design_tokens.py --write")
        # The header keeps the Block's charcoal, which is brand artwork rather than a theme token.
        hand_written = stylesheet[stylesheet.index(design_tokens.END_MARKER):]
        for line in hand_written.splitlines():
            if "--md-primary-fg-color" not in line:
                self.assertNotRegex(line, r"#[0-9a-fA-F]{6}\b")

    def test_wiki_accent_reads_on_the_material_surfaces(self):
        # Page, code and table surfaces of the pinned Material for MkDocs theme.
        surfaces = {design_tokens.LIGHT: ("#ffffff", "#f5f5f5"), design_tokens.DARK: ("#1e2129", "#272a35")}
        for appearance, backgrounds in surfaces.items():
            for is_high_contrast, minimum in ((False, 4.5), (True, 7)):
                accent = design_tokens.colour(self.document, "accent.primary", appearance, is_high_contrast)
                for background in backgrounds:
                    with self.subTest(appearance=appearance, background=background, high=is_high_contrast):
                        self.assertGreaterEqual(design_tokens.contrast_ratio(accent, background), minimum)

    def test_browser_stylesheet_uses_variables_not_literals(self):
        stylesheet = design_tokens.BROWSER_STYLESHEET.read_text(encoding="utf-8")
        hand_written = stylesheet[stylesheet.index(design_tokens.END_MARKER):]
        # The translucent dialog scrim (#000a) is not a theme colour; every opaque colour must be a token.
        self.assertNotRegex(hand_written, r"#[0-9a-fA-F]{6}\b")

    def test_browser_stylesheet_has_high_contrast_overrides(self):
        stylesheet = design_tokens.BROWSER_STYLESHEET.read_text(encoding="utf-8")
        self.assertIn("@media (prefers-contrast: more)", stylesheet)
        self.assertIn(self.document["highContrast"]["dark"]["text.primary"], stylesheet)

    def test_css_variable_names(self):
        self.assertEqual(design_tokens.css_variable("surface.workspace"), "--ludus-surface-workspace")
        self.assertEqual(design_tokens.css_variable("accent.onPrimary"), "--ludus-accent-on-primary")

    def test_browser_displays_the_colours_that_contrast_checks_use(self):
        for replaced in design_tokens.APPEARANCES:
            # A colour replaced in one appearance only must not reach the other one.
            document = json.loads(json.dumps(self.document))
            name = "selection.amber"
            document["highContrast"][replaced][name] = "#123456"
            for source in (self.document, document):
                css = design_tokens.render_css(source)
                for appearance in design_tokens.APPEARANCES:
                    for is_high_contrast in (False, True):
                        with self.subTest(replaced=replaced, appearance=appearance, high=is_high_contrast):
                            displayed = displayed_variables(css, appearance, is_high_contrast)
                            expected = {design_tokens.css_variable(key):
                                        design_tokens.colour(source, key, appearance, is_high_contrast)
                                        for key in source["colours"]}
                            self.assertEqual({key: displayed.get(key) for key in expected}, expected)

    def test_init_palettes_come_from_the_tokens(self):
        for appearance, palette in init_theme.PALETTES.items():
            with self.subTest(appearance=appearance):
                self.assertEqual(palette.workspace, design_tokens.colour(self.document, "surface.workspace", appearance))
                self.assertEqual(palette.primary, design_tokens.colour(self.document, "accent.primary", appearance))
                self.assertEqual(palette.error, design_tokens.colour(self.document, "status.danger", appearance))
        self.assertEqual(init_theme.SPACE_MEDIUM, self.document["spacing"]["medium"])


if __name__ == "__main__":
    unittest.main()

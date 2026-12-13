"""Acceptance fixtures for translation review, localized release and native dialogue."""
from __future__ import annotations

from copy import deepcopy
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import wave
import xml.etree.ElementTree as ET

from localization import CookError, read_json
from localization_content import INDEX_PATH, cook_content
from localization_corpus import PROFILE, load_release, source_digest, validate_translation
from localization_release import NativeProfileChecker, cook_release, inspect_package, inspect_release, write_release
from localization_xliff import export_xliff, import_xliff, review_target, tag

ROOT = Path(__file__).resolve().parents[2]
CORPUS = ROOT / "modules/localization/corpus"
CHECKER = os.environ.get("LUDUS_LOCALIZATION_PROFILE_CHECKER")
ENGLISH = "en-US"
FRENCH = "fr-FR"
DOMAIN = "fixture/station"
LINE = "dialogue/north"
OPEN_ACTION = "menu/open-action"
OPEN_STATE = "menu/open-state"
FLUENT_WRONG = "Tournez au sud après {waypoint}."
CORRECT_AWKWARD = "Le nord est la direction à prendre quand vous avez dépassé {waypoint}."
CORRECT_REVIEWED = "Après {waypoint}, dirigez-vous vers le nord."


def save(path: Path, value: dict) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def make_documents(root: Path) -> tuple[dict, dict, dict]:
    header = {"version": 1, "domain": DOMAIN, "profile": PROFILE, "source_locale": ENGLISH}
    source = {**header, "messages": [
        {"key": OPEN_ACTION, "pattern": "Open", "arguments": [], "source_revision": 1,
         "context": "Verb. A button that opens the station door."},
        {"key": OPEN_STATE, "pattern": "Open", "arguments": [], "source_revision": 1,
         "context": "Adjective. Door state, displayed after revealing the station controls."},
        {"key": LINE, "pattern": "After {waypoint}, head north.",
         "arguments": [{"name": "waypoint", "type": "text", "origin": "game"}], "source_revision": 2,
         "context": "Mara points north. The placeholder is a waypoint the player must pass first."},
        {"key": "dialogue/signal", "pattern": "Pull the blue lever.", "arguments": [], "source_revision": 1,
         "context": "Ivo identifies the lever the player must pull after arriving."},
        {"key": "cue/blue", "pattern": "Blue lever.", "arguments": [], "source_revision": 1,
         "context": "Brief cue in Ivo's timed line."},
    ]}
    patterns = {OPEN_ACTION: "Ouvrir", OPEN_STATE: "Ouverte", LINE: CORRECT_REVIEWED,
                "dialogue/signal": "Tirez le levier bleu.", "cue/blue": "Levier bleu."}
    translation = {**header, "locale": FRENCH, "messages": [
        {"key": record["key"], "pattern": patterns[record["key"]], "source_revision": record["source_revision"],
         "translation_revision": 1, "status": "approved", "reviewed_source_digest": source_digest(source, record)}
        for record in source["messages"]
    ]}
    manifest = {"version": 1, "source_locale": ENGLISH, "profiles": [PROFILE],
                "linguistic_data": read_json(CORPUS / "release.json")["linguistic_data"],
                "locales": [{"locale": ENGLISH, "parent": None}, {"locale": FRENCH, "parent": ENGLISH}],
                "domains": [{"domain": DOMAIN, "source": "source.json", "translations": {FRENCH: "fr.json"},
                             "allow_required_fallback": []}], "localized_content": "station.json"}
    save(root / "source.json", source)
    save(root / "fr.json", translation)
    save(root / "release-input.json", manifest)
    for name, rate, magnitude in (("mara", 48000, 3500), ("ivo", 48000, 4500)):
        with wave.open(str(root / f"{name}.wav"), "wb") as audio:
            audio.setparams((1, 2, rate, 0, "NONE", ""))
            audio.writeframes(struct.pack("<hh", magnitude, -magnitude) * 2400)
    specification = {"version": 1, "assets": [
        {"id": f"voices/{name}", "kind": "audio-source", "allow_fallback": [FRENCH],
         "variants": [{"locale": ENGLISH, "revision": change, "path": f"{name}.wav"}]}
        for name, change in (("mara", 7), ("ivo", 3))
    ], "dialogue": [
        {"id": "lines/north", "speaker": "mara", "domain": DOMAIN, "subtitle": LINE,
         "voice": "voices/mara", "alignments": []},
        {"id": "lines/signal", "speaker": "ivo", "domain": DOMAIN, "subtitle": "dialogue/signal",
         "voice": "voices/ivo", "alignments": [
             {"voice_locale": ENGLISH, "voice_revision": 3, "subtitle_locale": ENGLISH,
              "subtitle_source_revision": 1, "subtitle_revision": 1,
              "cues": [{"start_frame": 800, "end_frame": 1600, "key": "cue/blue"}]}
         ]},
    ]}
    save(root / "station.json", specification)
    return source, translation, specification


def make_stale_documents(source: dict, translation: dict) -> tuple[dict, dict, dict]:
    before, old_translation = deepcopy(source), deepcopy(translation)
    stale = next(message for message in before["messages"] if message["key"] == LINE)
    stale["source_revision"] = 1
    stale["pattern"] = "Near {waypoint}, head north."
    stale["context"] = "Mara refers to a waypoint the player must avoid before heading north."
    old_line = next(message for message in old_translation["messages"] if message["key"] == LINE)
    old_line.update(pattern="Évitez {waypoint}, puis prenez vers le nord.", source_revision=1,
                    reviewed_source_digest=source_digest(before, stale))
    return before, old_translation, stale


def write_review_fixture(root: Path, checker_path: Path) -> None:
    root.mkdir(parents=True, exist_ok=True)
    if any(root.iterdir()):
        raise CookError(f"{root}: choose an empty directory for the review fixture")
    source, translation, _ = make_documents(root)
    before, old_translation, _ = make_stale_documents(source, translation)
    save(root / "fr.json", old_translation)
    (root / "station.xlf").write_bytes(export_xliff(before, old_translation, NativeProfileChecker(checker_path)))


def cook_native_fixture(root: Path, checker_path: Path) -> None:
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        authoring = Path(folder)
        make_documents(authoring)
        manifest = authoring / "release-input.json"
        cooked = cook_release(manifest, NativeProfileChecker(checker_path))
        write_release(root, cooked, [manifest])


def cat_round_trip(exchange: bytes, edits: dict[str, str] | None = None) -> bytes:
    from translate.storage.xliff2 import Xliff2File

    store = Xliff2File()
    store.parse(io.BytesIO(exchange))
    for unit in store.units:
        identity = unit.getunitelement().get("name")
        if edits and identity in edits:
            if len(unit.get_target_dom()) > 0:
                # Change the first editable run via the toolkit's retained placeable DOM.
                unit.get_target_dom().text = edits[identity]
            else:
                unit.target = edits[identity]
            unit.markapproved()
    result = io.BytesIO()
    store.serialize(result)
    return result.getvalue()


class DialogueTimingTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        _, _, self.specification = make_documents(self.root)
        self.release = load_release(self.root / "release-input.json")
        self.alignments = self.specification["dialogue"][1]["alignments"]

    def cook(self):
        save(self.root / "station.json", self.specification)
        files, _ = cook_content(self.release, self.root)
        index = json.loads(next(item["data"] for item in files if item["path"] == INDEX_PATH))
        return index["dialogue"]["lines/signal"]

    def test_replacement_take_preserves_independent_cue_ranges(self):
        # Thanks to Piotr Tomsiński, Behind the Scenes of Cinematic Dialogues in 'The Witcher 3: Wild Hunt',
        # GDC 2016, slides 138–147, https://gdcvault.com/play/1023285/Behind-the-Scenes-of-Cinematic
        # for the unequal takes case. Ludus keeps explicit subtitle frames per recording.
        variant = {"locale": FRENCH, "revision": 4, "path": "ivo-fr.wav"}
        self.specification["assets"][1]["variants"].append(variant)
        cue = {"start_frame": 1000, "end_frame": 2000, "key": "cue/blue"}
        alignment = {**self.alignments[0], "voice_locale": FRENCH, "voice_revision": 4, "cues": [cue]}
        self.alignments.append(alignment)

        def record(frames):
            with wave.open(str(self.root / variant["path"]), "wb") as audio:
                audio.setparams((1, 2, 48000, 0, "NONE", ""))
                audio.writeframes(struct.pack("<h", 3500) * frames)

        record(6000)
        original = self.cook()
        self.assertEqual(original["voices"][ENGLISH], {"locale": ENGLISH, "revision": 3, "frames": 4800, "rate": 48000})
        self.assertEqual(original["voices"][FRENCH]["frames"], 6000)
        self.assertEqual(original["alignments"][ENGLISH], {
            ENGLISH: [{"start": 800, "end": 1600, "key": "cue/blue"}],
            FRENCH: [{"start": 1000, "end": 2000, "key": "cue/blue"}],
        })
        self.assertNotIn(FRENCH, original["alignments"])

        record(1500)
        variant["revision"] = 5
        with self.assertRaisesRegex(CookError, "exact current"):
            self.cook()
        alignment["voice_revision"] = 5
        expected = r"lines/signal.*fr-FR.*revision 5.*en-US.*cue 1.*exclusive end_frame.*1001, 1500"
        with self.assertRaisesRegex(CookError, expected):
            self.cook()
        cue["end_frame"] = 1500
        repaired = self.cook()
        self.assertEqual(repaired["voices"][FRENCH], {"locale": FRENCH, "revision": 5, "frames": 1500, "rate": 48000})
        self.assertEqual(repaired["alignments"][ENGLISH][FRENCH], [{"start": 1000, "end": 1500, "key": "cue/blue"}])
        self.assertEqual(repaired["alignments"][ENGLISH][ENGLISH], original["alignments"][ENGLISH][ENGLISH])
        self.assertEqual(repaired["voices"][ENGLISH], original["voices"][ENGLISH])

    def test_next_cue_needs_at_least_one_remaining_frame(self):
        cues = self.alignments[0]["cues"]
        cues.append({"end_frame": 4800, "key": "cue/blue"})
        for start in (1599, 4800, True):
            with self.subTest(start=start):
                cues[1]["start_frame"] = start
                with self.assertRaisesRegex(CookError, r"cue 2.*start_frame.*1600.*4799"):
                    self.cook()
        cues[1]["start_frame"] = 1600
        self.assertEqual(self.cook()["alignments"][ENGLISH][ENGLISH][1]["start"], 1600)
        cues[0]["end_frame"] = 4800
        with self.assertRaisesRegex(CookError, "cue 2.*shorten.*4800"):
            self.cook()


@unittest.skipUnless(CHECKER, "requires the pinned native localization profile checker")
class LocalizationL5Tests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.source, self.translation, self.specification = make_documents(self.root)
        self.checker = NativeProfileChecker(Path(CHECKER))
        self.exchange = self.root / "station.xlf"

    def test_old_context_same_key_has_review_evidence_and_cannot_publish(self):
        before, old_translation, stale = make_stale_documents(self.source, self.translation)
        self.exchange.write_bytes(export_xliff(before, old_translation, self.checker))
        imported, report = import_xliff(self.exchange, self.source, old_translation, self.checker)
        affected = {message["key"]: message for message in report["messages"]}
        self.assertEqual(affected[LINE]["outcome"], "source-conflict")
        self.assertEqual(affected[LINE]["previous_source"]["context"], stale["context"])
        self.assertIn("must pass", affected[LINE]["current_source"]["context"])
        self.assertIn("{waypoint}", affected[LINE]["previous_target"])
        self.assertEqual(affected[OPEN_ACTION]["outcome"], "unchanged")
        self.assertEqual(validate_translation(imported, self.source)[OPEN_ACTION], "approved")
        save(self.root / "fr.json", imported)
        with self.assertRaisesRegex(CookError, "required message lacks an approved translation"):
            self.cook()
        with self.assertRaisesRegex(CookError, "stale revisions"):
            review_target(self.source, imported, self.checker, LINE, "approved", None)
        for candidate in (FLUENT_WRONG, CORRECT_AWKWARD, CORRECT_REVIEWED):
            imported = review_target(self.source, imported, self.checker, LINE, "draft", candidate)
            save(self.root / "fr.json", imported)
            with self.assertRaisesRegex(CookError, "required message lacks an approved translation"):
                self.cook()
        imported = review_target(self.source, imported, self.checker, LINE, "reviewed", None)
        imported = review_target(self.source, imported, self.checker, LINE, "approved", None)
        save(self.root / "fr.json", imported)
        cooked = self.cook()
        french = next(package for package in cooked["packages"] if package["locale"] == FRENCH)
        values = {record["key"]: record["value"] for record in inspect_package(french["data"])["records"]}
        self.assertEqual(values[LINE], CORRECT_REVIEWED)
        self.assertEqual(values[OPEN_ACTION], "Ouvrir")
        self.assertEqual(values[OPEN_STATE], "Ouverte")

    def test_cooker_verifies_release_and_exact_cue_pair(self):
        cooked = self.cook()
        output = self.root / "package"
        write_release(output, cooked, [])
        self.assertEqual(inspect_release(output / "release.json")["problems"], [])
        index = read_json(output / "localized-content.json")
        self.assertEqual(index["dialogue"]["lines/north"]["alignments"], {})
        voice = index["assets"]["voices/mara"]["locales"][FRENCH]
        self.assertEqual((voice["locale"], voice["revision"]), (ENGLISH, 7))
        blob = output / voice["path"]
        blob.unlink()
        self.assertIn(voice["path"], " ".join(inspect_release(output / "release.json")["problems"]))
        alignment = self.specification["dialogue"][1]["alignments"][0]
        alignment["cues"][0]["end_frame"] = 4801
        save(self.root / "station.json", self.specification)
        with self.assertRaisesRegex(CookError, r"lines/signal.*cue 1.*exclusive end_frame.*801, 4800"):
            self.cook()
        alignment["cues"][0]["end_frame"] = 1600
        alignment["voice_revision"] = 4
        save(self.root / "station.json", self.specification)
        with self.assertRaisesRegex(CookError, "exact current"):
            self.cook()
        (self.root / "mara.wav").unlink()
        with self.assertRaisesRegex(CookError, "expected a regular file"):
            self.cook()

    def test_rejects_missing_codes_and_late_vendor_reply(self):
        exported = export_xliff(self.source, self.translation, self.checker)
        root = ET.fromstring(exported)
        unit = next(unit for unit in root.iter(tag("unit")) if unit.get("name") == LINE)
        target = next(unit.iter(tag("target")))
        target.remove(target[0])
        self.exchange.write_bytes(ET.tostring(root))
        with self.assertRaisesRegex(CookError, "protected placeholders"):
            import_xliff(self.exchange, self.source, self.translation, self.checker)

        self.exchange.write_bytes(exported)
        newer = review_target(self.source, self.translation, self.checker, LINE, "draft", CORRECT_AWKWARD)
        changed, report = import_xliff(self.exchange, self.source, newer, self.checker)
        self.assertEqual(changed["messages"], sorted(newer["messages"], key=lambda record: record["key"]))
        self.assertEqual(next(record for record in report["messages"] if record["key"] == LINE)["outcome"],
                         "translation-conflict")

    def test_cli_applies_only_the_previewed_exchange_and_saves_a_draft(self):
        exported = export_xliff(self.source, self.translation, self.checker)
        document = ET.fromstring(exported)
        unit = next(unit for unit in document.iter(tag("unit")) if unit.get("name") == OPEN_STATE)
        next(unit.iter(tag("target"))).text = "Déjà ouverte"
        edited = ET.tostring(document)
        self.exchange.write_bytes(edited)
        command = [sys.executable, str(ROOT / "scripts/python/localization.py"), "xliff-import",
                   "--source", str(self.root / "source.json"), "--translation", str(self.root / "fr.json"),
                   "--profile-checker", CHECKER, "--exchange", str(self.exchange)]
        preview = subprocess.run(command, check=True, capture_output=True, text=True)
        report = json.loads(preview.stdout)
        apply = command + ["--apply", "--source-token", report["source_token"],
                           "--translation-token", report["translation_token"],
                           "--exchange-token", report["exchange_token"]]
        self.exchange.write_bytes(exported)
        rejected = subprocess.run(apply, check=False, capture_output=True, text=True)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("the XLIFF file changed since preview", rejected.stderr)
        self.assertEqual(read_json(self.root / "fr.json"), self.translation)

        self.exchange.write_bytes(edited)
        subprocess.run(apply, check=True, capture_output=True)
        current = {record["key"]: record for record in read_json(self.root / "fr.json")["messages"]}
        self.assertEqual(current[OPEN_STATE]["pattern"], "Déjà ouverte")
        self.assertEqual(current[OPEN_STATE]["status"], "draft")
        self.assertEqual(current[OPEN_ACTION]["status"], "approved")

    def test_translate_toolkit_round_trip_full_corpus_and_target_edits(self):
        try:
            import translate.storage.xliff2  # noqa: F401
        except ImportError:
            self.skipTest("optional CAT verification requires translate-toolkit==3.19.1")
        source = read_json(CORPUS / "game-ui.source.json")
        for translated in sorted(CORPUS.glob("game-ui.*.json")):
            if translated.name == "game-ui.source.json":
                continue
            with self.subTest(translated=translated.name):
                translation = read_json(translated)
                exchange = export_xliff(source, translation, self.checker)
                self.exchange.write_bytes(cat_round_trip(exchange))
                changed, report = import_xliff(self.exchange, source, translation, self.checker)
                self.assertTrue(all(record["outcome"] == "unchanged" for record in report["messages"]))
                self.assertEqual(sorted(translation["messages"], key=lambda record: record["key"]), changed["messages"])
        exchange = export_xliff(self.source, self.translation, self.checker)
        self.exchange.write_bytes(cat_round_trip(exchange, {OPEN_ACTION: "Déverrouiller", OPEN_STATE: "Déjà ouverte",
                                                             LINE: "Passez d'abord "}))
        changed, report = import_xliff(self.exchange, {**self.source, "messages": self.source["messages"][::-1]},
                                       self.translation, self.checker)
        changes = {record["key"]: record for record in changed["messages"]}
        self.assertEqual(changes[OPEN_ACTION]["pattern"], "Déverrouiller")
        self.assertEqual(changes[OPEN_STATE]["pattern"], "Déjà ouverte")
        self.assertIn("{waypoint}", changes[LINE]["pattern"])
        self.assertEqual(changes[LINE]["status"], "draft")
        self.assertTrue(all(record["previous_source"]["context"].strip() for record in report["messages"]))
        changed = review_target(self.source, changed, self.checker, LINE, "draft", CORRECT_REVIEWED)
        for key in (OPEN_ACTION, OPEN_STATE, LINE):
            changed = review_target(self.source, changed, self.checker, key, "reviewed", None)
            changed = review_target(self.source, changed, self.checker, key, "approved", None)
        revised = cat_round_trip(export_xliff(self.source, changed, self.checker))
        self.exchange.write_bytes(revised)
        approved, report = import_xliff(self.exchange, self.source, changed, self.checker)
        self.assertTrue(all(record["outcome"] == "unchanged" for record in report["messages"]))
        save(self.root / "fr.json", approved)
        french = next(package for package in self.cook()["packages"] if package["locale"] == FRENCH)
        cooked = {record["key"]: record["value"] for record in inspect_package(french["data"])["records"]}
        self.assertEqual(cooked[OPEN_ACTION], "Déverrouiller")
        self.assertEqual(cooked[OPEN_STATE], "Déjà ouverte")
        self.assertEqual(cooked[LINE], CORRECT_REVIEWED)

    def cook(self):
        return cook_release(self.root / "release-input.json", self.checker)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] in ("--cook", "--author"):
        prepare = cook_native_fixture if sys.argv[1] == "--cook" else write_review_fixture
        prepare(Path(sys.argv[2]), Path(sys.argv[3]))
    else:
        unittest.main()

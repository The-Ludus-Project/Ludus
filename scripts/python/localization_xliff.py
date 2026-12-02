"""XLIFF 2.1 exchange and explicit review of Ludus MessageFormat catalogs.

Thanks to OASIS, XLIFF Version 2.1, for bilingual units and inline placeables.
https://docs.oasis-open.org/xliff/xliff-core/v2.1/os/xliff-core-v2.1-os.html
ICU owns pattern parsing. Only literal text between its protected spans is open
for translation in the CAT tool. Review and approval remain in Ludus.
"""
from __future__ import annotations

from collections import Counter
from contextlib import contextmanager
import hashlib
import io
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET

from localization import (
    CookError, MAX_JSON_BYTES, decode_json, fail, fields, identifier, revision, utf8, write_atomic,
)
from localization_corpus import DIGEST, MAX_MESSAGES, MAX_PATTERN_BYTES, source_digest, validate_source, validate_translation
from localization_release import NativeProfileChecker, normalize_argument

NAMESPACE = "urn:oasis:names:tc:xliff:document:2.0"
XML_SPACE = "{http://www.w3.org/XML/1998/namespace}space"
MAX_XLIFF_BYTES = 8 * MAX_JSON_BYTES
MAX_XML_DEPTH = 12
MAX_XML_ELEMENTS = 1024 * 1024
XML_INVALID = re.compile(r"[\x00-\x08\x0b\x0c\x0e-\x1f\ufffe\uffff]")
ET.register_namespace("", NAMESPACE)


def tag(name: str) -> str:
    return f"{{{NAMESPACE}}}{name}"


def child(parent: ET.Element, local_name: str, **attributes) -> ET.Element:
    return ET.SubElement(parent, tag(local_name), attributes)


def canonical(value: object) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def record_digest(record: dict | None) -> str:
    return hashlib.sha256(canonical(record).encode()).hexdigest()


def matches(source: dict, target_locale: str, translation: dict) -> dict:
    validate_translation(translation, source)
    if translation["locale"] != target_locale:
        fail("target locale disagrees with the translation document")
    return {record["key"]: record for record in translation["messages"]}


def get_spans(checker, source: dict, entries: list[tuple[str, dict, str]]) -> list[list[tuple[int, int, int]]]:
    if not entries:
        return []
    locales = sorted({locale_name for locale_name, _, _ in entries})
    items = [{"locale": locale_name, "domain": source["domain"], "key": record["key"], "pattern": pattern,
              "arguments": [normalize_argument(arg) for arg in record["arguments"]]}
             for locale_name, record, pattern in entries]
    _, statuses, results = checker.check(locales, items, include_spans=True)
    for item, result in zip(items, results, strict=True):
        if statuses[item["locale"]] != "ok" or result["verdict"] != "Accepted":
            fail(f"{item['locale']} {item['key']}: ICU rejected the pattern ({result['verdict']}); repair it and retry")
    return [result["spans"] for result in results]


def split_pattern(pattern: str, spans: list[tuple[int, int, int]]) -> tuple[list[str], list[tuple[int, str]]]:
    encoded = pattern.encode("utf-16-le")
    literals, codes, previous = [], [], 0
    for begin, end, kind in spans:
        literals.append(encoded[2 * previous:2 * begin].decode("utf-16-le"))
        codes.append((kind, encoded[2 * begin:2 * end].decode("utf-16-le")))
        previous = end
    literals.append(encoded[2 * previous:].decode("utf-16-le"))
    return literals, codes


def append_pattern(element: ET.Element, data: ET.Element, pattern: str, spans: list, prefix: str,
                   source_ids: dict | None = None) -> dict:
    literals, codes = split_pattern(pattern, spans)
    element.set(XML_SPACE, "preserve")
    element.text = literals[0]
    ids, occurrences = {}, Counter()
    for index, ((kind, value), literal) in enumerate(zip(codes, literals[1:], strict=True), 1):
        occurrence = (kind, value, occurrences[kind, value])
        occurrences[kind, value] += 1
        identity = (source_ids or {}).get(occurrence, f"{prefix}{index}")
        ids[occurrence] = identity
        if source_ids is None or identity.startswith(prefix):
            stored = child(data, "data", id=identity)
            stored.set(XML_SPACE, "preserve")
            stored.text = value
        placeholder = child(element, "ph", id=identity, dataRef=identity, disp=value, canDelete="no",
                            canCopy="no", canReorder="yes" if kind == 0 else "no")
        placeholder.tail = literal
    return ids


def ensure_xml_text(text: str, key: str) -> None:
    if XML_INVALID.search(text):
        fail(f"{key}: XML 1.0 cannot represent a control character in the catalog; use a supported character")


def export_xliff(source: dict, translation: dict, checker) -> bytes:
    target_locale = translation["locale"]
    records = matches(source, target_locale, translation)
    ordered = sorted(source["messages"], key=lambda record: record["key"])
    if not ordered:
        fail("the source catalog has no messages to export")
    checks = [(source["source_locale"], record, record["pattern"]) for record in ordered]
    # Stale targets may refer to superseded schemas. Their existing authoring
    # records remain intact until the translator explicitly starts a new draft.
    states = validate_translation(translation, source)
    translated = [record for record in ordered if record["key"] in records and states[record["key"]] != "stale"]
    checks += [(target_locale, record, records[record["key"]]["pattern"]) for record in translated]
    spans = get_spans(checker, source, checks)
    target_spans = dict(zip((record["key"] for record in translated), spans[len(ordered):], strict=True))
    root = ET.Element(tag("xliff"), version="2.1", srcLang=source["source_locale"], trgLang=target_locale)
    file = child(root, "file", id="d-" + source["domain"].replace("/", "."), original=source["domain"])
    for record, source_spans in zip(ordered, spans[:len(ordered)], strict=True):
        key = record["key"]
        previous = records.get(key)
        target_pattern = previous["pattern"] if key in target_spans else None
        for value in (record["context"], record["pattern"], target_pattern or ""):
            ensure_xml_text(value, key)
        unit = child(file, "unit", id="u-" + key.replace("/", "."), name=key, canResegment="no")
        notes = child(unit, "notes")
        child(notes, "note", category="ludus-context").text = record["context"]
        receipt = {"version": 1, "profile": source["profile"], "source_revision": record["source_revision"],
                   "source_digest": source_digest(source, record), "arguments": record["arguments"],
                   "translation_digest": record_digest(previous), "target_at_export": target_pattern}
        child(notes, "note", category="ludus-receipt").text = canonical(receipt)
        data = child(unit, "originalData")
        segment = child(unit, "segment", id="message")
        source_ids = append_pattern(child(segment, "source"), data, record["pattern"], source_spans, "s")
        if target_pattern is not None:
            append_pattern(child(segment, "target"), data, target_pattern, target_spans[key], "t", source_ids)
        if len(data) == 0:
            unit.remove(data)
    exported = ET.tostring(root, encoding="utf-8", xml_declaration=True).replace(b"\r", b"&#13;")
    if len(exported) > MAX_XLIFF_BYTES:
        fail("XLIFF export exceeds the interchange byte limit; split the source into smaller domains")
    return exported


def read_pattern(element: ET.Element, data: dict[str, str], key: str) -> tuple[str, list[tuple[int, str]]]:
    pattern, codes, seen = [element.text or ""], [], set()
    offset = len(pattern[0].encode("utf-16-le")) // 2
    for node in element:
        identity = node.get("id")
        if (node.tag != tag("ph") or len(node) or node.text or identity in seen or identity not in data
                or node.get("dataRef") != identity):
            fail(f"{key}: unsupported or duplicate inline code; return the original XLIFF placeables")
        seen.add(identity)
        value = data[identity]
        codes.append((offset, value))
        tail = node.tail or ""
        pattern.extend((value, tail))
        offset += len((value + tail).encode("utf-16-le")) // 2
    pattern = "".join(pattern)
    utf8(pattern, f"{key}: imported pattern", MAX_PATTERN_BYTES)
    return pattern, codes


def selected_child(parent: ET.Element, name: str, key: str, *, optional: bool = False) -> ET.Element | None:
    found = parent.findall(tag(name))
    if len(found) == 1:
        return found[0]
    if optional and not found:
        return None
    fail(f"{key}: expected one XLIFF {name} element; return the unsegmented export")


def read_units(path: Path, source: dict, target_locale: str) -> tuple[list[dict], str]:
    with path.open("rb") as stream:
        raw = stream.read(MAX_XLIFF_BYTES + 1)
    if len(raw) > MAX_XLIFF_BYTES:
        fail(f"{path}: XLIFF exceeds the interchange byte limit")
    try:
        # Decode before parsing to disallow DTDs even in an alternative XML encoding.
        text = raw.decode("utf-8-sig")
        if "<!DOCTYPE" in text or "<!ENTITY" in text:
            fail(f"{path}: XLIFF must not contain a document type or entities")
        parser = ET.iterparse(io.StringIO(text), events=("start", "end"))
        depth, count = 0, 0
        for event, _ in parser:
            if event == "start":
                depth += 1
                count += 1
                if depth > MAX_XML_DEPTH or count > MAX_XML_ELEMENTS:
                    fail(f"{path}: XLIFF exceeds the structural limits; return the unsegmented export")
            else:
                depth -= 1
        root = parser.root
    except (UnicodeError, ET.ParseError) as error:
        raise CookError(f"{path}: invalid UTF-8 XLIFF: {error}") from error
    if (root.tag != tag("xliff") or root.get("version") != "2.1" or root.get("srcLang") != source["source_locale"]
            or root.get("trgLang") != target_locale or len(root) != 1):
        fail("expected one XLIFF 2.1 file for the current source and target locale")
    file = selected_child(root, "file", source["domain"])
    if file.get("id") != "d-" + source["domain"].replace("/", ".") or file.get("original") != source["domain"]:
        fail("XLIFF file identity disagrees with the current domain")
    if len(file) > MAX_MESSAGES:
        fail("XLIFF file exceeds the message limit")
    units, keys = [], set()
    for unit in file:
        key = identifier(unit.get("name"), "XLIFF stable message key")
        if unit.tag != tag("unit") or unit.get("id") != "u-" + key.replace("/", ".") or key in keys:
            fail(f"{key}: duplicate or invalid XLIFF unit identity")
        keys.add(key)
        notes = selected_child(unit, "notes", key)
        kept = {}
        for note in notes:
            category = note.get("category")
            if note.tag != tag("note") or category not in ("ludus-context", "ludus-receipt"):
                continue
            if category in kept or len(note) or note.text is None:
                fail(f"{key}: malformed XLIFF translator context or review receipt")
            kept[category] = note.text
        if len(kept) != 2:
            fail(f"{key}: translator context or review receipt was lost during the CAT round trip")
        receipt = decode_json(kept["ludus-receipt"].encode(), f"{key}: XLIFF review receipt")
        fields(receipt, {"version", "profile", "source_revision", "source_digest", "arguments",
                         "translation_digest", "target_at_export"}, set(), key)
        if (type(receipt["version"]) is not int or receipt["version"] != 1 or receipt["profile"] != source["profile"]
                or any(type(receipt[name]) is not str or not DIGEST.fullmatch(receipt[name])
                       for name in ("source_digest", "translation_digest"))):
            fail(f"{key}: incompatible XLIFF review receipt")
        original_data = selected_child(unit, "originalData", key, optional=True)
        code_data = {}
        for node in original_data if original_data is not None else ():
            code_id = node.get("id")
            if (node.tag != tag("data") or len(node) or not node.text or code_id is None or code_id in code_data):
                fail(f"{key}: invalid XLIFF original code data")
            code_data[code_id] = node.text
        segment = selected_child(unit, "segment", key)
        if any(node.tag not in (tag("notes"), tag("segment"), tag("originalData")) for node in unit):
            fail(f"{key}: unsupported XLIFF unit content")
        prior_pattern, prior_codes = read_pattern(selected_child(segment, "source", key), code_data, key)
        prior_source = {"key": key, "source_revision": receipt["source_revision"], "pattern": prior_pattern,
                        "context": kept["ludus-context"], "arguments": receipt["arguments"]}
        validate_source({**source, "messages": [prior_source]}, key)
        if source_digest(source, prior_source) != receipt["source_digest"]:
            fail(f"{key}: exported source, context or schema changed in the CAT tool; restore the original export")
        prior_target = receipt["target_at_export"]
        if prior_target is not None:
            utf8(prior_target, f"{key}: target at export", MAX_PATTERN_BYTES)
        target = selected_child(segment, "target", key, optional=True)
        if any(node.tag not in (tag("source"), tag("target")) for node in segment):
            fail(f"{key}: unsupported XLIFF segment content")
        candidate, codes = read_pattern(target, code_data, key) if target is not None else (None, [])
        units.append({"source": prior_source, "source_codes": prior_codes, "candidate": candidate,
                      "codes": codes, "receipt": receipt})
    return units, hashlib.sha256(raw).hexdigest()


def signature(codes: list[tuple[int, str]]) -> list:
    signature_parts, movable = [], Counter()
    for kind, value in codes:
        if kind == 0:
            movable[value] += 1
        else:
            signature_parts.extend((movable, value))
            movable = Counter()
    return signature_parts + [movable]


def verify_codes(pattern: str, spans: list, inline_codes: list, key: str) -> list:
    literals, codes = split_pattern(pattern, spans)
    expected, offset = [], 0
    for literal, (_, value) in zip(literals, codes):
        offset += len(literal.encode("utf-16-le")) // 2
        expected.append((offset, value))
        offset += len(value.encode("utf-16-le")) // 2
    if inline_codes != expected:
        fail(f"{key}: a MessageFormat control was pasted as text or a protected code was changed")
    return codes


def import_xliff(path: Path, source: dict, translation: dict, checker) -> tuple[dict, dict]:
    target_locale = translation["locale"]
    records = matches(source, target_locale, translation)
    states = validate_translation(translation, source)
    current = {record["key"]: record for record in source["messages"]}
    units, exchange_token = read_units(path, source, target_locale)
    checks = []
    for unit in units:
        prior, receipt = unit["source"], unit["receipt"]
        baseline = receipt["target_at_export"]
        checks.append((source["source_locale"], prior, prior["pattern"]))
        if baseline is not None:
            checks.append((target_locale, prior, baseline))
        if unit["candidate"] is not None:
            checks.append((target_locale, prior, unit["candidate"]))
    spans = iter(get_spans(checker, source, checks))
    report = {"domain": source["domain"], "locale": target_locale, "exchange_token": exchange_token, "messages": []}
    for unit in units:
        prior, receipt, candidate = unit["source"], unit["receipt"], unit["candidate"]
        key = prior["key"]
        original_codes = verify_codes(prior["pattern"], next(spans), unit["source_codes"], key)
        baseline = receipt["target_at_export"]
        if baseline is not None:
            _, original_codes = split_pattern(baseline, next(spans))
        if candidate is not None:
            candidate_codes = verify_codes(candidate, next(spans), unit["codes"], key)
            if signature(candidate_codes) != signature(original_codes):
                fail(f"{key}: protected placeholders or branch structure changed; restore the placeables and retry")
        latest_source = current.get(key)
        latest_target = records.get(key)
        if latest_source is None or source_digest(source, latest_source) != receipt["source_digest"]:
            outcome = "source-conflict"
        elif record_digest(latest_target) != receipt["translation_digest"]:
            outcome = "translation-conflict"
        else:
            exported_target = latest_target["pattern"] if latest_target and states[key] != "stale" else None
            if baseline != exported_target:
                fail(f"{key}: target-at-export receipt changed; use the original export")
            if candidate is None or (latest_target is not None and candidate == latest_target["pattern"]
                                     and states[key] != "stale"):
                outcome = "unchanged"
            else:
                records[key] = draft(source, latest_source, latest_target, candidate)
                outcome = "draft"
        report["messages"].append({"key": key, "outcome": outcome, "previous_source": prior,
                                   "current_source": latest_source, "previous_target": candidate,
                                   "current_target": latest_target, "review_state": states.get(key)})
    return {**translation, "messages": [records[key] for key in sorted(records)]}, report


def draft(source: dict, message: dict, previous: dict | None, pattern: str) -> dict:
    key = message["key"]
    return {"key": key, "source_revision": message["source_revision"],
            "reviewed_source_digest": source_digest(source, message),
            "translation_revision": revision(1 if previous is None else previous["translation_revision"] + 1,
                                             f"{key}: next translation_revision"),
            "status": "draft", "pattern": pattern}


def review_target(source: dict, translation: dict, checker, key: str, status: str, pattern: str | None) -> dict:
    target_locale = translation["locale"]
    records = matches(source, target_locale, translation)
    states = validate_translation(translation, source)
    message = next((record for record in source["messages"] if record["key"] == key), None)
    if message is None:
        fail(f"{key}: select a key from the current source catalog")
    previous = records.get(key)
    if status == "draft":
        if pattern is None:
            fail("starting a fresh draft requires a target pattern")
        changed = draft(source, message, previous, pattern)
    else:
        if pattern is not None or states.get(key) not in {"reviewed": ("draft", "translated"), "approved": ("reviewed",)}[status]:
            fail(f"{key}: review the current draft before approving; stale revisions require a fresh draft")
        changed = draft(source, message, previous, previous["pattern"])
        changed["status"] = status
    utf8(changed["pattern"], f"{key}: target pattern", MAX_PATTERN_BYTES)
    get_spans(checker, source, [(source["source_locale"], message, message["pattern"]),
                               (target_locale, message, changed["pattern"])])
    records[key] = changed
    return {**translation, "messages": [records[record_key] for record_key in sorted(records)]}


def read_catalog(path: Path) -> bytes:
    with path.open("rb") as stream:
        data = stream.read(MAX_JSON_BYTES + 1)
    if len(data) > MAX_JSON_BYTES:
        fail(f"{path}: source or translation exceeds the JSON byte limit")
    return data


@contextmanager
def translation_lock(path: Path):
    lock = path.with_name(f".{path.name}.localization-lock")
    try:
        lock.mkdir()
    except FileExistsError:
        fail(f"{path}: another localization save owns {lock.name}; retry once it finishes")
    try:
        yield
    finally:
        lock.rmdir()


def publish_translation(args, translation: dict, source_digest_at_read: str, translation_digest_at_read: str) -> None:
    with translation_lock(args.translation):
        if (hashlib.sha256(read_catalog(args.source)).hexdigest() != source_digest_at_read
                or hashlib.sha256(read_catalog(args.translation)).hexdigest() != translation_digest_at_read):
            fail("the source or translation changed during review; reload it and retry")
        data = (json.dumps(translation, ensure_ascii=False, indent=2) + "\n").encode()
        if len(data) > MAX_JSON_BYTES:
            fail("translation output exceeds the JSON byte limit")
        write_atomic(args.translation, data)


def run(args) -> int:
    args.source, args.translation = args.source.resolve(), args.translation.resolve()
    if args.source == args.translation:
        fail("source and translation must be distinct files")
    source_data, translation_data = read_catalog(args.source), read_catalog(args.translation)
    source_token = hashlib.sha256(source_data).hexdigest()
    translation_token = hashlib.sha256(translation_data).hexdigest()
    source = validate_source(decode_json(source_data, str(args.source)))
    translation = decode_json(translation_data, str(args.translation))
    validate_translation(translation, source)
    if args.command == "review-list":
        records = {record["key"]: record for record in translation["messages"]}
        states = validate_translation(translation, source)
        print(json.dumps({"source_token": source_token, "translation_token": translation_token,
                          "messages": [{"key": record["key"], "current_source": record,
                                        "current_target": records.get(record["key"]),
                                        "review_state": states.get(record["key"])}
                                       for record in source["messages"]]}, ensure_ascii=False))
        return 0
    checker = NativeProfileChecker(args.profile_checker)
    if args.command == "xliff-export":
        if args.exchange.resolve() in (args.source.resolve(), args.translation.resolve()):
            fail("the interchange file must not overwrite authoring inputs")
        write_atomic(args.exchange, export_xliff(source, translation, checker))
        return 0
    if args.command == "xliff-import":
        if args.exchange.resolve() in (args.source.resolve(), args.translation.resolve()):
            fail("the interchange file must be separate from authoring inputs")
        changed, report = import_xliff(args.exchange, source, translation, checker)
        if args.apply:
            verify_tokens(args, source_token, translation_token)
            if args.exchange_token != report["exchange_token"]:
                fail("the XLIFF file changed since preview; preview the import again before saving")
            if any(item["outcome"] == "draft" for item in report["messages"]):
                publish_translation(args, changed, source_token, translation_token)
        report.update(source_token=source_token, translation_token=translation_token)
        print(json.dumps(report, ensure_ascii=False, indent=2))
        return 0
    verify_tokens(args, source_token, translation_token)
    pattern = None
    if args.pattern_file is not None:
        with args.pattern_file.open("rb") as stream:
            try:
                pattern = stream.read(MAX_PATTERN_BYTES + 1).decode("utf-8")
            except UnicodeError as error:
                raise CookError("draft pattern must be UTF-8") from error
    changed = review_target(source, translation, checker, args.key, args.status, pattern)
    publish_translation(args, changed, source_token, translation_token)
    return 0


def verify_tokens(args, source_token: str, translation_token: str) -> None:
    if args.source_token != source_token or args.translation_token != translation_token:
        fail("the source or translation changed since preview; preview the import again before saving")


def add_commands(commands) -> None:
    for name in ("xliff-export", "xliff-import", "review-target", "review-list"):
        command = commands.add_parser(name)
        command.add_argument("--source", type=Path, required=True)
        command.add_argument("--translation", type=Path, required=True)
        if name != "review-list":
            command.add_argument("--profile-checker", type=Path, required=True)
        if name in ("xliff-export", "xliff-import"):
            command.add_argument("--exchange", type=Path, required=True)
        if name == "xliff-import":
            command.add_argument("--apply", action="store_true")
            command.add_argument("--exchange-token")
        if name in ("xliff-import", "review-target"):
            command.add_argument("--source-token", required=name == "review-target")
            command.add_argument("--translation-token", required=name == "review-target")
        if name == "review-target":
            command.add_argument("--key", required=True)
            command.add_argument("--status", choices=("draft", "reviewed", "approved"), required=True)
            command.add_argument("--pattern-file", type=Path)

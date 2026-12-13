"""Cook localized resource variants and dialogue using the release's exact locale graph."""
from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import wave

from localization import fail, fields, identifier, locale, read_json, revision, utf8
from localization_corpus import integer, resolve_path

INDEX_PATH = "localized-content.json"
# The runtime reads the index with Content's JSON document limit.
MAX_INDEX_BYTES = 1024 * 1024
MAX_ASSET_BYTES = 32 * 1024 * 1024
MAX_RELEASE_ASSET_BYTES = 256 * 1024 * 1024
# One slot in the prepared view is reserved for the whole-line subtitle.
MAX_CUES = 255
# FoundationParsingJson object member ceiling for each cooked lookup map.
MAX_INDEX_RECORDS = 256
ASSET_KINDS = ("audio-source", "image", "movie", "font")


def entries(value: object, where: str, *, limit: int = MAX_INDEX_RECORDS) -> list:
    if type(value) is not list or len(value) > limit:
        fail(f"{where}: expected an array of at most {limit} entries")
    return value


def read_asset(root: Path, value: object, where: str) -> tuple[Path, bytes]:
    path = resolve_path(root, value, where)
    if path.resolve() != root.resolve() / path.relative_to(root) or not path.is_file():
        fail(f"{where}: expected a regular file beneath the release manifest without a symlink: {value}")
    with path.open("rb") as stream:
        data = stream.read(MAX_ASSET_BYTES + 1)
    if not 0 < len(data) <= MAX_ASSET_BYTES:
        fail(f"{where}: assets must contain 1-{MAX_ASSET_BYTES} bytes")
    return path, data


def wave_geometry(data: bytes, where: str) -> tuple[int, int]:
    try:
        with wave.open(io.BytesIO(data)) as source:
            channels, width, rate, frames, encoding, _ = source.getparams()
            if (channels in (1, 2) and width == 2 and rate > 0 and frames > 0 and encoding == "NONE"
                    and len(source.readframes(frames)) == frames * channels * width):
                return frames, rate
    except (wave.Error, EOFError, OSError, ValueError):
        pass
    fail(f"{where}: use a complete mono or stereo 16-bit PCM WAV for a dialogue voice")


def cook_assets(specification: dict, paths: dict, root: Path) -> tuple[dict, dict[str, bytes], dict]:
    assets, blobs, dependencies = {}, {}, {}
    resident_blob_bytes = 0
    for asset in entries(specification["assets"], "localized assets"):
        fields(asset, {"id", "kind", "allow_fallback", "variants"}, set(), "localized asset")
        identity = identifier(asset["id"], "localized asset ID")
        kind = asset["kind"]
        if identity in assets or kind not in ASSET_KINDS:
            fail(f"{identity}: duplicate asset ID or unsupported kind {kind!r}")
        allowed = [locale(tag, identity) for tag in entries(asset["allow_fallback"], identity, limit=len(paths))]
        if set(allowed) - paths.keys() or len(set(allowed)) != len(allowed):
            fail(f"{identity}: declare each allowed fallback locale once in the release")
        variants = {}
        for variant in entries(asset["variants"], identity, limit=len(paths)):
            fields(variant, {"locale", "path", "revision"}, set(), identity)
            provider = locale(variant["locale"], identity)
            release_revision = revision(variant["revision"], identity)
            if provider in variants or provider not in paths:
                fail(f"{identity}: duplicate or undeclared asset locale {provider}")
            path, data = read_asset(root, variant["path"], f"{identity} {provider}")
            digest = hashlib.sha256(data).hexdigest()
            output = f"localized-assets/{digest}"
            if output not in blobs:
                resident_blob_bytes += len(data)
                if resident_blob_bytes > MAX_RELEASE_ASSET_BYTES:
                    fail(f"localized assets exceed {MAX_RELEASE_ASSET_BYTES} unique payload bytes")
                blobs[output] = data
            relative = path.relative_to(root).as_posix()
            if dependencies.setdefault(relative, digest) != digest:
                fail(f"{identity}: {relative} changed while cooking; retry with stable inputs")
            variants[provider] = {"locale": provider, "revision": release_revision, "path": output,
                                  "sha256": digest, "bytes": len(data)}
        resolved = {}
        for requested, chain in paths.items():
            provider = next((candidate for candidate in chain if candidate in variants), None)
            if provider is None or (provider != requested and requested not in allowed):
                fail(f"{identity}: supply a localized asset for {requested} or explicitly allow its fallback")
            resolved[requested] = variants[provider]
        assets[identity] = {"kind": kind, "locales": resolved}
    return assets, blobs, dependencies


def subtitle_evidence(domain: dict, requested: str, key: str, messages: dict, translations: dict) -> dict:
    provider = domain["resolved"][requested, key][1]
    source_revision = messages[key]["source_revision"]
    translated = translations.get(provider, {}).get(key)
    return {"locale": provider, "source_revision": source_revision,
            "revision": source_revision if translated is None else translated["translation_revision"]}


def cook_alignments(authored: list, identity: str, voices: dict, subtitles: dict, messages: dict, domain: dict) -> dict:
    prepared, seen = {}, set()
    for alignment in entries(authored, f"{identity}: alignments"):
        fields(alignment, {"voice_locale", "voice_revision", "subtitle_locale", "subtitle_source_revision",
                           "subtitle_revision", "cues"}, set(), identity)
        voice_locale = locale(alignment["voice_locale"], identity)
        subtitle_locale = locale(alignment["subtitle_locale"], identity)
        voice_rev = revision(alignment["voice_revision"], identity)
        subtitle_rev = revision(alignment["subtitle_revision"], identity)
        source_rev = revision(alignment["subtitle_source_revision"], identity)
        voice = voices.get(voice_locale)
        subtitle = subtitles.get(subtitle_locale)
        pair = (voice_locale, subtitle_locale)
        if (voice is None or voice["locale"] != voice_locale or voice["revision"] != voice_rev
                or subtitle is None or subtitle["locale"] != subtitle_locale or subtitle["revision"] != subtitle_rev
                or subtitle["source_revision"] != source_rev or pair in seen):
            fail(f"{identity}: alignment must name one exact current voice and subtitle revision pair")
        seen.add(pair)
        frames = voice["frames"]
        where = f"{identity} (voice {voice_locale} revision {voice_rev}, subtitles {subtitle_locale})"
        cues, previous = [], 0
        for number, cue in enumerate(entries(alignment["cues"], f"{where}: cues", limit=MAX_CUES), start=1):
            location = f"{where}, cue {number}"
            fields(cue, {"start_frame", "end_frame", "key"}, set(), location)
            if previous == frames:
                fail(f"{location}: shorten the preceding cue or use a longer take. "
                     f"The preceding cue ends at the recording limit of {frames} frames.")
            start = integer(cue["start_frame"], f"{location}. Adjust inclusive start_frame", previous, frames - 1)
            end = integer(cue["end_frame"], f"{location}. Adjust exclusive end_frame", start + 1, frames)
            key = identifier(cue["key"], identity)
            if (key not in messages or messages[key]["arguments"]
                    or domain["resolved"][subtitle_locale, key][1] != subtitle_locale):
                fail(f"{identity}: each cue must name an approved argument-free message in {subtitle_locale}")
            cues.append({"start": start, "end": end, "key": key})
            previous = end
        if not cues:
            fail(f"{identity}: remove an alignment without cues or author its first cue")
        prepared.setdefault(subtitle_locale, {})[voice_locale] = cues
    return prepared


def cook_dialogue(specification: dict, release: dict, assets: dict, blobs: dict) -> dict:
    paths = release["paths"]
    domains = {}
    for domain in release["domains"]:
        domains[domain["domain"]] = (domain, {record["key"]: record for record in domain["source"]["messages"]},
                                     {tag: {record["key"]: record for record in document["messages"]}
                                      for tag, (_, document) in domain["documents"].items()
                                      if tag != release["manifest"]["source_locale"]})
    dialogue, geometry = {}, {}
    for line in entries(specification["dialogue"], "dialogue"):
        fields(line, {"id", "speaker", "domain", "subtitle", "voice", "alignments"}, set(), "dialogue line")
        identity = identifier(line["id"], "dialogue line ID")
        if identity in dialogue:
            fail(f"{identity}: duplicate dialogue line")
        speaker = identifier(line["speaker"], identity)
        domain_name = identifier(line["domain"], identity)
        key = identifier(line["subtitle"], identity)
        voice_id = identifier(line["voice"], identity)
        if domain_name not in domains or key not in domains[domain_name][1]:
            fail(f"{identity}: declare a subtitle key in the named release domain")
        if voice_id not in assets or assets[voice_id]["kind"] != "audio-source":
            fail(f"{identity}: declare a localized audio-source asset for the line's voice")
        domain, messages, translations = domains[domain_name]
        subtitles = {tag: subtitle_evidence(domain, tag, key, messages, translations) for tag in paths}
        voices = {}
        for tag, asset in assets[voice_id]["locales"].items():
            blob = asset["path"]
            if blob not in geometry:
                geometry[blob] = wave_geometry(blobs[blob], f"{identity} {tag}")
            frames, rate = geometry[blob]
            voices[tag] = {"frames": frames, "rate": rate, "locale": asset["locale"], "revision": asset["revision"]}
        alignments = cook_alignments(line["alignments"], identity, voices, subtitles, messages, domain)
        dialogue[identity] = {"id": identity, "speaker": speaker, "domain": domain_name, "key": key, "voice": voice_id,
                              "subtitles": subtitles, "voices": voices, "alignments": alignments}
    return dialogue


def cook_content(release: dict, root: Path) -> tuple[list[dict], dict]:
    if "localized_content" not in release["manifest"]:
        return [], {}
    relative = release["manifest"]["localized_content"]
    path = resolve_path(root, relative, "localized content manifest")
    if path.resolve() != root.resolve() / path.relative_to(root):
        fail("localized content manifest must be beneath the release manifest without a symlink")
    specification = read_json(path)
    fields(specification, {"version", "assets", "dialogue"}, set(), "localized content")
    if type(specification["version"]) is not int or specification["version"] != 1:
        fail("localized content: unsupported manifest version")
    assets, blobs, dependencies = cook_assets(specification, release["paths"], root)
    dialogue = cook_dialogue(specification, release, assets, blobs)
    index = (json.dumps({"version": 1, "assets": assets, "dialogue": dialogue}, sort_keys=True,
                        separators=(",", ":")) + "\n").encode()
    if len(index) > MAX_INDEX_BYTES:
        fail(f"cooked localized content index exceeds {MAX_INDEX_BYTES} bytes")
    blobs[INDEX_PATH] = index
    dependencies[relative] = hashlib.sha256(path.read_bytes()).hexdigest()
    return [{"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(), "data": data}
            for name, data in sorted(blobs.items())], dependencies

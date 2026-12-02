#!/usr/bin/env python3
"""Verify the cooked glTF delivery fixture with the native Metal player."""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

FIXTURE = Path(__file__).resolve().parent
SOURCE = "modules/content/scene_cook/tests/fixtures/gltf/maps"
WIDTH, HEIGHT = 128, 64
PALETTE = {"red": bytes((255, 0, 0, 255)), "green": bytes((0, 255, 0, 255))}
BLACK = bytes((0, 0, 0, 255))


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def run(args, cwd, env=None):
    result = subprocess.run(args, cwd=cwd, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=600)
    if result.returncode:
        raise RuntimeError(f"{args!r} exited {result.returncode}\n{result.stdout}")
    return result.stdout


def verify_frame(folder, bits, color):
    actual, = struct.unpack("<I", (folder / "gltf-placement.bin").read_bytes())
    check(actual == bits, f"Game adapter placement: expected {bits:#010x}, got {actual:#010x}")
    frame = (folder / "gltf-frame.rgba").read_bytes()
    check(len(frame) == WIDTH * HEIGHT * 4, "Missing native player readback")
    position, = struct.unpack("<f", struct.pack("<I", bits))
    # Orthographic range [-0.5, 3.5] with 32 pixels per metre. The source's
    # red/black emission map gives a lit left half. Test all interior pixels,
    # leaving a one-pixel margin at rasterized edges and the texel boundary.
    start = round((position + 0.5) * (WIDTH / 4))
    for x in range(WIDTH):
        for y in range(HEIGHT):
            if x in (start - 1, start, start + 15, start + 16) or y in (15, 16, 47, 48):
                continue
            is_lit = start < x < start + 16 and 16 < y < 47
            expected = PALETTE[color] if is_lit else BLACK
            offset = (y * WIDTH + x) * 4
            check(frame[offset:offset + 4] == expected,
                  f"Metal forward-lit readback at ({x}, {y}) disagrees with the {color} Sign at {position}")


def verify_closure(payload):
    resources = load(payload / "assets/catalog.json")["resources"]
    lineage = load(payload / "instances.json")
    instance = lineage["instance"]
    scene = lineage["scene"]
    material = instance["material"]
    dependencies = lineage["dependencies"]
    check(scene.startswith("scene/") and lineage["path"] == "scene.luscn"
          and (payload / lineage["path"]).is_file(), "Saved World does not resolve an assembled scene")
    check({material, instance["mesh"]} <= dependencies.keys(),
          "The published scene does not resolve the saved instance's mesh and material")
    visited = set()

    def visit(identity, parent):
        if identity in visited:
            return
        record = resources[identity]
        artifact = payload / record["path"]
        check(artifact.is_file(), f"Missing cooked artifact {identity} ({record['path']}), referred to by {parent}")
        check(artifact.stat().st_size == record["bytes"] and sha(artifact) == record["sha256"],
              f"Cooked artifact hash/size mismatch for {identity}, referred to by {parent}")
        visited.add(identity)
        for child, key in record["dependency_keys"].items():
            check(child in resources and resources[child]["key"] == key,
                  f"Cooked artifact revision mismatch for {child}, referred to by {identity}")
            visit(child, identity)
        check(set(record["dependencies"]) == set(record["dependency_keys"]),
              f"Incomplete dependency bindings for {identity}")

    for child, key in dependencies.items():
        check(child in resources and resources[child]["key"] == key,
              f"Cooked artifact revision mismatch for {child}, referred to by scene {scene}")
        visit(child, scene)
    check(visited == resources.keys(), "Published catalog includes an unreachable artifact")
    texture = load(payload / resources[material]["path"])["emission_texture"]
    check(texture in resources[material]["dependency_keys"], "Emission map bypasses the cooked material closure")
    [license_id] = [key for key in visited if resources[key]["kind"] == "license"]
    return lineage, resources, material, texture, license_id


def inspect_payload(payload, source_notice, *, remove_texture=False):
    lineage, resources, material, texture, license_id = verify_closure(payload)
    check((payload / resources[license_id]["path"]).read_bytes() == source_notice,
          "Cooked license artifact disagrees with the CC0 source notice")
    if remove_texture:
        artifact = payload / resources[texture]["path"]
        artifact.unlink()
        try:
            verify_closure(payload)
        except RuntimeError as error:
            check(texture in str(error) and material in str(error), f"Closure diagnostic lost its referrer: {error}")
            print(error)
        else:
            raise RuntimeError("Closure accepted an omitted indirect texture")
    return {
        "lineage": lineage, "emission": texture, "emissionKey": resources[texture]["key"],
        "resources": resources, "scene": {"path": "scene.luscn", "bytes": (payload / "scene.luscn").stat().st_size,
                                         "sha256": sha(payload / "scene.luscn")},
    }


def sdk_identity(sdk):
    manifest = load(sdk / "share/Ludus/LudusSdkManifest.json")
    return {key: manifest[key] for key in ("version", "source_revision", "target_triple", "compiler_version",
                                          "sdk_variant", "distro_baseline", "dependencies")}


def shipped_notices(extraction, sdk_manifest, sdk_share, executable):
    # Inspect actual linked symbols alongside the SDK inventory. The build-only
    # SceneCook uses stb and MikkTSpace; neither may enter the game executable.
    symbols = run(["/usr/bin/nm", executable], extraction)
    for symbol in ("_yyjson_read_opts", "_LUDUS_PRIVATE_XXH3_64bits"):
        check(symbol in symbols, f"Could not establish the linked notice mapping for {symbol}")
    for symbol in ("_stbi_load", "_genTangSpace", "PublishLevel"):
        check(symbol not in symbols, f"Build-side SceneCook symbol is linked into the game: {symbol}")
    dependencies = {item["name"]: item for item in sdk_manifest["dependencies"]}
    paths = {"yyjson": "yyjson-LICENSE.txt", "xxHash": "xxhash-LICENSE",
             "stb_image": "stb-LICENSE.txt", "MikkTSpace": "mikktspace-LICENSE.txt"}
    for name in paths:
        check(name in dependencies, f"SDK inventory has no redistribution mapping for {name}")
    notices = {}
    for name, path in {"Ludus": "LICENSE", **paths}.items():
        shipped = extraction / "licenses/Ludus" / path
        check(shipped.is_file() and sha(shipped) == sha(sdk_share / "licenses" / path),
              f"Missing or mismatched SDK notice for {name}: {shipped}")
        notices[name] = {"path": str(shipped.relative_to(extraction)),
                         "dependency": dependencies.get(name), "sha256": sha(shipped)}
    if any(extraction.glob("*.app/Contents/Frameworks/libOpenImageDenoise*.dylib")):
        installed = sdk_share / "licenses/OpenImageDenoise"
        check("OpenImageDenoise" in dependencies and installed.is_dir(),
              "SDK lacks its OpenImageDenoise dependency or license inventory")
        for original in sorted(installed.rglob("*")):
            if original.is_file():
                shipped = extraction / "licenses/Ludus" / original.relative_to(sdk_share / "licenses")
                check(shipped.is_file() and sha(shipped) == sha(original), f"Missing OIDN notice: {shipped}")
                notices[str(original.relative_to(installed))] = {
                    "path": str(shipped.relative_to(extraction)), "sha256": sha(shipped),
                    "dependency": dependencies.get("OpenImageDenoise"),
                }
    return notices


def release(args):
    sys.path.insert(0, str(args.tools / "scripts/python"))
    from ludus_tools.package_verify import extract_archive

    sdk = sdk_identity(args.sdk)
    source_notice = (args.tools / SOURCE / "LICENSE.txt").read_bytes()
    archive = args.package / "game.zip"
    with tempfile.TemporaryDirectory(prefix="ludus-gltf-release-") as temporary:
        root = Path(temporary).resolve()
        initial = root / "extraction"
        initial.mkdir()
        extract_archive(archive, initial)
        relocated = root / "moved native game"
        initial.rename(relocated)
        manifest = load(relocated / "build-info.json")
        application = relocated / manifest["entryPoint"]
        payload = application.parent.parent / "Resources/qualified-content"
        check(manifest["targetPlatform"].startswith("macos-"), "Expected a native macOS package")
        check(manifest["sdk"]["flavor"] == "Release", "Archive does not record a Release SDK")
        for field in ("source_revision", "target_triple", "sdk_variant", "compiler_version"):
            check(manifest["sdk"][field] == sdk[field], f"Archive SDK {field} differs from the installed SDK")
        check(not any(path.suffix.lower() in {".gltf", ".glb", ".blend"}
                      or path.name.endswith(".world.json") or path.name == "gltf_delivery_cook"
                      for path in relocated.rglob("*")),
              "Raw sources or the cooker entered the native package")
        notice_path = relocated / "licenses/GltfMaps/LICENSE.txt"
        check(notice_path.read_bytes() == source_notice, "Missing or wrong shipped glTF source notice")
        evidence = inspect_payload(payload, source_notice)
        if args.omit_texture:
            disposable = root / "broken closure"
            shutil.copytree(payload, disposable)
            inspect_payload(disposable, source_notice, remove_texture=True)

        # The launched process cannot reach the SDK, Editor, project source or
        # project caches. Its cwd, home and temporary directory start empty.
        forbidden = {path.resolve() for path in (args.sdk, args.project, args.tools)}
        profile = root / "relocated.sb"
        profile.write_text("(version 1)\n(allow default)\n" + "".join(
            f"(deny file-read* (subpath {json.dumps(str(folder))}))\n" for folder in sorted(forbidden)))
        launch = root / "unrelated working directory"
        launch.mkdir()
        runtime_env = {"PATH": os.defpath, "HOME": str(launch), "TMPDIR": str(launch),
                       "LUDUS_DIAGNOSTIC_INTERACTIVE": "0"}
        run(["/usr/bin/codesign", "--verify", "--strict", "--deep", application.parents[2]], launch, runtime_env)
        run(["/usr/bin/sandbox-exec", "-f", profile, application], launch, runtime_env)
        verify_frame(launch, args.bits, args.color)
        evidence["notices"] = shipped_notices(relocated, sdk, args.sdk / "share/Ludus", application)
        evidence.update({"archiveSha256": sha(archive), "sdk": sdk, "platform": manifest["targetPlatform"],
                         "renderer": "forward_lit/Metal", "hostOS": platform.mac_ver()[0], "placementBits": f"{args.bits:#010x}",
                         "source": SOURCE + "/scene.gltf", "gltfVersion": "2.0",
                         "sourceSha256": args.source_sha, "assetNotice": str(notice_path.relative_to(relocated)),
                         "color": args.color, "payloadRoot": str(payload.relative_to(relocated))})
        if args.previous:
            previous = load(args.previous)
            current = evidence["lineage"]
            old = previous["lineage"]
            check(current["instance"] == old["instance"] and current["scene"] == old["scene"]
                  and current["dependencies"].keys() == old["dependencies"].keys()
                  and evidence["emission"] == previous["emission"],
                  "Explicit reimport changed the saved instance or a logical asset identity")
            check(evidence["emissionKey"] != previous["emissionKey"],
                  "Explicit reimport did not publish a new emission texture key")
        if args.evidence:
            args.evidence.write_text(json.dumps(evidence, sort_keys=True), encoding="utf-8")
        print(json.dumps(evidence, sort_keys=True))


def prepare_release(project, tools, sdk):
    env = dict(os.environ)
    env["PYTHONPATH"] = str(tools / "scripts/python")
    env["PATH"] = os.pathsep.join((str(tools / "out/host-tools/venv/bin"),
                                   str(tools / "out/host-tools/bin"), os.defpath))
    run([sys.executable, "-m", "ludus_tools", "project", "repair", project,
         "--tools", tools, "--sdk", sdk, "--profile", "macos-clang-release", "--no-web"], project, env)


def configure(sdk, tools, source, build):
    executable = tools / "out/host-tools/venv/bin"
    baseline = sdk_identity(sdk)["distro_baseline"].removeprefix("macos-")
    run([executable / "cmake", "-S", source, "-B", build, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release",
         "-DLudus_DIR=" + str(sdk / "lib/cmake/Ludus"),
         "-DCMAKE_MAKE_PROGRAM=" + str(executable / "ninja"),
         "-DCMAKE_CXX_COMPILER=" + str(tools / "out/host-tools/bin/clang++"),
         "-DCMAKE_OSX_SYSROOT=" + str(tools / "out/host-tools/macos-sdk"),
         "-DCMAKE_OSX_DEPLOYMENT_TARGET=" + baseline,
         "-DCMAKE_CXX_FLAGS=-isystem " + str(tools / "out/host-tools/libcxx-include"),
         "-DLUDUS_SLANG_COMPILER=" + str(tools / "out/shader-tools/slang/bin/slangc")], source)
    run([executable / "cmake", "--build", build, "--target", "GltfDelivery"], source)


def standalone(args):
    with tempfile.TemporaryDirectory(prefix="ludus-gltf-sdk-") as temporary:
        root = Path(temporary).resolve()
        relocated = root / "relocated SDK"
        shutil.copytree(args.sdk, relocated, symlinks=True)
        results = []
        for name in ("first project", "different independent project"):
            project = root / name
            shutil.copytree(FIXTURE, project)
            shutil.copytree(args.tools / SOURCE, project / "source")
            build = project / "build"
            configure(relocated, args.tools, project, build)
            run([build / "GltfDelivery"], build)
            verify_frame(build, 0, "red")
            results.append(inspect_payload(build / "qualified-content", (project / "source/LICENSE.txt").read_bytes()))
            time.sleep(1)  # Cross a wall-clock second between the independent cooks.
        before, after = results
        changed = {name: [before["resources"].get(name), after["resources"].get(name)]
                   for name in before["resources"].keys() | after["resources"].keys()
                   if before["resources"].get(name) != after["resources"].get(name)}
        check(not changed, "Earliest observed difference is in cooked artifacts: "
              + json.dumps(changed, sort_keys=True))
        check(before["scene"] == after["scene"], "First difference is the assembled scene.luscn")
        check(before["lineage"] == after["lineage"], "Saved instance or scene dependency identities differ")
        by_path = {record["path"]: [record["bytes"], record["sha256"]]
                   for record in before["resources"].values()}
        print(json.dumps({"sdk": sdk_identity(relocated), "renderer": "forward_lit/Metal",
                          "hostOS": platform.mac_ver()[0],
                          "source": SOURCE + "/scene.gltf", "gltfVersion": "2.0",
                          "sourceSha256": sha(args.tools / SOURCE / "scene.gltf"),
                          "scene": before["scene"], "cookedFiles": by_path}, sort_keys=True))


def replace_emission(source):
    document = load(source)
    # glTF maps v1 embeds two RGBA texels, red then black. Change only the
    # emission image to green then black, retaining all indices and source IDs.
    def chunk(name, body):
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(b"\x00" + PALETTE["green"] + BLACK)) + chunk(b"IEND", b""))
    index = document["materials"][0]["emissiveTexture"]["index"]
    image = document["textures"][index]["source"]
    document["images"][image]["uri"] = "data:image/png;base64," + base64.b64encode(png).decode("ascii")
    source.write_text(json.dumps(document), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    sdk = commands.add_parser("standalone")
    for name in ("sdk", "tools"):
        sdk.add_argument("--" + name, type=lambda path: Path(path).resolve(), required=True)
    frame = commands.add_parser("frame")
    frame.add_argument("folder", type=Path)
    frame.add_argument("bits", type=lambda value: int(value, 0))
    frame.add_argument("color", choices=PALETTE)
    prepare = commands.add_parser("prepare-release")
    for name in ("project", "tools", "sdk"):
        prepare.add_argument(name, type=lambda path: Path(path).resolve())
    package = commands.add_parser("release")
    for name in ("package", "tools", "sdk", "project"):
        package.add_argument("--" + name, type=lambda path: Path(path).resolve(), required=True)
    package.add_argument("--bits", type=lambda value: int(value, 0), required=True)
    package.add_argument("--color", choices=PALETTE, required=True)
    package.add_argument("--source-sha", required=True)
    package.add_argument("--evidence", type=Path)
    package.add_argument("--previous", type=Path)
    package.add_argument("--omit-texture", action="store_true")
    change = commands.add_parser("replace-emission")
    change.add_argument("source", type=Path)
    options = parser.parse_args()
    if options.command == "standalone":
        standalone(options)
    elif options.command == "frame":
        verify_frame(options.folder, options.bits, options.color)
    elif options.command == "prepare-release":
        prepare_release(options.project, options.tools, options.sdk)
    elif options.command == "release":
        release(options)
    else:
        replace_emission(options.source)


if __name__ == "__main__":
    main()

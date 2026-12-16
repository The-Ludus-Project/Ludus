"""Stage a verified signed mobile Release in a new private directory. Never upload it."""
from __future__ import annotations

import argparse
import datetime
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import tempfile
import zipfile

from android_tools import read_android_pins, resolve_sdk
from mobile_apk import ABI, GAME, RUNTIME, ROOT, digest, inspect, provenance, run
from mobile_probe import ndk_prebuilt
from sign_mobile_smoke import sign


def check(condition, remedy):
    if not condition:
        raise ValueError(remedy)


def match(pattern, text, remedy):
    result = re.search(pattern, text, re.MULTILINE)
    check(result, remedy)
    return result[1]


def release_metadata(build, platform, identifier, version, number):
    manifest = json.loads((build / "cmake/LudusSdkManifest.json").read_text())
    check(manifest["target_os"] == platform and manifest["build_flavor"] == manifest["build_type"] == "Release"
          and manifest["sdk_variant"].endswith("-playable-ON")
          and "simulator" not in manifest["target_triple"] and not any(manifest["sanitizers"].values()),
          "Build the playable device Release preset without sanitizers.")
    check(re.fullmatch(r"[0-9a-f]{40}", manifest["source_revision"]), "Reconfigure from a Git checkout.")
    check(re.fullmatch(r"[0-9]+[.][0-9]+[.][0-9]+", version) and 1 <= number <= 2100000000,
          "Supply a three-part numeric version and a positive build number up to 2100000000.")
    segment = r"[A-Za-z][A-Za-z0-9_]*" if platform == "Android" else r"[A-Za-z0-9-]+"
    check(re.fullmatch(segment + r"(?:\." + segment + ")+", identifier),
          "Supply a dot-separated application identifier for the selected platform.")
    return {"platform": platform, "applicationId": identifier, "version": version, "build": number,
            "revision": manifest["source_revision"], "storeAcceptance": "pending"}


def apple_uuid(path):
    return match(r"^UUID: ([0-9A-Fa-f-]+) \(arm64\)", run("xcrun", "dwarfdump", "--uuid", path),
                 "Rebuild the arm64 app and its dSYM together.")


def archive_ios(options, mobile, stage, report):
    archive = stage / "Ludus.xcarchive"
    source = mobile / "ludus_mobile.app"
    bundle = archive / "Products/Applications/ludus_mobile.app"
    symbols = archive / "dSYMs/ludus_mobile.app.dSYM"
    symbols.parent.mkdir(parents=True)
    executable = source / "ludus_mobile"
    run("xcrun", "dsymutil", executable, "-o", symbols)
    address = match(r"^([0-9a-fA-F]+) T _main$", run("xcrun", "nm", executable),
                    "Rebuild with the mobile entry point and symbols.")
    dwarf = symbols / "Contents/Resources/DWARF/ludus_mobile"
    location = run("xcrun", "atos", "-arch", "arm64", "-o", dwarf, "0x" + address)
    report["symbolicated"] = match(r"(host\.mm:\d+)", location, "Rebuild with debug line information.")
    check((source / "mobile-play.lupak").is_file() and (source / "mobile-play.metallib").is_file(),
          "Rebuild the playable app with its pack and Metal library.")
    with tempfile.TemporaryDirectory(dir=stage) as scratch:
        unsigned = Path(scratch) / source.name
        shutil.copytree(source, unsigned)
        info = plistlib.loads((unsigned / "Info.plist").read_bytes())
        info.update(CFBundleIdentifier=options.identifier, CFBundleVersion=str(options.number),
                    CFBundleShortVersionString=options.version, CFBundleDisplayName="Ludus M6",
                    CFBundleName="Ludus M6", CFBundleSupportedPlatforms=["iPhoneOS"])
        if options.icons:
            partial = Path(scratch) / "icons.plist"
            run("xcrun", "actool", options.icons, "--compile", unsigned, "--platform", "iphoneos",
                "--minimum-deployment-target", info["MinimumOSVersion"], "--target-device", "iphone",
                "--target-device", "ipad", "--app-icon", "AppIcon", "--output-partial-info-plist", partial)
            info.update(plistlib.loads(partial.read_bytes()))
        check(options.channel != "app-store" or "CFBundleIcons" in info,
              "Supply --icons with a .xcassets catalog containing AppIcon for the store archive.")
        (unsigned / "Info.plist").write_bytes(plistlib.dumps(info))
        run("xcrun", "strip", "-S", "-x", unsigned / executable.name)
        team = sign(unsigned, bundle, options.profile, False, channel=options.channel)
    binary = bundle / executable.name
    report["sdk"] = run("xcrun", "--sdk", "iphoneos", "--show-sdk-version").strip()
    report["uuid"] = apple_uuid(binary)
    check(apple_uuid(symbols) == report["uuid"], "Rebuild the dSYM from the exact archived binary.")
    properties = {"ApplicationPath": "Applications/" + bundle.name, "Architectures": ["arm64"], "Team": team,
                  **{key: info[key] for key in ("CFBundleIdentifier", "CFBundleShortVersionString", "CFBundleVersion")}}
    (archive / "Info.plist").write_bytes(plistlib.dumps({
        "ArchiveVersion": 2, "Name": "Ludus", "SchemeName": "Ludus", "ApplicationProperties": properties,
        "CreationDate": datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)}))
    ipa = stage / "Ludus.ipa"
    with zipfile.ZipFile(ipa, "w", compression=zipfile.ZIP_DEFLATED) as package:
        for path in sorted(bundle.rglob("*")):
            if path.is_file():
                package.write(path, Path("Payload") / path.relative_to(bundle.parent))
    report.update(channel=options.channel, ipaSha256=digest(ipa.read_bytes()),
                  executableSha256=digest(binary.read_bytes()), symbolsSha256=digest(dwarf.read_bytes()))


def apk_identity(apk, tools):
    certificate = run(tools / "apksigner", "verify", "--print-certs", apk)
    signers = re.findall(r"^Signer #\d+ certificate SHA-256 digest: ([0-9a-f]{64})$", certificate, re.MULTILINE)
    check(len(signers) == 1 and "CN=Android Debug" not in certificate, "Sign with one non-debug fixture key.")
    manifest = run(tools / "aapt", "dump", "badging", apk)
    identity = re.search(r"^package: name='([^']+)' versionCode='(\d+)' versionName='([^']+)'", manifest, re.MULTILINE)
    check(identity and "application-debuggable" not in manifest, "Build a non-debuggable Release APK.")
    target = match(r"^targetSdkVersion:'([0-9]+)'", manifest, "Supply an APK with a target SDK.")
    return {"targetSdk": int(target), "applicationId": identity[1], "build": int(identity[2]), "version": identity[3],
            "signerSha256": signers[0], "apkSha256": digest(apk.read_bytes())}


def check_android_payload(apk, bundle, symbols, native, llvm, report):
    with zipfile.ZipFile(apk) as package, zipfile.ZipFile(bundle) as modules, zipfile.ZipFile(symbols) as retained:
        for name in (GAME, RUNTIME):
            entry = f"{ABI}/{name}"
            library = package.read("lib/" + entry)
            check(modules.read("base/lib/" + entry) == library, f"Rebuild both packages with the same {name}.")
            stripped = subprocess.check_output([llvm / "llvm-strip", "--strip-unneeded", "-o", "-", native / name])
            check(library == stripped, f"Rebuild {name} and strip it with the pinned NDK.")
            debug = retained.read(entry + ".dbg")
            check(debug == modules.read("BUNDLE-METADATA/com.android.tools.build.debugsymbols/" + entry + ".dbg"),
                  f"Regenerate matching bundle symbols for {name}.")
        check(modules.read("base/assets/mobile-play.lupak") == package.read("assets/mobile-play.lupak"),
              "Rebuild both packages with the same playable route.")
        with tempfile.TemporaryDirectory(dir=apk.parent) as scratch:
            path = Path(scratch) / GAME
            path.write_bytes(retained.read(f"{ABI}/{GAME}.dbg"))
            for binary in (path, native / GAME):
                identifier = match(r"Build ID: ([a-f0-9]+)", run(llvm / "llvm-readelf", "-n", binary),
                                   "Link the game with a build ID.")
                check(report.setdefault("buildId", identifier) == identifier, "Regenerate symbols for this build ID.")
            address = match(r"^([0-9a-f]+) T android_main$", run(llvm / "llvm-nm", path),
                            "Retain android_main in the native symbols.")
            location = run(llvm / "llvm-addr2line", "-e", path, "0x" + address)
            report["symbolicated"] = match(r"(host\.cpp:\d+)", location, "Rebuild with native debug lines.")


def package_android(options, mobile, stage, report):
    pins = read_android_pins(ROOT)
    sdk = resolve_sdk(ROOT, Path.home(), os.environ)
    prebuilt = sdk and ndk_prebuilt(sdk / "ndk" / pins["ndk"])
    check(prebuilt, "Install the pinned NDK with ./init.sh --cli --android-only.")
    tools = sdk / "build-tools" / pins["buildTools"]
    password = "LUDUS_KEYSTORE_PASSWORD"
    check(os.environ.get(password) and options.keystore.is_file(),
          "Select a keystore and set LUDUS_KEYSTORE_PASSWORD for the store and key.")
    project = ROOT / "apps/mobile/android"
    environment = os.environ.copy()
    del environment[password]
    subprocess.run(["gradle", "-p", project, f"-PsmokeApplicationId={options.identifier}",
                    f"-PdistributionVersionCode={options.number}", f"-PdistributionVersionName={options.version}",
                    f"-PnativeLibs={mobile / 'jniLibs'}", f"-PplayAssets={mobile / 'assets'}",
                    "recordGameActivity", "checkDistributionBundle"], env=environment, check=True)
    outputs = project / "build/outputs"
    release = outputs / "apk/release"
    apk = stage / "Ludus.apk"
    bundle = stage / "Ludus.aab"
    symbols = stage / "native-debug-symbols.zip"
    shutil.copyfile(outputs / "native-debug-symbols/release" / symbols.name, symbols)
    # Thanks to Android Developers, "Build your app from the command line", signing section:
    # https://developer.android.com/build/building-cmdline#sign_cmdline
    # APK signing and bundle JAR signing use different tools. Never pass the password as an argument.
    run(tools / "apksigner", "sign", "--ks", options.keystore, "--ks-key-alias", options.alias,
        "--ks-pass", "env:" + password, "--v4-signing-enabled", "false", "--out", apk,
        release / "LudusMobileSmoke-release-unsigned.apk")
    store = ["-keystore", options.keystore, "-storepass:env", password]
    run("jarsigner", *store, "-signedjar", bundle, outputs / "bundle/release/LudusMobileSmoke-release.aab",
        options.alias)
    run("jarsigner", "-verify", "-strict", *store, bundle, options.alias)
    identity = apk_identity(apk, tools)
    check(all(identity[key] == report[key] for key in ("applicationId", "version", "build")),
          "Rebuild the APK with the requested identifier, version and build number.")
    check("android-" + str(identity["targetSdk"]) == pins["platform"], "Restore the pinned target SDK.")
    report.update(identity, bundleSha256=digest(bundle.read_bytes()), symbolsSha256=digest(symbols.read_bytes()))
    native = mobile / "jniLibs" / ABI
    check_android_payload(apk, bundle, symbols, native, prebuilt / "bin", report)
    evidence = provenance(mobile.parent.parent, json.loads((release / "game-activity.json").read_text()),
                          pins, report["apkSha256"])
    # M5 compares unstripped bytes. M6 has independently matched the pinned strip output above.
    with zipfile.ZipFile(apk) as package:
        evidence["nativeSha256"] = digest(package.read(f"lib/{ABI}/{GAME}"))
    report["package"] = inspect(apk, ABI, pins["gameActivity"], pins, evidence, sdk)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    platforms = parser.add_subparsers(required=True)
    ios = platforms.add_parser("ios")
    ios.set_defaults(platform="iOS", package=archive_ios)
    ios.add_argument("--profile", required=True, type=Path)
    ios.add_argument("--channel", required=True, choices=("development", "ad-hoc", "app-store"))
    ios.add_argument("--icons", type=Path)
    android = platforms.add_parser("android")
    android.set_defaults(platform="Android", package=package_android)
    android.add_argument("--keystore", required=True, type=Path)
    android.add_argument("--alias", required=True)
    for command in (ios, android):
        command.add_argument("--identifier", required=True)
        command.add_argument("--version", required=True)
        command.add_argument("--number", type=int, required=True)
        command.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    build = ROOT / "out/build" / (options.platform.lower() + "-clang-release")
    try:
        destination = options.output.resolve()
        check(not destination.exists(), "Choose a new output directory to preserve earlier releases.")
        report = release_metadata(build, options.platform, options.identifier, options.version, options.number)
        destination.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=destination.parent) as scratch:
            stage = Path(scratch)
            options.package(options, build / "apps/mobile", stage, report)
            (stage / "release.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
            stage.rename(destination)
        print(f"Verified local release at {destination}. Store acceptance remains pending.")
    except (OSError, ValueError, KeyError, subprocess.SubprocessError, zipfile.BadZipFile) as error:
        parser.exit(1, f"Packaging failed ({error}). Check the Release build and local signing setup.\n")


if __name__ == "__main__":
    main()

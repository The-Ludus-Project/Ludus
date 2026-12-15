"""Check or explicitly repair the installed mobile SDK consumer using shared project setup."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess

from android_tools import read_android_pins, resolve_sdk
from ludus_tools import project_setup as setup
from ludus_tools.cmake_setup import inspect_project_setup
from ludus_tools.errors import ToolingError
from ludus_tools.identity import load_prefix_manifest
from mobile_probe import ndk_prebuilt

ROOT = Path(__file__).resolve().parents[2]


def profile_inputs(root, profile, sdk, configured):
    presets = setup.read_object(root / "config/cmake/mobile-presets.json")
    profiles = {item["name"]: item for item in presets["configurePresets"]}
    if profile not in profiles or profiles[profile].get("hidden"):
        raise ValueError("Select a mobile configure preset from config/cmake/mobile-presets.json.")
    base = profiles[profiles[profile]["inherits"]]
    variables = {**base["cacheVariables"], **profiles[profile]["cacheVariables"]}
    tools = root / "out/host-tools"
    variables.update(CMAKE_CXX_COMPILER=str(configured["compiler"]),
                     CMAKE_PREFIX_PATH=str(sdk), Ludus_DIR=str(sdk / "lib/cmake/Ludus"),
                     LUDUS_HOST_TOOLS_PREFIX=str(tools), CMAKE_MAKE_PROGRAM=str(configured["ninja"]))
    toolchain = Path(base["toolchainFile"].replace("${sourceDir}", str(root)))
    configured["toolchain"] = toolchain
    if profile.startswith("android-"):
        pins = read_android_pins(root)
        android = resolve_sdk(root, Path.home(), os.environ)
        if android is None:
            raise ValueError("Missing Android SDK. Run ./init.sh --cli --android-only.")
        ndk = android / "ndk" / pins["ndk"]
        variables["LUDUS_ANDROID_NDK"] = str(ndk)
        prebuilt = ndk_prebuilt(ndk)
        if prebuilt is None:
            raise ValueError(f"Missing NDK tools under {ndk}. Run ./init.sh --cli --android-only.")
        configured["glslc"] = setup.executable(ndk / "shader-tools" / prebuilt.name / "glslc")
        configured["ndk"] = ndk / "source.properties"
        configured["linker"] = setup.executable(tools / "bin/ld.lld")
    else:
        variables.pop("CMAKE_OBJCXX_COMPILER", None)
        sdk_path = subprocess.check_output(["xcrun", "--sdk", variables["LUDUS_IOS_SDK"], "--show-sdk-path"],
                                           text=True).strip()
        configured["sdk"] = Path(sdk_path) / "SDKSettings.json"
        for name in ("metal", "metallib"):
            try:
                path = subprocess.check_output(["xcrun", "--sdk", variables["LUDUS_IOS_SDK"], "--find", name],
                                               text=True).strip()
            except subprocess.CalledProcessError as error:
                raise ValueError(f"Missing {name}. Install the Metal Toolchain in Xcode Settings > Components.") from error
            configured[name] = setup.executable(Path(path))
    return {profile: {"toolchainFile": str(toolchain), "generator": "Ninja", "cacheVariables": variables}}


def qualify(source: Path, profile: str, sdk: Path, repair: bool, device: bool, root: Path = ROOT):
    identity = load_prefix_manifest(sdk)
    configured = setup.tools(root)
    env = setup.environment(root)
    records = profile_inputs(root, profile, sdk, configured)
    cache = records[profile]["cacheVariables"]
    if identity.flavor != cache["LUDUS_BUILD_FLAVOR"] or "Audio" not in identity.components:
        raise ValueError(f"Install the {profile} SDK with LUDUS_MOBILE_PLAYABLE=ON.")
    setup.verify_tool_versions(configured, root, setup.run_command, env, identity)
    signature = setup._signature(configured, records, {str(sdk): setup.compute_stamp(sdk)})
    tree = source / "out/build" / profile
    stamp = tree / ".mobile-setup.json"
    local_path = source / "CMakeUserPresets.json"
    ide_path = source / ".vscode/settings.json"
    local, ide = setup.prepare_local_presets(source, configured, records, cache["CMAKE_BUILD_TYPE"],
                                             keep_web=True, standalone=True)
    cmake = str(configured["cmake"])
    name = "ludus-local-" + profile
    if repair:
        with setup.BuildTreeLock(tree):
            stamp.unlink(missing_ok=True)
            setup.write_object(local_path, local)
            ide["cmake.useCMakePresets"] = "always"
            ide.pop("cmake.cmakePath", None)
            setup.write_object(ide_path, ide)
            setup._list(source, configured, records, setup.run_command, env)
            setup.run_command([cmake, "--fresh", "--preset", name], cwd=source, env=env)
            setup.run_command([cmake, "--build", "--preset", name], cwd=source, env=env)
            setup.write_object(stamp, {"signature": signature})
    saved = setup.read_object(local_path)
    for kind in ("configurePresets", "buildPresets", "testPresets"):
        expected = local[kind][-1]
        if expected not in saved.get(kind, []):
            raise ValueError(f"Missing or stale {kind} entry for {profile}. Rerun with --repair.")
    if (ide.get("cmake.useCMakePresets") != "always" or ide.get("cmake.cmakePath", cmake) != cmake or
            setup.read_object(stamp).get("signature") != signature or not (tree / "CMakeCache.txt").is_file()):
        raise ValueError("IDE, SDK or toolchain inputs changed. Rerun with --repair.")
    inspect_project_setup(cmake, str(configured["ninja"]), source, tree, env, profile,
                          compiler=str(configured["compiler"]), sdk_prefix=str(sdk))
    if device:
        setup.run_command([str(configured["ctest"]), "--preset", name], cwd=source, env=env)
        print("Installed mobile SDK consumer passed on the selected target.")
    else:
        print("Installed mobile SDK setup checked. Runtime unverified. Select LUDUS_MOBILE_DEVICE and --device.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile")
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--source", type=Path, default=ROOT / "out/mobile-consumer")
    parser.add_argument("--repair", action="store_true")
    parser.add_argument("--device", action="store_true")
    args = parser.parse_args()
    sdk = args.sdk or ROOT / "out/install" / args.profile
    try:
        if args.repair and args.source == ROOT / "out/mobile-consumer":
            args.source.mkdir(parents=True, exist_ok=True)
            for name in ("main.cpp", "CMakeLists.txt"):
                (args.source / name).write_bytes((ROOT / "tests/mobile_sdk" / name).read_bytes())
        qualify(args.source.resolve(), args.profile, sdk.resolve(), args.repair, args.device)
    except (OSError, ValueError, ToolingError, subprocess.SubprocessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()

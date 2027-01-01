"""Shared read-only setup diagnosis and explicit local repair for CLI/Editor.

Only trusted tooling is executed. Open never imports project-owned Python or
runs bootstrap hooks. Repair owns marked presets and local SDK overrides only.
"""
from __future__ import annotations

import hashlib
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from contextlib import nullcontext, redirect_stdout
from dataclasses import replace
from pathlib import Path

from .buildlock import BuildTreeLock
from .errors import (BOOTSTRAP_STALE, INVALID_PROJECT, MANIFEST_INVALID, MISSING_TOOLS,
                     RELEASE_ENGINE_MISSING, SDK_NOT_FOUND, UNRESOLVED_LOCK, ToolingError)
from .identity import detect_msvc_version, load_prefix_manifest
from .lockfile import parse_local_settings_file
from .operations import PRESET_FLAVOR, locate_project, resolve_project
from .resolve import Resolution, compute_stamp, write_stamp
from .sdkstore import SdkStore
from .descriptor import parse_descriptor_file
from .native import (WINDOWS_CONFIGURATIONS, WINDOWS_TARGET, is_visual_studio_profile,
                     validate_target, visual_studio_configure_fields)
from .toolchain import PINNED_LLVM_MAJOR
from .shader_tools import REPAIR_MESSAGE, preparation_steps, project_shader_tools, verify_translator

OWNER = "ludus.dev/project-setup/1"
# Setup adds the missing rules to a project. Checked-in examples list them all, so setup leaves them unchanged.
IGNORE_RULES = (b"/CMakeUserPresets.json", b"/.ludus/", b"/.ludus-trash/", b"/assets/.scene-writer.lock", b".DS_Store")


def read_object(path: Path) -> dict:
    if not path.exists():
        return {}
    try:
        value = json.loads(path.read_text())
    except (ValueError, OSError) as exc:
        raise ToolingError(INVALID_PROJECT, f"Cannot read {path}: {exc}") from exc
    if not isinstance(value, dict):
        raise ToolingError(INVALID_PROJECT, f"Expected JSON object: {path}")
    return value


def write_object(path: Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".setup-tmp")
    temporary.write_text(json.dumps(value, indent=2) + "\n")
    temporary.replace(path)


def preset_for(source: Path, profile: str) -> str:
    for item in read_object(source / "CMakeUserPresets.json").get("configurePresets", []):
        if isinstance(item, dict) and item.get("vendor", {}).get(OWNER) == profile:
            return item["name"]
    return profile


def cmake_for(source: Path, profile: str, fallback: str) -> str:
    """Select the same owned CMake for CLI, Editor and generation builds."""
    selected = preset_for(source, profile)
    for item in read_object(source / "CMakeUserPresets.json").get("configurePresets", []):
        if item.get("name") == selected and OWNER in item.get("vendor", {}):
            return str(executable(Path(item["cmakeExecutable"])))
    return fallback


def preset_names(path: Path, seen=None) -> set[str]:
    seen = set() if seen is None else seen
    path = path.resolve()
    if path in seen:
        return set()
    if len(seen) >= 32:
        raise ToolingError(INVALID_PROJECT, "Too many preset includes")
    seen.add(path)
    obj = read_object(path)
    names = {p["name"] for p in obj.get("configurePresets", [])}
    for include in obj.get("include", []):
        names.update(preset_names(path.parent / include, seen))
    return names


def executable(path: Path) -> Path:
    # Keep the managed path, including symlinks, for SDK ABI/tool selection.
    if not path.is_file() or not os.access(path, os.X_OK):
        raise ToolingError("MissingTools", f"Missing executable: {path}; prepare the tooling checkout")
    return path


def tools(root: Path, *, needs_ninja: bool = True) -> dict:
    if os.name == "nt":
        scripts = root / "out/host-tools/venv/Scripts"
        compiler = shutil.which("cl.exe")
        if not compiler:
            raise ToolingError("MissingTools", "Open the x64 VS 2022 developer shell with MSVC 14.44 and the Windows SDK")
        configured = {name: executable(scripts / (name + ".exe")) for name in ("cmake", "ctest")}
        configured["compiler"] = executable(Path(compiler))
        if needs_ninja:
            configured["ninja"] = executable(scripts / "ninja.exe")
        return configured

    venv = root / "out/host-tools/venv/bin"
    return {"cmake": executable(venv / "cmake"), "ctest": executable(venv / "ctest"),
            "ninja": executable(venv / "ninja"),
            "compiler": executable(root / "out/host-tools/bin/clang++")}


def run_command(argv, *, cwd, env):
    result = subprocess.run(argv, cwd=cwd, env=env, text=True, capture_output=True, timeout=600)
    if result.returncode:
        raise ToolingError("ConfigureFailed", (result.stdout[-4096:] + result.stderr[-4096:]).strip())
    print(result.stdout, end="")
    return result.stdout


def run_preparation(argv, *, cwd, env):
    """Run one engine preparation step for the CLI: a full engine build has no time limit.

    Output goes to stderr as it is produced, so a long build shows progress and
    ``--json`` keeps stdout for its result.
    """
    sys.stderr.flush()
    result = subprocess.run(argv, cwd=cwd, env=env, stdout=sys.stderr, stderr=sys.stderr, check=False)
    if result.returncode:
        raise ToolingError("BuildFailed", f"Preparing the engine failed: '{_format_command_line(argv)}' exited with "
                                          f"{result.returncode}; its output is above. The project was not changed. "
                                          "Fix the reported problem and run the same command again.")
    return ""


def _format_command_line(argv) -> str:
    """Quote ``argv`` so that it can be pasted into this host's shell."""
    arguments = [str(argument) for argument in argv]
    return subprocess.list2cmdline(arguments) if os.name == "nt" else shlex.join(arguments)


def environment(root: Path) -> dict:
    env = os.environ.copy()
    venv_scripts = "Scripts" if os.name == "nt" else "bin"
    entries = (root / "out/host-tools/bin", root / "out/host-tools/venv" / venv_scripts)
    env["PATH"] = os.pathsep.join(map(str, entries)) + os.pathsep + env.get("PATH", "")
    env["CONAN_HOME"] = str(root / "out/conan/home")
    env["CONAN_NON_INTERACTIVE"] = "1"
    env.pop("BUTLER_API_KEY", None)
    return env


def supported_project(path: Path, profile: str | None = None):
    paths = locate_project(path)
    descriptor = parse_descriptor_file(paths.descriptor_path)
    if profile is not None:
        descriptor = replace(descriptor, preset=profile)
    if descriptor.version != 2 or descriptor.provider != "cmake" or descriptor.preset not in PRESET_FLAVOR:
        raise ToolingError(INVALID_PROJECT, "Setup requires a saved version-2 native CMake project")
    source = (paths.project_dir / descriptor.source_dir).resolve()
    if not (source / "CMakeLists.txt").is_file():
        raise ToolingError(INVALID_PROJECT, "Missing CMakeLists.txt")
    return paths, descriptor, source


def validate_native_identity(identity, descriptor):
    validate_target(identity, descriptor.preset)
    if identity.engine_version != descriptor.engine.version:
        raise ToolingError(INVALID_PROJECT, "Selected native SDK must match the project's engine version and native target")
    missing = set(descriptor.engine.components) - set(identity.components)
    if missing:
        raise ToolingError(INVALID_PROJECT, f"SDK lacks required components: {sorted(missing)}")


def _shader_inputs(root: Path, sdk: Path, required: set[str]) -> dict:
    paths = {}
    try:
        if "compiler" in required:
            compiler = "slangc.exe" if os.name == "nt" else "slangc"
            paths["compiler"] = executable(root / "out/shader-tools/slang/bin" / compiler)
        if "dxc" in required:
            for library in ("dxcompiler.dll", "dxil.dll"):
                file = root / "out/shader-tools/dxc" / library
                if not file.is_file():
                    raise ToolingError("MissingTools", f"Missing pinned DXC library: {file}")
                paths[library] = file
        if "validator" in required:
            paths["validator"] = spirv_validator(root)
        if "spirv_cross" in required:
            binary = root / "out/shader-tools/spirv-cross/bin/spirv-cross"
            verify_translator(binary, sdk / "lib/cmake/Ludus/shaders/spirv_cross_toolchain.json")
            paths["spirv_cross"] = binary
            paths["spirv_cross_manifest"] = Path(str(binary.resolve()) + ".build.json")
    except ToolingError as error:
        raise ToolingError("MissingTools", REPAIR_MESSAGE) from error
    # Do not shadow the native C++ compiler in the setup signature's tool table.
    return {("shader_compiler" if key == "compiler" else key): value for key, value in paths.items()}


def _prepare_shader_tools(root: Path, sdk: Path, required: set[str], *, runner, cancel_check) -> None:
    if not required:
        return
    try:
        _shader_inputs(root, sdk, required)
        return
    except ToolingError:
        pass
    cancel_check()
    # Projects sharing this trusted tooling root must not race a tool installation.
    with BuildTreeLock(root / "out/shader-tools"):
        for group, command in preparation_steps(root, required):
            try:
                _shader_inputs(root, sdk, group)
                continue
            except ToolingError:
                pass
            cancel_check()
            executable(Path(command[0]))
            runner(command, cwd=root, env=environment(root))
            cancel_check()
            if "validator" in group:
                # Shader setup cannot prepare it on a Mac, so name what does instead of asking for this repair again.
                spirv_validator(root)
            _shader_inputs(root, sdk, group)


def _validate_web_sdk(root: Path, sdk: Path, native_identity) -> Path:
    identity = load_prefix_manifest(sdk)
    if identity.engine_version != native_identity.engine_version or identity.target_triple != "wasm32-unknown-emscripten":
        raise ToolingError(INVALID_PROJECT, "Web SDK must match the engine release and wasm32-unknown-emscripten target")
    toolchain = root / "out/host-tools/emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"
    if not toolchain.is_file():
        raise ToolingError("MissingTools", "Web toolchain is missing; prepare Emscripten")
    return toolchain


def _identity_stamp(identity) -> str:
    """What a project's recorded setup depends on in an SDK, besides where it is: its ABI identity.

    The SDK's path is not hashed here; ``_inputs`` keeps it as the key of the stamps mapping, so moving the SDK
    still changes the signature. The recorded setup covers presets and cache variables, which name the SDK by path and by the target,
    compiler and deployment baseline in its manifest. The SDK's library contents are not part of it: a
    refreshed engine install (./init.sh rebuilds this editor's engine whenever the checkout moved) keeps its
    path and identity, and its library stamp is tracked per build folder (``resolve.write_stamp``), which
    reconfigures on the next build. Hashing the contents here made every ./init.sh report "SDK or tool
    inputs changed; run repair" for every project, and repair is a full configure, build and test.
    """
    return hashlib.sha256(json.dumps(identity.abi_key(), sort_keys=True).encode()).hexdigest()


def _inputs(root: Path, source: Path, sdk: Path, profile: str, web_sdk: Path | None, *, project: Path | None = None):
    native = load_prefix_manifest(sdk)
    is_visual_studio = is_visual_studio_profile(profile)
    configured = tools(root, needs_ninja=not is_visual_studio)
    cache = {"CMAKE_PREFIX_PATH": sdk.as_posix()}
    if not is_visual_studio:
        cache.update(CMAKE_MAKE_PROGRAM=configured["ninja"].as_posix(),
                     CMAKE_CXX_COMPILER=configured["compiler"].as_posix(),
                     CMAKE_EXPORT_COMPILE_COMMANDS="ON")
    # Package discovery remains in CMake; include prepared dependencies needed by
    # exported native libraries, without baking machine paths into tracked files.
    dependencies = root / "out/conan" / profile
    if profile.startswith("linux-") and dependencies.is_dir():
        cache["CMAKE_PREFIX_PATH"] += ";" + str(dependencies)
    if profile.startswith("macos-"):
        sysroot = root / "out/host-tools/macos-sdk"
        libcxx = root / "out/host-tools/libcxx-include"
        for directory in (sysroot, libcxx):
            if not directory.is_dir():
                raise ToolingError("MissingTools", f"Missing macOS toolchain input: {directory}; run ./init.sh")
        # Record real symlink destinations and policy headers, so retargeting a
        # managed SDK/header link invalidates an existing setup at the same path.
        configured.update(sysroot=sysroot, libcxx=libcxx)
        for key, file in (("sdk_settings", sysroot / "SDKSettings.json"),
                          ("libcxx_config", libcxx / "__config")):
            if not file.is_file():
                raise ToolingError("MissingTools", f"Incomplete macOS toolchain input: {file}; run ./init.sh")
            configured[key] = file
        baseline = re.fullmatch(r"macos-(\d+(?:\.\d+)*)", native.distro_baseline)
        if not baseline:
            raise ToolingError(INVALID_PROJECT, "macOS SDK must record its deployment baseline")
        architecture = native.target_triple.split("-", 1)[0]
        # CMake resolves an SDK symlink in its cache. Generate that same path;
        # configured above retains the managed link for retarget detection.
        cache.update(CMAKE_OSX_SYSROOT=str(sysroot.resolve()), CMAKE_OSX_ARCHITECTURES=architecture,
                     CMAKE_OSX_DEPLOYMENT_TARGET=baseline.group(1),
                     CMAKE_CXX_FLAGS=f'-stdlib=libc++ -nostdinc++ -isystem "{libcxx}"')
    required = project_shader_tools(project or source, source, profile, web_sdk is not None)
    shader_paths = _shader_inputs(root, sdk, required)
    configured.update(shader_paths)
    for name, key in (("shader_compiler", "LUDUS_SLANG_COMPILER"), ("validator", "LUDUS_SPIRV_VALIDATOR"),
                      ("spirv_cross", "LUDUS_SPIRV_CROSS")):
        if name in shader_paths:
            cache[key] = shader_paths[name].as_posix()
    if "dxil.dll" in shader_paths:
        cache["LUDUS_DXC_DIRECTORY"] = shader_paths["dxil.dll"].parent.as_posix()
    fields = {"cacheVariables": cache}
    if native.target_triple == WINDOWS_TARGET:
        configuration = WINDOWS_CONFIGURATIONS[native.flavor]
        if is_visual_studio:
            fields = visual_studio_configure_fields(configuration)
            fields["cacheVariables"].update(cache)
            cache = fields["cacheVariables"]
        else:
            fields["generator"] = "Ninja"
            cache["CMAKE_BUILD_TYPE"] = configuration
        cache.update(BUILD_TESTING="ON", LUDUS_PROJECT_SDK_FLAVOR=native.flavor,
                     Ludus_DIR=(sdk / "lib/cmake/Ludus").as_posix())
    records = {profile: fields}
    stamps = {str(sdk): _identity_stamp(native)}
    if web_sdk:
        toolchain = _validate_web_sdk(root, web_sdk, native)
        cross = shader_paths["spirv_cross"]
        webcache = {k: v for k, v in cache.items()
                    if k not in ("CMAKE_CXX_COMPILER", "CMAKE_CXX_FLAGS") and not k.startswith("CMAKE_OSX_")}
        if "compiler" in required:
            webcache["LUDUS_SPIRV_VALIDATOR"] = str(spirv_validator(root))
        webcache.update(CMAKE_PREFIX_PATH=str(web_sdk), CMAKE_FIND_ROOT_PATH=str(web_sdk), LUDUS_SPIRV_CROSS=str(cross))
        for webprofile, buildtype in (("web-emscripten-development", "RelWithDebInfo"), ("web-emscripten-release", "Release")):
            records[webprofile] = {"toolchainFile": str(toolchain),
                                   "cacheVariables": dict(webcache, CMAKE_BUILD_TYPE=buildtype)}
        stamps[str(web_sdk)] = _identity_stamp(load_prefix_manifest(web_sdk))
    return configured, records, stamps


def spirv_validator(root: Path) -> Path:
    """The pinned Linux validator, or the one in this checkout's Android NDK.

    Shader setup prepares no validator on a Mac. Only an Android demo needs SPIR-V there, and its player's build already
    needs the NDK, which ships spirv-val.
    """
    candidates = sorted((root / "out/shader-tools/spirv-tools").glob("**/spirv-val"))
    if not candidates:
        candidates = sorted((root / "out/host-tools/android-sdk/ndk").glob("*/shader-tools/*/spirv-val"))
    if not candidates and sys.platform == "darwin":
        raise ToolingError("MissingTools", "Missing spirv-val, which the spirv profile needs. "
                           "Run ./init.sh --cli --android-only, which installs it with the Android NDK.")
    if not candidates:
        raise ToolingError("MissingTools", "Missing pinned spirv-val; prepare shader tools")
    return executable(candidates[0])


def verify_tool_versions(configured, root: Path, runner, env, identity=None):
    versions = read_object(root / "config/tool_versions.json")
    pins = versions.get("managed", {})
    clang = versions.get("minimum", {}).get("clang", "")
    expected = {"cmake": pins.get("cmake", "3.29.6"), "ninja": pins.get("ninja", "1.11.1.3").rsplit(".", 1)[0],
                "compiler": clang.split(".", 1)[0] if clang else str(PINNED_LLVM_MAJOR)}
    is_msvc = identity is not None and identity.target_triple == WINDOWS_TARGET
    if is_msvc:
        expected["cmake"] = versions["windows_msvc_probe"]["cmake"]
        if (not detect_msvc_version(str(configured["compiler"]), env).startswith("19.44.")
                or env.get("WINDOWSSDKVERSION", "").rstrip("\\/") != "10.0.26100.0"):
            raise ToolingError("MissingTools", "Open the x64 VS 2022 developer shell with MSVC 14.44 and Windows SDK 10.0.26100.0")
    for key, pattern in (("cmake", r"cmake version (\d+\.\d+\.\d+)"),
                         ("ninja", r"(\d+\.\d+\.\d+)"),
                         ("compiler", r"clang version (\d+)")):
        if key not in configured or (key == "compiler" and is_msvc):
            continue
        output = runner([str(configured[key]), "--version"], cwd=root, env=env)
        match = re.search(pattern, output)
        wanted = expected[key]
        if not match or match.group(1) != wanted:
            raise ToolingError("MissingTools", f"{key} must use pinned version {wanted}; prepare the tooling checkout")
        if key == "compiler" and identity is not None:
            version = re.search(r"clang version (\d+\.\d+\.\d+)", output)
            if identity.compiler_id != "Clang" or not version or version.group(1) != identity.compiler_version:
                raise ToolingError("SdkIncompatible", f"SDK compiler: expected {identity.compiler_id} {identity.compiler_version}; got {output.strip()}")


def cache_value(path: Path, key: str):
    for line in path.read_text().splitlines():
        if line.startswith(key + ":") and "=" in line:
            return line.split("=", 1)[1]
    return None


def _signature(configured, records, stamps):
    payload = {"tools": {k: (str(v), str(v.resolve()), v.stat().st_size, v.stat().st_mtime_ns) for k, v in configured.items()}, "presets": records, "sdks": stamps}
    return hashlib.sha256(json.dumps(payload, sort_keys=True).encode()).hexdigest()


def _list(source: Path, configured, profiles, runner, env):
    for kind in ("configure", "build", "test"):
        output = runner([str(configured["cmake"]), f"--list-presets={kind}"], cwd=source, env=env)
        visible = set(re.findall(r'^  "([^"\n]+)"', output, re.MULTILINE))
        required = {preset_for(source, p) for p in profiles if kind != "test" or not p.startswith("web-")}
        if not required <= visible:
            raise ToolingError(BOOTSTRAP_STALE, f"Missing selectable {kind} presets: {sorted(required - visible)}; run repair")


def setup_for_profile(settings: dict, profile: str) -> dict:
    if settings.get("signature") and settings.get("profile", profile) == profile:
        return settings
    return settings.get("profiles", {}).get(profile, {})


def stale_revision_warning(tooling_root: Path, sdk_revision: str | None, sdk: Path,
                           store: SdkStore | None = None) -> str:
    """Warn when the selected SDK was installed from a different engine revision than this checkout."""
    from .engine_pin import are_revisions_equal, checkout_revision, is_editor_owned, is_known_revision
    if not is_known_revision(sdk_revision):
        return ""
    head = checkout_revision(tooling_root)
    if not head or are_revisions_equal(head, sdk_revision):
        return ""
    if is_editor_owned(sdk, tooling_root, store):
        action = ("Use this editor's engine (Project > Repair Project Setup) to build this checkout's engine, "
                  "publish it to the shared SDK store and select it; Automatic repair also refreshes it.")
    else:
        action = ("It was selected explicitly, so repair keeps it. Choose Use this editor's engine "
                  "(Project > Repair Project Setup) to build, install and select this checkout's engine.")
    return (f"Warning: the selected engine install ({sdk}) was built from {sdk_revision[:7]}, but this checkout is at "
            f"{head[:7]}. The Editor itself runs from this checkout; games build against the older install. "
            f"{action}\n")


def checkout_install_warning(sdk: Path, project: Path) -> str:
    """Warn when the selected engine is a build output inside a Ludus checkout.

    Such an install disappears with the checkout or a cleanup of its ``out``
    folder, and changes under the project when that checkout reinstalls its
    engine. Engine developers select one on purpose, so this is a warning; the
    fix copies the same engine into the shared SDK store.
    """
    from .engine_pin import checkout_of_install
    checkout = checkout_of_install(sdk)
    if checkout is None:
        return ""
    return (f"Warning: the selected engine install ({sdk}) is a build output of the Ludus checkout {checkout}. "
            "Deleting that checkout or cleaning its out folder removes this project's engine, and reinstalling "
            "its engine changes it. To keep this engine, copy it into the shared SDK store and select the copy: "
            f"ludus project engine \"{project}\" --to-store. To switch to this editor's engine instead, choose "
            "Use this editor's engine (Project > Repair Project Setup).\n")


def check_project(path: Path, *, tooling_root: Path, profile: str | None = None,
                  runner=run_command, cancel_check=lambda: None, store: SdkStore | None = None):
    """Read metadata and ask CMake to list presets; never configure or write.

    ``store`` is the SDK store of the calling operation (default: the shared store).
    """
    store = store or SdkStore()
    paths, descriptor, source = supported_project(path, profile)
    settings = setup_for_profile(read_object(paths.project_dir / ".ludus/setup.json"), descriptor.preset)
    return _check_setup(path, paths, descriptor, source, settings, tooling_root, runner, cancel_check, store)


def _check_setup(path, paths, descriptor, source, settings, tooling_root, runner, cancel_check, store):
    """Validate the saved setup or a candidate before publishing its verification signature."""
    if not settings.get("signature"):
        raise ToolingError(MISSING_TOOLS, "Project setup is missing; use Project > Repair Project Setup")
    resolved = resolve_project(path, store=store, profile=descriptor.preset, enforce_host_toolchain=False)
    sdk = resolved.resolution.prefix.resolve()
    validate_native_identity(resolved.resolution.identity, descriptor)
    web = Path(settings["web_sdk"]) if settings.get("web_sdk") else None
    configured, records, stamps = _inputs(tooling_root, source, sdk, descriptor.preset, web, project=paths.project_dir)
    if settings.get("signature") != _signature(configured, records, stamps):
        raise ToolingError(BOOTSTRAP_STALE, "SDK or tool inputs changed; run repair to refresh presets and caches")
    local = read_object(source / "CMakeUserPresets.json")
    for profile, fields in records.items():
        item = next((p for p in local.get("configurePresets", []) if p.get("name") == preset_for(source, profile)), None)
        if not item or item.get("hidden", False) or item.get("cmakeExecutable") != str(configured["cmake"]) or any(item.get(k) != v for k, v in fields.items()):
            raise ToolingError(BOOTSTRAP_STALE, f"Stale local preset for {profile}; run repair")
        cache_path = source / "out/build" / profile / "CMakeCache.txt"
        if cache_path.is_file():
            keys = ["CMAKE_PREFIX_PATH", "CMAKE_MAKE_PROGRAM", "CMAKE_CXX_COMPILER",
                    "CMAKE_CXX_FLAGS", "CMAKE_OSX_SYSROOT", "CMAKE_OSX_ARCHITECTURES",
                    "CMAKE_OSX_DEPLOYMENT_TARGET"]
            if profile.startswith("windows-msvc-"):
                keys.extend(("CMAKE_BUILD_TYPE", "CMAKE_CONFIGURATION_TYPES", "Ludus_DIR"))
                if cache_value(cache_path, "CMAKE_GENERATOR") != fields["generator"]:
                    raise ToolingError(BOOTSTRAP_STALE, f"Stale CMake generator for {profile}; run repair")
            for key in keys:
                expected = fields["cacheVariables"].get(key)
                cached = cache_value(cache_path, key)
                if expected and cached != expected and not (
                    os.name == "nt" and key not in ("CMAKE_BUILD_TYPE", "CMAKE_CONFIGURATION_TYPES")
                    and cached is not None and Path(cached) == Path(expected)
                ):
                    raise ToolingError(BOOTSTRAP_STALE, f"Stale CMake cache for {profile}: {key}; run repair")
    ide = read_object(source / ".vscode/settings.json")
    if ide.get("cmake.useCMakePresets") != "always" or ide.get("cmake.cmakePath", str(configured["cmake"])) != str(configured["cmake"]):
        raise ToolingError(BOOTSTRAP_STALE, "IDE CMake path or preset mode is stale; run repair")
    cancel_check()
    env = environment(tooling_root)
    verify_tool_versions(configured, tooling_root, runner, env, resolved.resolution.identity)
    _list(source, configured, records, runner, env)
    identity = resolved.resolution.identity
    # A release resolved through the committed lock is kept by digest and needs no record.
    unrecorded = store.unrecorded_warning(sdk, paths.project_dir) if resolved.resolution.is_override else ""
    warning = (stale_revision_warning(tooling_root, identity.source_revision, sdk, store) +
               checkout_install_warning(sdk, paths.project_dir) + unrecorded).rstrip()
    warning = "\n" + warning if warning else ""
    return ("Setup checked: selectable presets, SDKs, rendering tools and IDE settings\n"
            f"Selected engine: Ludus {identity.engine_version} · {identity.flavor} · {identity.target_triple}\n"
            f"Engine revision: {identity.source_revision or 'unknown'}\n"
            f"Selection: {resolved.resolution.source}"
            f"{' (local override)' if resolved.resolution.is_override else ''}\n"
            f"Installation: {sdk}"
            f"{warning}")


def _resolve_automatic_selection(path: Path, *, tooling_root: Path, profile: str,
                                 store: SdkStore) -> tuple[Resolution | None, str]:
    """Decide what automatic repair selects, without writing or building.

    Returns the engine to keep, or ``None`` when this checkout's engine is to be
    selected, with the reason if it replaces a selection. Raises when the
    selection requires an explicit replacement.
    """
    from .creation_engine import lacks_world_player
    from .engine_pin import diagnose_engine_pin, should_refresh_automatically
    pin = diagnose_engine_pin(path, tooling_root=tooling_root, profile=profile, store=store)
    if should_refresh_automatically(pin):
        return None, pin.message
    try:
        resolution = resolve_project(path, store=store, profile=profile, enforce_host_toolchain=False).resolution
        if pin is not None and pin.is_editor_owned and lacks_world_player(resolution.identity, profile):
            return None, f"the engine {pin.installation} has no player for World packages"
        return resolution, ""
    except ToolingError as exc:
        if exc.code == UNRESOLVED_LOCK:
            return None, ""
        if pin is None or exc.code == SDK_NOT_FOUND:
            raise  # Not a local selection, or the message already names the replacement.
        raise ToolingError(exc.code, f"{exc.message}. The engine {pin.installation} was selected explicitly, so automatic "
                                     "repair keeps it. Select another install with Project > Repair Project Setup or "
                                     "'ludus project repair <project> --tools <Ludus checkout> --sdk <install>'.") from exc


def select_repair_sdk(path: Path, *, tooling_root: Path, prepare=None, store: SdkStore | None = None,
                      profile: str | None = None, report=print) -> Path | None:
    """Return the local SDK to select, or None to keep resolving the release lock.

    ``profile`` is the native profile being repaired (default: the project's).
    Explicit local overrides and release locks retain their existing precedence
    when they point outside this tooling checkout: a corrupt or incompatible
    external selection requires an explicit replacement, and an older external
    install is kept (Check Setup reports it). Engines the tooling manages, and a
    selected folder that no longer exists, are replaced with this checkout's
    engine (``engine_pin.should_refresh_automatically``).
    Called only by explicit repair, never by read-only project loading.
    """
    from .creation_engine import select_creation_sdk
    store = store or SdkStore()
    _, descriptor, _ = supported_project(path, profile)
    selected, reason = _resolve_automatic_selection(path, tooling_root=tooling_root, profile=descriptor.preset, store=store)
    if selected is not None:
        return selected.prefix if selected.is_override else None
    options = dict(profile=descriptor.preset, prepare=prepare, store=store, required_version=descriptor.engine.version)
    if reason:
        report(f"Refreshing this editor's engine: {reason}")
        return select_creation_sdk(tooling_root, environ={}, **options)
    return select_creation_sdk(tooling_root, **options)


def select_release_sdk(path: Path, *, profile: str, needs_world_player: bool, tooling_root: Path,
                       store: SdkStore, prepare=None) -> Path | None:
    """Return the Release engine to select before packaging, or None to keep the project's selection.

    A project from New Project selects a Development engine only. When this
    checkout's engine is already installed for ``profile`` it is returned.
    Otherwise ``prepare`` builds it or, without ``prepare``, this raises
    ``ReleaseEngineMissing`` so the caller can ask first. As in
    ``select_repair_sdk``, an engine that was selected explicitly is kept. An
    older engine that still packages is kept too, so packaging again never
    starts a build because the checkout moved.
    """
    from .creation_engine import checkout_engine_version, has_current_engine, lacks_world_player, select_creation_sdk
    try:
        identity = resolve_project(path, store=store, profile=profile, enforce_host_toolchain=False).resolution.identity
        if not needs_world_player or not lacks_world_player(identity, profile):
            return None
    except ToolingError as error:
        if error.code not in (UNRESOLVED_LOCK, SDK_NOT_FOUND):
            raise
    selected, _ = _resolve_automatic_selection(path, tooling_root=tooling_root, profile=profile, store=store)
    if selected is not None:
        return None  # Packaging names what this explicitly selected engine lacks.
    version = supported_project(path, profile)[1].engine.version
    if (prepare is None and checkout_engine_version(tooling_root) == version
            and not has_current_engine(tooling_root, profile, store)):
        raise ToolingError(RELEASE_ENGINE_MISSING,
                           f"Packaging needs a Release engine, and none is ready for Ludus {version}")
    return select_creation_sdk(tooling_root, environ={}, prepare=prepare, profile=profile, store=store,
                               required_version=version)


def record_engine_selection(path: Path, prefix: Path, *, profile: str, store: SdkStore) -> None:
    """Make the project select the engine at ``prefix`` for ``profile``; its other selections are unchanged."""
    resolved = resolve_project(path, store=store, cli_sdk_prefix=prefix, profile=profile, enforce_host_toolchain=False)
    settings_path = resolved.paths.local_settings_path
    settings = parse_local_settings_file(settings_path)
    settings.set_override(target=resolved.target, flavor=resolved.resolution.identity.flavor, prefix=str(prefix))
    with store.select_engine(prefix, resolved.paths.project_dir):
        write_object(settings_path, settings.to_json())


def describe_automatic_repair(path: Path, failure: ToolingError, *, tooling_root: Path, profile: str | None = None,
                              store: SdkStore | None = None, runner=run_command) -> str:
    """Name the ``ludus project repair`` command that fixes a failed check, or return "" when none does.

    The command can be run as printed: it carries this operation's project,
    tooling checkout, ``--profile`` and ``--store``. It is omitted when automatic
    repair would refuse or fail for a reason that is already known, such as an
    incompatible engine that was selected explicitly. Read-only.
    """
    from .creation_engine import checkout_engine_version, has_current_engine
    store = store or SdkStore()
    tooling_root = Path(tooling_root).resolve()
    try:
        paths, descriptor, _ = supported_project(path, profile)
        selected, _ = _resolve_automatic_selection(path, tooling_root=tooling_root, profile=descriptor.preset, store=store)
        if selected is not None:
            if failure.code not in (BOOTSTRAP_STALE, MISSING_TOOLS, MANIFEST_INVALID):
                return ""  # Repair keeps this engine and would report the same failure.
            configured = tools(tooling_root, needs_ninja=not is_visual_studio_profile(descriptor.preset))
            with redirect_stdout(io.StringIO()):  # Only the outcome matters; the runner echoes tool output.
                verify_tool_versions(configured, tooling_root, runner, environment(tooling_root),
                                     selected.identity)
        elif checkout_engine_version(tooling_root) != descriptor.engine.version:
            return ""
        elif descriptor.preset.startswith("windows-msvc-") and not has_current_engine(tooling_root, descriptor.preset, store):
            return ""  # Windows engines are installed separately and selected with --sdk.
        settings = setup_for_profile(read_object(paths.project_dir / ".ludus/setup.json"), descriptor.preset)
    except (ToolingError, OSError):
        return ""
    argv = ["ludus", "--store", store.root.resolve(),
            "project", "repair", Path(path).resolve(), "--tools", tooling_root,
            *(["--profile", profile] if profile else [])]
    web_sdk = settings.get("web_sdk")
    if web_sdk and not Path(web_sdk).is_dir():
        return (f"The saved browser SDK {web_sdk} no longer exists. Add --web-sdk <install> to select another one, "
                f"or repair the desktop setup only: {_format_command_line([*argv, '--no-web'])}")
    if selected is not None and failure.code == MANIFEST_INVALID:
        return ""  # An existing but invalid browser SDK needs an explicit replacement.
    return f"Repair it with: {_format_command_line(argv)}"


def prepare_local_presets(source, configured, records, build_type, *, keep_web, standalone=False):
    """Merge only tool-owned profiles, preserving custom settings for both native and mobile consumers."""
    local = read_object(source / "CMakeUserPresets.json")
    ide = read_object(source / ".vscode/settings.json")
    # CMake validates included roots/inheritance/conditions with real list calls.
    roots = preset_names(source / "CMakePresets.json")
    for key in ("configurePresets", "buildPresets", "testPresets"):
        items = local.get(key, [])
        if not isinstance(items, list) or any(not isinstance(p, dict) for p in items):
            raise ToolingError(INVALID_PROJECT, f"Invalid {key}; fix JSON before repair")
        local[key] = [p for p in items
                      if p.get("vendor", {}).get(OWNER) not in records
                      and (keep_web
                           or not str(p.get("vendor", {}).get(OWNER, "")).startswith("web-"))]
        if any(p.get("name") == "ludus-local-" + profile for p in local[key] for profile in records):
            raise ToolingError(INVALID_PROJECT, "Custom preset occupies a managed name; rename it before repair")
    local["version"] = max(local.get("version", 6), 6)
    for profile, fields in records.items():
        if "ludus-local-" + profile in roots:
            raise ToolingError(INVALID_PROJECT, "Custom root preset occupies a managed name")
        inherited = profile + "-base" if profile + "-base" in roots else profile
        if inherited in roots:
            fields = dict(fields, inherits=inherited)
        elif not standalone and not profile.startswith("windows-msvc-"):
            configuration = fields.get("cacheVariables", {}).get("CMAKE_BUILD_TYPE", build_type)
            raise ToolingError(INVALID_PROJECT, f"Missing supported base preset: {profile}. "
                               f"Add a configurePresets entry named '{profile}' or '{profile}-base' "
                               f"to {source / 'CMakePresets.json'} with generator Ninja and "
                               f"cacheVariables.CMAKE_BUILD_TYPE set to {configuration}. Run Repair Project Setup again.")
        name = "ludus-local-" + profile
        marker = {OWNER: profile}
        local["configurePresets"].append(dict(fields, name=name, hidden=False,
            binaryDir="${sourceDir}/out/build/" + profile, cmakeExecutable=str(configured["cmake"]), vendor=marker))
        build = dict(name=name, configurePreset=name, vendor=marker)
        if is_visual_studio_profile(profile):
            build["configuration"] = build_type
        local["buildPresets"].append(build)
        if not profile.startswith("web-"):
            local["testPresets"].append(dict(build, output={"outputOnFailure": True},
                                            execution={"noTestsAction": "error"}))
    return local, ide


def repair_project(path: Path, *, tooling_root: Path, sdk: Path | None = None,
                   web_sdk: Path | None = None, disable_web: bool = False, profile: str | None = None,
                   runner=run_command, cancel_check=lambda: None, store: SdkStore | None = None):
    """Select ``sdk`` (default: the current selection), refresh owned local setup and verify the project.

    ``store`` is the SDK store of the calling operation (default: the shared
    store). It resolves the engine and records that the project selects it.
    """
    paths, descriptor, source = supported_project(path, profile)
    if disable_web and web_sdk is not None:
        raise ToolingError(INVALID_PROJECT, "Choose browser setup or desktop-only repair, not both")
    if web_sdk is not None and descriptor.preset.startswith("windows-msvc-"):
        raise ToolingError(INVALID_PROJECT, "Windows MSVC repair requires desktop-only setup")
    # The four Windows profiles share the local presets and verification metadata.
    lock = BuildTreeLock(source / "out/setup") if descriptor.preset.startswith("windows-msvc-") else nullcontext()
    with lock:
        return _repair_project(path, paths, descriptor, source, tooling_root, sdk, web_sdk,
                               disable_web, runner, cancel_check, store or SdkStore())


def _repair_project(path, paths, descriptor, source, tooling_root, sdk, web_sdk,
                    disable_web, runner, cancel_check, store):
    resolved = resolve_project(path, store=store, cli_sdk_prefix=sdk.resolve() if sdk is not None else None,
                               profile=descriptor.preset, enforce_host_toolchain=False)
    sdk = resolved.resolution.prefix.resolve()
    identity = resolved.resolution.identity
    validate_native_identity(identity, descriptor)
    all_settings = read_object(paths.project_dir / ".ludus/setup.json")
    previous = setup_for_profile(all_settings, descriptor.preset)
    if not disable_web and web_sdk is None and previous.get("web_sdk"):
        web_sdk = Path(previous["web_sdk"])
        if not web_sdk.is_dir():
            raise ToolingError(SDK_NOT_FOUND, f"The saved browser SDK {web_sdk} no longer exists. Select another one "
                                              "(--web-sdk <install>), or repair the desktop setup only (--no-web); "
                                              "Project > Repair Project Setup offers both")
    if web_sdk:
        web_sdk = web_sdk.resolve()
        _validate_web_sdk(tooling_root, web_sdk, identity)
    required = project_shader_tools(paths.project_dir, source, descriptor.preset, web_sdk is not None)
    _prepare_shader_tools(tooling_root, sdk, required, runner=runner, cancel_check=cancel_check)
    configured, records, stamps = _inputs(tooling_root, source, sdk, descriptor.preset, web_sdk,
                                         project=paths.project_dir)
    # The library contents a verified repair builds against; they must not move while it runs.
    library_stamps = {prefix: compute_stamp(Path(prefix)) for prefix in stamps}
    local, ide = prepare_local_presets(source, configured, records, resolved.build_type,
                                       keep_web=not disable_web or identity.target_triple == WINDOWS_TARGET)
    if resolved.resolution.is_override:
        local_settings = parse_local_settings_file(paths.local_settings_path)
        local_settings.set_override(target=resolved.target, flavor=identity.flavor, prefix=str(sdk))
    env = environment(tooling_root)
    env["LUDUS_SDK_PREFIX"] = sdk.as_posix()
    cancel_check()
    verify_tool_versions(configured, tooling_root, runner, env, resolved.resolution.identity)
    profiles = dict(all_settings.get("profiles", {}))
    old_profile = all_settings.get("profile", descriptor.preset)
    if all_settings.get("signature"):
        profiles[old_profile] = {key: all_settings.get(key, "") for key in ("signature", "web_sdk")}
    profiles.pop(descriptor.preset, None)
    if previous.get("web_sdk"):
        # Keep the last saved browser choice for retries, without claiming verification.
        profiles[descriptor.preset] = {"web_sdk": previous["web_sdk"]}
    setup_path = paths.project_dir / ".ludus/setup.json"
    # Own the selected native tree for the complete configure/build/test sequence.
    with BuildTreeLock(resolved.paths.build_dir):
        # A failed repair must not leave a previous verification stamp valid.
        if profiles:
            write_object(setup_path, {"profiles": profiles})
        else:
            setup_path.unlink(missing_ok=True)
        write_object(source / "CMakeUserPresets.json", local)
        ide["cmake.useCMakePresets"] = "always"
        # C/C++ navigation and diagnostics follow the selected preset's code model,
        # for both Ninja and Visual Studio trees. A user's own choice is kept.
        ide.setdefault("C_Cpp.default.configurationProvider", "ms-vscode.cmake-tools")
        # Machine CMake paths belong to ignored presets, not tracked IDE files.
        ide.pop("cmake.cmakePath", None)
        write_object(source / ".vscode/settings.json", ide)
        # A locked release must keep following the committed digest on subsequent operations.
        if resolved.resolution.is_override:
            with store.select_engine(sdk, paths.project_dir):
                write_object(paths.local_settings_path, local_settings.to_json())
        ignore = source / ".gitignore"
        # Preserve custom rules and line endings byte for byte, even on repeated repair.
        contents = ignore.read_bytes() if ignore.exists() else b""
        lines = contents.splitlines()
        missing = [entry for entry in IGNORE_RULES if entry not in lines]
        if missing:
            newline = b"\r\n" if b"\r\n" in contents else b"\n"
            with ignore.open("ab") as stream:
                stream.write(b"".join(newline + entry + newline for entry in missing))
        _list(source, configured, records, runner, env)
        for profile in records:
            cancel_check()
            name = preset_for(source, profile)
            def verify():
                from cmake_targets import query_codemodel
                tree = source / "out/build" / profile
                for client in ("ludus-cli", "ludus-editor"):
                    query_codemodel(tree, client)
                runner([str(configured["cmake"]), "--fresh", "--preset", name], cwd=source, env=env)
                runner([str(configured["cmake"]), "--build", "--preset", name], cwd=source, env=env)
                if not profile.startswith("web-"):
                    runner([str(configured["ctest"]), "--preset", name], cwd=source, env=env)
            if profile == descriptor.preset:
                verify()
            else:
                with BuildTreeLock(source / "out/build" / profile):
                    verify()
        cancel_check()
        if any(compute_stamp(Path(prefix)) != stamp for prefix, stamp in library_stamps.items()):
            raise ToolingError("StampChanged", "SDK changed during repair; retry with stable inputs")
        # A verified repair replaces the old mutable-SDK stamp, allowing the
        # ordinary Editor/CLI configure path to use the updated SDK afterward.
        state = {"signature": _signature(configured, records, stamps), "web_sdk": str(web_sdk) if web_sdk else ""}
        message = _check_setup(path, paths, descriptor, source, state, tooling_root, runner, cancel_check, store)
        cancel_check()
        write_stamp(resolved.paths.build_dir, resolved.resolution)
        profiles[descriptor.preset] = state
        write_object(setup_path, dict(state, profile=descriptor.preset, profiles=profiles))
    return message

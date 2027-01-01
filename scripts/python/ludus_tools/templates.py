"""Versioned bundled project templates and atomic no-replace generation.

A template is a set of files generated into a new project directory using only
public SDK APIs. Generation is *atomic* and *no-replace*: files are staged in a
sibling directory on the same filesystem, validated, and published to an
**absent** destination only. A destination that appears between validation and
publication is never overwritten (P08). Cancellation before publication leaves
no destination.

Templates are addressed by ``(id, version)`` which is recorded in the project
descriptor's ``template`` object so later template versions never silently
overwrite user-owned game code (design "Project creation and Editor workflow").

``first-person`` (version 1) is the minimal project plus a playable first-person
room and its saved Play start (see ``first_person_template``).

``minimal`` (version 7) is a single native application target that queries the public engine version
using public headers only — no new engine subsystem, no scene/ECS/hot reload.
Version 7 adds IDE launch, debugging and install rules: Visual Studio starts the
target from the project directory, the tracked VS Code launch configuration
debugs the CMake Tools launch target, and ``cmake --install`` copies the
executable with any SDK runtime it needs (the Direct3D 12 Agility runtime).
Placeholders are substituted by exact key, never by executing template content,
so a file name or value can never trigger an arbitrary command.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Optional

from . import first_person_template
from .descriptor import TARGET_NAME_RE
from .errors import DESTINATION_EXISTS, GENERATION_FAILED, INVALID_PROJECT, ToolingError
from .native import WINDOWS_CONFIGURATIONS, WINDOWS_VISUAL_STUDIO_PREFIX, visual_studio_configure_fields
from .toolchain import pinned_llvm_tool

TEMPLATE_SCHEMA_VERSION = 1

# A placeholder is {{ KEY }} with a bounded uppercase key. Substitution is a
# plain string replacement of known keys; unknown placeholders are an error so a
# template cannot silently leave an unresolved token.
_PLACEHOLDER_RE = re.compile(r"\{\{\s*([A-Z0-9_]+)\s*\}\}")


@dataclass
class TemplateFile:
    relpath: str
    content: str
    executable: bool = False


@dataclass
class Template:
    id: str
    version: int
    files: list[TemplateFile]


@dataclass
class ProjectInputs:
    name: str
    target: str
    engine_version: str
    components: list[str]
    preset: str = "linux-clang-development"


def _substitute(text: str, values: dict[str, str]) -> str:
    def repl(match: re.Match[str]) -> str:
        key = match.group(1)
        if key not in values:
            raise ToolingError(GENERATION_FAILED, f"template references unknown placeholder {{{{{key}}}}}")
        return values[key]

    return _PLACEHOLDER_RE.sub(repl, text)


def _validate_identifier(name: str) -> None:
    if not TARGET_NAME_RE.fullmatch(name):
        raise ToolingError(INVALID_PROJECT, f"invalid target identifier: {name!r}")


# --- The minimal native template ---------------------------------------------


def _minimal_template() -> Template:
    files = [
        TemplateFile(
            "ludus.project.json",
            # Rendered via the descriptor serializer in create.py; this literal
            # is a fallback marker only (create.py writes the canonical file).
            "",
        ),
        TemplateFile(
            "CMakeLists.txt",
            """cmake_minimum_required(VERSION 3.29)

project({{ TARGET }} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include(CTest)

# Resolve the shared Ludus SDK. The CLI/Editor supply LUDUS_SDK_PREFIX via the
# generated preset; no engine source is compiled by this project (P01/P12).
find_package(Ludus CONFIG REQUIRED)
if(DEFINED LUDUS_PROJECT_SDK_FLAVOR AND NOT Ludus_BUILD_FLAVOR STREQUAL LUDUS_PROJECT_SDK_FLAVOR)
    message(FATAL_ERROR "Select the ${LUDUS_PROJECT_SDK_FLAVOR} Ludus SDK for this preset")
endif()
if(MSVC)
    set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "-std:c++23preview")
    string(REGEX REPLACE "(^| )[/-]EHsc( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

add_executable({{ TARGET }} src/main.cpp)
target_link_libraries({{ TARGET }} PRIVATE {{ LINK_TARGETS }})

# Apply the supported application compile/link policy (C++23, no exceptions)
# without importing engine build warnings or private targets.
if(NOT COMMAND ludus_apply_app_policy)
    message(FATAL_ERROR "The selected SDK lacks the supported Ludus application policy helper")
endif()
ludus_apply_app_policy({{ TARGET }})

# Visual Studio starts and debugs this target (F5) in the project directory.
# VS Code's tracked launch.json debugs the CMake Tools launch target there too.
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT {{ TARGET }})
set_target_properties({{ TARGET }} PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

# Install the game and any SDK runtime it loads beside the executable.
include(GNUInstallDirs)
install(TARGETS {{ TARGET }} RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" BUNDLE DESTINATION .)
if(COMMAND ludus_install_d3d12_agility_runtime)
    ludus_install_d3d12_agility_runtime({{ TARGET }} "${CMAKE_INSTALL_BINDIR}")
endif()

if(BUILD_TESTING)
    add_test(NAME version_query COMMAND $<TARGET_FILE:{{ TARGET }}>)
    set_tests_properties(version_query PROPERTIES TIMEOUT 20)
endif()
""",
        ),
        TemplateFile(
            "CMakePresets.json",
            """{
  "version": 3,
  "cmakeMinimumRequired": {
    "major": 3,
    "minor": 29,
    "patch": 0
  },
  "configurePresets": [
    {
      "name": "linux-clang-debug",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/out/build/linux-clang-debug",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "Debug",
        "CMAKE_PREFIX_PATH": "$env{LUDUS_SDK_PREFIX}",
        "CMAKE_CXX_COMPILER": "{{ LINUX_CXX_COMPILER }}",
        "BUILD_TESTING": "ON"
      }
    },
    {
      "name": "linux-clang-development",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/out/build/linux-clang-development",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "RelWithDebInfo",
        "CMAKE_PREFIX_PATH": "$env{LUDUS_SDK_PREFIX}",
        "CMAKE_CXX_COMPILER": "{{ LINUX_CXX_COMPILER }}",
        "BUILD_TESTING": "ON"
      }
    },
    {
      "name": "linux-clang-release",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/out/build/linux-clang-release",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_PREFIX_PATH": "$env{LUDUS_SDK_PREFIX}",
        "CMAKE_CXX_COMPILER": "{{ LINUX_CXX_COMPILER }}",
        "BUILD_TESTING": "ON"
      }
    },
    {
      "name": "macos-clang-debug",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/out/build/macos-clang-debug",
      "condition": {
        "type": "equals",
        "lhs": "${hostSystemName}",
        "rhs": "Darwin"
      },
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "Debug",
        "CMAKE_PREFIX_PATH": "$env{LUDUS_SDK_PREFIX}",
        "CMAKE_CXX_COMPILER": "clang++",
        "BUILD_TESTING": "ON"
      }
    },
    {
      "name": "macos-clang-development",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/out/build/macos-clang-development",
      "condition": {
        "type": "equals",
        "lhs": "${hostSystemName}",
        "rhs": "Darwin"
      },
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "RelWithDebInfo",
        "CMAKE_PREFIX_PATH": "$env{LUDUS_SDK_PREFIX}",
        "CMAKE_CXX_COMPILER": "clang++",
        "BUILD_TESTING": "ON"
      }
    },
    {
      "name": "macos-clang-release",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/out/build/macos-clang-release",
      "condition": {
        "type": "equals",
        "lhs": "${hostSystemName}",
        "rhs": "Darwin"
      },
      "cacheVariables": {
        "CMAKE_OSX_DEPLOYMENT_TARGET": "14.0",
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_PREFIX_PATH": "$env{LUDUS_SDK_PREFIX}",
        "CMAKE_CXX_COMPILER": "clang++",
        "BUILD_TESTING": "ON"
      }
    }
  ],
  "buildPresets": [
    {
      "name": "linux-clang-debug",
      "configurePreset": "linux-clang-debug"
    },
    {
      "name": "linux-clang-development",
      "configurePreset": "linux-clang-development"
    },
    {
      "name": "linux-clang-release",
      "configurePreset": "linux-clang-release"
    },
    {
      "name": "macos-clang-debug",
      "configurePreset": "macos-clang-debug"
    },
    {
      "name": "macos-clang-development",
      "configurePreset": "macos-clang-development"
    },
    {
      "name": "macos-clang-release",
      "configurePreset": "macos-clang-release"
    }
  ],
  "testPresets": [
    {
      "name": "linux-clang-debug",
      "configurePreset": "linux-clang-debug",
      "output": {
        "outputOnFailure": true
      }
    },
    {
      "name": "linux-clang-development",
      "configurePreset": "linux-clang-development",
      "output": {
        "outputOnFailure": true
      }
    },
    {
      "name": "linux-clang-release",
      "configurePreset": "linux-clang-release",
      "output": {
        "outputOnFailure": true
      }
    },
    {
      "name": "macos-clang-debug",
      "configurePreset": "macos-clang-debug",
      "output": {
        "outputOnFailure": true
      }
    },
    {
      "name": "macos-clang-development",
      "configurePreset": "macos-clang-development",
      "output": {
        "outputOnFailure": true
      }
    },
    {
      "name": "macos-clang-release",
      "configurePreset": "macos-clang-release",
      "output": {
        "outputOnFailure": true
      }
    }
  ]
}
""",
        ),
        TemplateFile(
            "src/main.cpp",
            """// Minimal Ludus application template (v3).
#include <ludus/foundation/base/version.hpp>

#include <string_view>

int main()
{
    return ludus::foundation::version_string().empty() ? 1 : 0;
}
""",
        ),
        TemplateFile(
            ".gitignore",
            """# Ludus project — ignore machine-local state and build output (P04).
/out/
/CMakeUserPresets.json
/.vscode/settings.json
/.ludus/
/.ludus-trash/
# Scene writers recreate this lock. Keep the scene catalog and required objects available to a fresh checkout.
/assets/.scene-writer.lock
# macOS Finder metadata.
.DS_Store
""",
        ),
        TemplateFile(
            ".vscode/launch.json",
            # Portable: CMake Tools resolves the selected preset's executable, so
            # the file holds no machine paths and stays tracked.
            json.dumps({
                "version": "0.2.0",
                "configurations": [{
                    "name": "Ludus: Debug launch target (Windows)",
                    "type": "cppvsdbg",
                    "request": "launch",
                    "program": "${command:cmake.launchTargetPath}",
                    "args": [],
                    "cwd": "${workspaceFolder}",
                    "console": "integratedTerminal",
                }],
            }, indent=2) + "\n",
        ),
        TemplateFile(
            ".vscode/extensions.json",
            json.dumps({"recommendations": ["ms-vscode.cmake-tools", "ms-vscode.cpptools"]}, indent=2) + "\n",
        ),
        # Tracked placeholders keep these directories in a fresh clone. The
        # ignored .ludus/ state directory has none: each writer creates it.
        TemplateFile("assets/.keep", ""),
        TemplateFile("config/.keep", ""),
    ]
    return Template(id="minimal", version=7, files=files)


def _first_person_template() -> Template:
    files = _minimal_template().files
    files.extend(TemplateFile(relpath, content) for relpath, content in first_person_template.template_files())
    return Template(id="first-person", version=1, files=files)


_TEMPLATES: dict[str, Template] = {t.id: t for t in (_minimal_template(), _first_person_template())}


def available_templates() -> list[tuple[str, int]]:
    return sorted((t.id, t.version) for t in _TEMPLATES.values())


def get_template(template_id: str) -> Template:
    tmpl = _TEMPLATES.get(template_id)
    if tmpl is None:
        raise ToolingError(
            INVALID_PROJECT,
            f"unknown template {template_id!r}; available: {[t for t, _ in available_templates()]}",
        )
    return tmpl


def render_files(template: Template, inputs: ProjectInputs, *,
                 placeholders: frozenset[str] = frozenset()) -> list[TemplateFile]:
    """Return the rendered template files (does not touch the filesystem).

    Keys in ``placeholders`` stay as ``{{ KEY }}`` for a later renderer (the
    browser editor's session template); ``inputs`` values for those keys are
    ignored and are not validated here.
    """
    if "TARGET" not in placeholders:
        _validate_identifier(inputs.target)
    link_targets = " ".join(f"Ludus::{c}" for c in (inputs.components or ["FoundationBase"]))
    values = {
        "NAME": inputs.name,
        "TARGET": inputs.target,
        "LINK_TARGETS": link_targets,
        "ENGINE_VERSION": inputs.engine_version,
        "PRESET": inputs.preset,
        "LINUX_CXX_COMPILER": pinned_llvm_tool("clang++"),
    }
    unknown = placeholders - values.keys()
    if unknown:
        raise ToolingError(GENERATION_FAILED, f"unknown deferred placeholders: {sorted(unknown)}")
    values.update({key: "{{ " + key + " }}" for key in placeholders})
    rendered: list[TemplateFile] = []
    for f in template.files:
        if f.relpath == "ludus.project.json":
            # Written by the caller (create.py) with the canonical descriptor.
            continue
        content = _substitute(f.content, values)
        if f.relpath == "CMakePresets.json":
            presets = json.loads(content)
            for flavor, configuration in WINDOWS_CONFIGURATIONS.items():
                ninja = {
                    "generator": "Ninja",
                    "cacheVariables": {"CMAKE_BUILD_TYPE": configuration, "CMAKE_CXX_COMPILER": "cl.exe"},
                }
                for prefix, fields in (("windows-msvc-", ninja),
                                       (WINDOWS_VISUAL_STUDIO_PREFIX, visual_studio_configure_fields(configuration))):
                    name = prefix + flavor.lower()
                    condition = {"type": "equals", "lhs": "${hostSystemName}", "rhs": "Windows"}
                    fields["cacheVariables"].update(CMAKE_PREFIX_PATH="$env{LUDUS_SDK_PREFIX}",
                                                    BUILD_TESTING="ON", LUDUS_PROJECT_SDK_FLAVOR=flavor)
                    presets["configurePresets"].append(dict(fields, name=name, condition=condition,
                                                           binaryDir="${sourceDir}/out/build/" + name))
                    build = {"name": name, "configurePreset": name, "condition": condition}
                    if prefix == WINDOWS_VISUAL_STUDIO_PREFIX:
                        build["configuration"] = configuration
                    presets["buildPresets"].append(build)
                    presets["testPresets"].append(dict(build, output={"outputOnFailure": True},
                                                       execution={"noTestsAction": "error"}))
            content = json.dumps(presets, indent=2) + "\n"
        rendered.append(TemplateFile(f.relpath, content, f.executable))
    return rendered


def _validate_relpath(relpath: str, dest_root: Path) -> Path:
    if not relpath or os.path.isabs(relpath):
        raise ToolingError(GENERATION_FAILED, f"template path must be relative: {relpath!r}")
    norm = os.path.normpath(relpath)
    if norm.startswith("..") or ".." in Path(norm).parts:
        raise ToolingError(GENERATION_FAILED, f"template path escapes the project: {relpath!r}")
    target = (dest_root / norm).resolve()
    root = dest_root.resolve()
    if target != root and not str(target).startswith(str(root) + os.sep):
        raise ToolingError(GENERATION_FAILED, f"template path escapes the project: {relpath!r}")
    return dest_root / norm


@dataclass
class StagedProject:
    staging: Path
    destination: Path


def stage_project(
    files: list[TemplateFile],
    destination: Path,
    *,
    extra_files: Optional[list[TemplateFile]] = None,
    cancel_check: Optional[Callable[[], None]] = None,
) -> StagedProject:
    """Stage a complete project into a sibling directory of ``destination``.

    Does NOT publish. Validates every path, rejects an existing destination
    (including a nonempty directory or a symlink), and leaves the staging dir for
    ``publish_project`` to atomically rename into place.
    """
    destination = Path(destination)
    _reject_existing_destination(destination)

    parent = destination.parent
    parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=f".{destination.name}.", suffix=".staging", dir=str(parent)))

    all_files = list(files) + list(extra_files or [])
    try:
        for f in all_files:
            if cancel_check is not None:
                cancel_check()
            target = _validate_relpath(f.relpath, staging)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(f.content, encoding="utf-8")
            if f.executable:
                os.chmod(target, 0o755)
        return StagedProject(staging=staging, destination=destination)
    except Exception:
        shutil.rmtree(staging, ignore_errors=True)
        raise


def _reject_existing_destination(destination: Path) -> None:
    if destination.is_symlink():
        raise ToolingError(DESTINATION_EXISTS, f"destination is a symlink: {destination}")
    if destination.exists():
        raise ToolingError(DESTINATION_EXISTS, f"destination already exists: {destination}")


def publish_project(staged: StagedProject) -> Path:
    """Atomically publish the staged project to an absent destination (P08).

    ``os.rename`` is NOT safe on its own here: on Linux it silently replaces an
    *empty* destination directory, so a bare pre-check + rename has a TOCTOU
    window where an empty directory racing in between the check and the rename
    would be clobbered. Instead we *atomically claim* the destination with an
    exclusive ``os.mkdir`` (which raises FileExistsError for ANY existing path,
    empty or not), then move the staged children into the claimed directory. If
    the claim fails, the destination already exists and we never overwrite it.
    """
    destination = staged.destination
    if destination.is_symlink():
        shutil.rmtree(staged.staging, ignore_errors=True)
        raise ToolingError(DESTINATION_EXISTS, f"destination is a symlink: {destination}")
    try:
        # Exclusive create: fails with FileExistsError if anything is already at
        # the path, closing the empty-directory race that os.rename would miss.
        os.mkdir(destination)
    except FileExistsError as exc:
        shutil.rmtree(staged.staging, ignore_errors=True)
        raise ToolingError(DESTINATION_EXISTS, f"destination already exists: {destination}") from exc
    except OSError as exc:
        shutil.rmtree(staged.staging, ignore_errors=True)
        raise ToolingError(GENERATION_FAILED, f"failed to create destination: {exc}") from exc

    try:
        # Move every staged entry into the freshly-claimed destination. Both the
        # staging dir and destination are in the same parent (same filesystem),
        # so each move is an atomic rename.
        for entry in list(staged.staging.iterdir()):
            os.rename(entry, destination / entry.name)
        os.rmdir(staged.staging)
        return destination
    except OSError as exc:
        # Roll back the partial publish: we created the destination, so removing
        # it leaves the workspace as it was (we never touched a pre-existing dir).
        shutil.rmtree(destination, ignore_errors=True)
        shutil.rmtree(staged.staging, ignore_errors=True)
        raise ToolingError(GENERATION_FAILED, f"failed to publish project: {exc}") from exc


def discard_staging(staged: StagedProject) -> None:
    shutil.rmtree(staged.staging, ignore_errors=True)

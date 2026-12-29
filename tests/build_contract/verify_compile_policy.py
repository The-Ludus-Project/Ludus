"""Check effective compiler policy, rather than the order claimed by CMake comments."""

import json
from pathlib import Path
import re
import shlex
import subprocess
import sys


# When LUDUS_ENABLE_PCH is ON, CMake injects precompiled-header flags into every
# compile command. Replaying such a command for a policy/self-sufficiency probe
# must NOT touch the PCH: it would force-include the precompiled foundational
# header (defining assert_config.hpp macros -> breaks the override-rejection
# probe) or feed the binary .pch back as a source (CPCH parse errors / UTF-8
# decode failures). A PCH is a build accelerator only (ADR 0007), so these probes
# strip every PCH-related flag and observe identical results with or without it.
#
# The flavours CMake/Clang emit that must be removed, with their argument(s):
#   -include <cmake_pch.hxx>                     (force-include the PCH header)
#   -include-pch <path.pch|.gch>                 (consume a PCH directly)
#   -Xclang -emit-pch                            (generate a PCH; the PCH entry)
#   -Xclang -include-pch -Xclang <path.pch>      (consume via cc1)
#   -Xclang -include -Xclang <cmake_pch.hxx>     (force-include via cc1, Clang's editor PCH)
#   -Xclang <path.pch|.hxx>                      (cc1 PCH path argument)
#   -x c++-header                                (compile the .hxx as a header)
_PCH_FLAGS_WITH_ARG = ("-include", "-include-pch", "-include-pch-out")
_PCH_XCLANG_DIRECTIVES = ("-emit-pch", "-include-pch", "-include", "-building-pch-with-obj", "-fno-pch-timestamp")


def _looks_like_pch_path(token: str) -> bool:
    return token.endswith((".pch", ".gch")) or "cmake_pch" in token


def compiler_options(entry):
    arguments = entry.get("arguments") or shlex.split(entry["command"])
    result = []
    skip = False
    drop_next = False
    index = 0
    while index < len(arguments):
        arg = arguments[index]
        if skip:
            skip = False
        elif drop_next:
            # The path argument that followed a stripped force-include/PCH flag.
            drop_next = False
        elif arg in ("-o", "-c"):
            skip = True
        elif arg in _PCH_FLAGS_WITH_ARG:
            # Drop the flag and its following path argument (the PCH/header).
            drop_next = True
        elif arg == "-Xclang" and index + 1 < len(arguments) and (
            arguments[index + 1] in _PCH_XCLANG_DIRECTIVES or _looks_like_pch_path(arguments[index + 1])
        ):
            # Drop this "-Xclang <pch-directive-or-path>" pair. If the directive
            # is -include-pch or -include, the following "-Xclang <path>" pair is
            # dropped by the same rule on its own iteration.
            index += 2
            continue
        elif arg == "-x" and index + 1 < len(arguments) and arguments[index + 1] == "c++-header":
            # The PCH build compiles the generated .hxx as a header; the probe
            # supplies its own "-x c++" instead.
            index += 2
            continue
        # Profiling controls output artifacts, not compiler semantics. Clang
        # rejects -ftime-trace with -fsyntax-only under warnings-as-errors.
        # -fpch-* / -Winvalid-pch tune PCH handling and are meaningless (and can
        # warn) once the PCH flags are gone.
        elif not arg.startswith(("@", "-ftime-trace", "-fpch-", "-Winvalid-pch")):
            result.append(arg)
        index += 1
    return result


def is_pch_entry(entry) -> bool:
    """A compile_commands entry that builds a precompiled header, not a real TU.

    When LUDUS_ENABLE_PCH=ON, CMake adds an entry whose source is the generated
    cmake_pch.hxx (compiled to a .pch/.gch). Policy probes must skip it: it is
    not engine source, and it must never be re-fed as a source file.
    """
    source = entry.get("file", "")
    return source.endswith((".hxx", ".pch", ".gch")) or "cmake_pch" in source


def get_ludus_target(entry):
    """Read the owning target from its object output, rather than include/definition text."""
    output = entry.get("output")
    if output is None:
        arguments = entry.get("arguments") or shlex.split(entry["command"])
        for index, argument in enumerate(arguments[:-1]):
            if argument == "-o":
                output = arguments[index + 1]
                break
    match = re.search(r"(?:^|/)CMakeFiles/(ludus_[^/]+)\.dir/", (output or "").replace("\\", "/"))
    return match.group(1) if match is not None else None


# Targets shared by several test executables, with the directory that owns their sources.
SHARED_TEST_SUPPORT = {
    "ludus_renderer_test_oracles": ("modules", "graphics", "renderer", "tests"),
    "ludus_world_data_test_world": ("modules", "runtime", "world_data", "tests"),
}


def should_enable_test_exceptions(target, source):
    if target.endswith("_tests"):
        return True
    path = Path(source)
    # Shared test support contains Catch2 assertions and is used only by test
    # executables. Limit its permission to its own module's test sources.
    support_directory = SHARED_TEST_SUPPORT.get(target)
    if support_directory is not None:
        return path.parent.parts[-len(support_directory):] == support_directory
    # Shared Catch2 entry objects are test-only too. Keep their permission tied
    # to test source or their own generated MOC aggregator, never engine source.
    return target.endswith("_test_main") and (
        "tests" in path.parts or
        (path.parent.name == target + "_autogen" and path.name == "mocs_compilation.cpp")
    )


def main():
    entries = json.loads(Path(sys.argv[1]).read_text())
    checked = 0
    exception_macros = {}
    for entry in entries:
        # Catch2 executables and their shared test support opt in. Native
        # assertion child executables intentionally do not opt into exceptions.
        target = get_ludus_target(entry)
        if target is None:
            continue
        # Skip the precompiled-header build entry (LUDUS_ENABLE_PCH=ON).
        if is_pch_entry(entry):
            continue
        # The C++ exception policy applies to C++ translation units. The pinned
        # private miniaudio dependency (audio spec design section 2) is compiled
        # as C with its own language flags; re-forcing "-x c++" on a -std=gnu11
        # command is invalid and the no-exceptions contract does not apply to a
        # third-party C unit. Skip C sources.
        if entry.get("file", "").endswith((".c",)):
            continue
        expected = should_enable_test_exceptions(target, entry["file"])
        language = "objective-c++" if entry["file"].endswith(".mm") else "c++"
        command = (*compiler_options(entry), "-x", language, "-dM", "-E", "-")
        directory = entry["directory"]
        probe = (directory, command)
        # Reuse the empty-input macro result for identical compiler invocations.
        # Every source still gets its own target-policy comparison below.
        if probe not in exception_macros:
            result = subprocess.run(
                command, input="", text=True, capture_output=True, cwd=directory, check=True,
            )
            exception_macros[probe] = "#define __cpp_exceptions " in result.stdout
        actual = exception_macros[probe]
        if actual != expected:
            repair = ("Apply ludus_enable_test_exceptions() to this Catch2 test target." if expected else
                      "Remove exception-enabling flags; only Catch2 test targets may opt in.")
            raise RuntimeError(f"Wrong exception policy: {entry['file']}: {actual}, expected {expected}. {repair}")
        checked += 1
    if not checked:
        raise RuntimeError("No Ludus compilation commands checked")
    print(
        f"Verified effective exception policy for {checked} compilation commands "
        f"(compiler probes: {len(exception_macros)})"
    )


if __name__ == "__main__":
    main()

"""Compile the Windows runtime, the Editor and their tests with MSVC, and run nothing.

The Ninja and Editor lanes of windows-direct3d12.yml build these targets in separate trees and then
run them. This builds one tree and keeps going after an error, so one run reports every failure.
"""

import subprocess
import sys

import windows_qualification as qualification

EDITOR_TARGETS = ("ludus_editor", "ludus_editor_tests")
OPTIONS = ("LUDUS_BUILD_EDITOR", "LUDUS_BUILD_SHADER_WORKER", "LUDUS_BUILD_BEHAVIOR",
           "LUDUS_BUILD_BEHAVIOR_ACCEPTANCE")


def targets():
    """Return every target the uninstrumented Ninja lane builds, then the Editor's."""
    return qualification.runtime_targets(is_sanitized=False) + EDITOR_TARGETS


def main():
    preset = qualification.PRESET
    try:
        qualification.run("cmake", "--preset", preset, *(f"-D{option}=ON" for option in OPTIONS))
        qualification.run("cmake", "--build", "--preset", preset, "--target", *targets(), "--", "-k", "0")
    except subprocess.SubprocessError as error:
        print(f"Windows compile: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

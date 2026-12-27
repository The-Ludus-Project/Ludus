"""Build editor test fixtures with optional suites, excluded targets and private precompiled headers."""

from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    source, cmake, compiler, ninja, build_directory = sys.argv[1:]
    helper = Path(source) / "apps/editor/cmake/EditorTestDependencies.cmake"
    with tempfile.TemporaryDirectory(prefix="editor-test-dependencies-", dir=build_directory) as temporary:
        root = Path(temporary)
        fixture = root / "source"
        fixture.mkdir()
        (fixture / "main.cpp").write_text("int main() { return 0; }\n")
        (fixture / "second.cpp").write_text("int second() { return 0; }\n")
        (fixture / "fixture.hpp").write_text("#pragma once\n")
        (fixture / "excluded.cpp").write_text("#error This target must not enter the editor test closure\n")
        (fixture / "nested").mkdir()
        (fixture / "nested/CMakeLists.txt").write_text(
            "add_executable(ludus_foreign_tests EXCLUDE_FROM_ALL ../excluded.cpp)\n")
        (fixture / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.29)\n"
            "set(CMAKE_CXX_SCAN_FOR_MODULES OFF)\n"
            "set(CMAKE_CXX_STANDARD 23)\nset(CMAKE_CXX_EXTENSIONS OFF)\n"
            "project(EditorTestDependencies LANGUAGES CXX)\n"
            "option(SHOULD_ENABLE_OPTIONAL_SUITE \"Build another editor suite\" OFF)\n"
            "option(SHOULD_ENABLE_AGGREGATE \"Build the editor test entry point\" ON)\n"
            "if(SHOULD_ENABLE_AGGREGATE)\n"
            "  add_executable(ludus_editor_tests main.cpp second.cpp)\n"
            "  target_include_directories(ludus_editor_tests PRIVATE .)\n"
            "endif()\n"
            "add_executable(ludus_existing_tests EXCLUDE_FROM_ALL main.cpp fixture.hpp)\n"
            "if(SHOULD_ENABLE_OPTIONAL_SUITE)\n"
            "  add_executable(ludus_new_preview_setup_tests EXCLUDE_FROM_ALL main.cpp)\n"
            "endif()\n"
            "add_executable(ludus_editor_benchmark EXCLUDE_FROM_ALL excluded.cpp)\n"
            "add_library(ludus_helper_tests OBJECT EXCLUDE_FROM_ALL excluded.cpp)\n"
            "add_subdirectory(nested)\n"
            f'include("{helper.as_posix()}")\n'
            "ludus_complete_editor_test_target(ludus_editor_tests)\n"
            f'list(APPEND CMAKE_MODULE_PATH "{Path(source).as_posix()}/cmake")\n'
            f'include("{(helper.parent / "EditorPrecompiledHeaders.cmake").as_posix()}")\n'
            "set(LUDUS_EDITOR_PRECOMPILED_HEADER_NAMES fixture.hpp)\n"
            # Inspect the native code editor's private additions without requiring Qt in the fixture.
            "add_library(ludus_editor_code OBJECT EXCLUDE_FROM_ALL main.cpp second.cpp)\n"
            "ludus_editor_apply_precompiled_headers(ludus_editor_code ludus_editor_tests ludus_existing_tests)\n"
            "get_target_property(code_headers ludus_editor_code PRECOMPILE_HEADERS)\n"
            "if(LUDUS_EDITOR_PRECOMPILED_HEADERS AND NOT EMSCRIPTEN)\n"
            '  if(NOT code_headers MATCHES "QFuture" OR NOT code_headers MATCHES "QThread")\n'
            '    message(FATAL_ERROR "The native code editor should precompile its Qt worker headers")\n'
            "  endif()\n"
            'elseif(code_headers MATCHES "QFuture|QThread")\n'
            '  message(FATAL_ERROR "Worker headers require native editor PCH support")\n'
            "endif()\n"
            "get_target_property(single ludus_existing_tests PRECOMPILE_HEADERS)\n"
            "if(single)\n"
            '  message(FATAL_ERROR "A header listed beside one source must not trigger a PCH")\n'
            "endif()\n"
            "if(TARGET ludus_editor_tests)\n"
            "  get_target_property(multiple ludus_editor_tests PRECOMPILE_HEADERS)\n"
            "  if((LUDUS_EDITOR_PRECOMPILED_HEADERS AND NOT multiple) OR\n"
            "     (NOT LUDUS_EDITOR_PRECOMPILED_HEADERS AND multiple))\n"
            '    message(FATAL_ERROR "A multi-source target must honor the editor PCH setting")\n'
            "  endif()\n"
            "endif()\n"
            "foreach(target IN ITEMS ludus_existing_tests ludus_new_preview_setup_tests)\n"
            "  if(TARGET ${target})\n"
            "    file(GENERATE OUTPUT \"${CMAKE_CURRENT_BINARY_DIR}/${target}.path\" "
            "CONTENT \"$<TARGET_FILE:${target}>\")\n"
            "  endif()\n"
            "endforeach()\n")
        for optional, aggregate in [(False, True), (True, True), (True, False)]:
            build = root / f"build-{optional}-{aggregate}"
            subprocess.run([cmake, "-S", str(fixture), "-B", str(build), "-G", "Ninja",
                            f"-DCMAKE_CXX_COMPILER={compiler}", f"-DCMAKE_MAKE_PROGRAM={ninja}",
                            f"-DLUDUS_EDITOR_PRECOMPILED_HEADERS={'ON' if optional else 'OFF'}",
                            f"-DSHOULD_ENABLE_OPTIONAL_SUITE={'ON' if optional else 'OFF'}",
                            f"-DSHOULD_ENABLE_AGGREGATE={'ON' if aggregate else 'OFF'}"], check=True)
            if not aggregate:
                continue
            subprocess.run([cmake, "--build", str(build), "--target", "ludus_editor_tests", "--parallel", "2"],
                           check=True)
            targets = ["ludus_existing_tests"] + (["ludus_new_preview_setup_tests"] if optional else [])
            for target in targets:
                executable = Path((build / f"{target}.path").read_text())
                if not executable.is_file():
                    raise RuntimeError(f"{target} was not built; attach every editor test executable "
                                       "to ludus_editor_tests through EditorTestDependencies.cmake")
    print("Verified editor test build closure with optional suites enabled, disabled and no aggregate")


if __name__ == "__main__":
    main()

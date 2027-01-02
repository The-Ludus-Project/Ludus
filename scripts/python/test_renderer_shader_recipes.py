"""Renderer recipe ownership and source/installed CMake boundary regressions."""

import json
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SHADERS = ROOT / "modules/graphics/renderer/shaders"


class RendererShaderRecipesTests(unittest.TestCase):
    def configure(self, installed=False, names=None, system="Linux"):
        recipes = json.loads((SHADERS / "recipes.json").read_text())
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            helper = ROOT / "cmake/LudusRendererShaders.cmake"
            if installed:
                helper = root / "sdk/LudusRendererShaders.cmake"
                helper.parent.mkdir()
                shutil.copyfile(ROOT / "cmake/LudusRendererShaders.cmake", helper)
                shutil.copytree(SHADERS, helper.parent / "shaders")
            project = root / "project"
            project.mkdir()
            (project / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.29)\nproject(Recipes NONE)\n"
                f"set(CMAKE_SYSTEM_NAME {system})\n"
                "add_library(cooked INTERFACE)\n"
                "function(ludus_require_file path)\n"
                ' if(NOT EXISTS "${path}")\n message(FATAL_ERROR "Missing ${path}")\n endif()\n'
                "endfunction()\n"
                "function(ludus_compile_shader)\n"
                ' cmake_parse_arguments(SH "RASTER;DXIL_OUT_OF_LINE;NATIVE_RAY_QUERIES;SOFTWARE_RAY_QUERIES;FRAGMENT_STORAGE;RASTER_STORAGE" "TARGET;NAME;SOURCE;VERTEX;FRAGMENT;COMPUTE" "INCLUDES;DEFINES;DEPENDS" ${ARGN})\n'
                ' if(NOT EXISTS "${SH_SOURCE}")\n message(FATAL_ERROR "Missing source")\n endif()\n'
                " foreach(path IN LISTS SH_INCLUDES)\n"
                '  if(NOT IS_DIRECTORY "${path}")\n message(FATAL_ERROR "Missing include")\n endif()\n'
                " endforeach()\n"
                ' file(APPEND "${CMAKE_BINARY_DIR}/calls.txt" "${SH_NAME}|${SH_SOURCE}|${SH_VERTEX}|${SH_FRAGMENT}|${SH_COMPUTE}|${SH_DEPENDS}|${SH_NATIVE_RAY_QUERIES}|${SH_SOFTWARE_RAY_QUERIES}|${SH_FRAGMENT_STORAGE}|${SH_RASTER_STORAGE}|${SH_DXIL_OUT_OF_LINE}|${SH_DEFINES}\\n")\n'
                "endfunction()\n"
                f'include("{helper}")\n'
                "ludus_compile_renderer_shaders(TARGET cooked SHADERS "
                + " ".join(names if names is not None else recipes)
                + ")\n"
            )
            result = subprocess.run(
                ["cmake", "-S", str(project), "-B", str(root / "build")],
                text=True,
                capture_output=True,
                check=False,
            )
            calls = root / "build/calls.txt"
            return result, calls.read_text().splitlines() if calls.exists() else []

    def test_source_and_installed_recipes_match(self):
        recipes = json.loads((SHADERS / "recipes.json").read_text())
        for installed in [False, True]:
            with self.subTest(installed=installed):
                result, calls = self.configure(installed)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(len(calls), len(recipes))
                for call in calls:
                    (name, source, vertex, fragment, compute, dependency, native_rays, software_rays, fragment_storage,
                     raster_storage, out_of_line, defines) = call.split("|")
                    recipe = recipes[name]
                    self.assertEqual(Path(source).name, recipe["source"])
                    self.assertEqual(vertex, recipe.get("vertex", ""))
                    self.assertEqual(fragment, recipe.get("fragment", ""))
                    self.assertEqual(compute, recipe.get("compute", ""))
                    self.assertEqual(Path(dependency).name, "recipes.json")
                    self.assertEqual(native_rays, "TRUE" if recipe.get("native_ray_queries") else "FALSE")
                    self.assertEqual(software_rays, "TRUE" if recipe.get("software_ray_queries") else "FALSE")
                    self.assertEqual(fragment_storage, "TRUE" if recipe.get("fragment_storage") else "FALSE")
                    self.assertEqual(raster_storage, "TRUE" if recipe.get("raster_storage") else "FALSE")
                    self.assertEqual(out_of_line, "TRUE" if recipe.get("dxil_out_of_line") else "FALSE")
                    # A LUSL recipe's configuration values become NAME=VALUE DEFINES, in name order (CMake's
                    # string(JSON MEMBER) order).
                    expected = sorted(f"{macro}={value}" for macro, value in recipe.get("defines", {}).items())
                    self.assertEqual(defines.split(";") if defines else [], expected)
                    if expected:
                        self.assertTrue(recipe["source"].endswith(".lusl"), name)
                    # Follow literal source includes so composed recipes retain their real stage owners.
                    pending = [SHADERS / recipe["source"]]
                    seen = set()
                    text = ""
                    while pending:
                        included = pending.pop()
                        if included in seen:
                            continue
                        seen.add(included)
                        body = included.read_text()
                        text += body
                        pending.extend(child for relative in re.findall(r'^\s*#\s*include\s+"([^"\n]+)"', body, re.M)
                                       if (child := included.parent / relative).is_file())
                    for entry in [vertex, fragment, compute]:
                        if entry:
                            self.assertIn(entry + "(", text)

    def test_metal_buffer_lengths_translate_only_on_apple(self):
        name = "renderer_compute_skinning"
        for system, expected in [("Darwin", "TRUE"), ("iOS", "TRUE"), ("Linux", "FALSE"), ("Windows", "FALSE")]:
            for installed in [False, True]:
                with self.subTest(system=system, installed=installed):
                    result, calls = self.configure(installed, [name], system)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertEqual([call.split("|")[7] for call in calls], [expected])

    def test_buffer_length_queries_declare_a_metal_route(self):
        # Pull requests compile no Metal, where Slang rejects GetDimensions() on a structured buffer.
        recipes = json.loads((SHADERS / "recipes.json").read_text())
        includes = [SHADERS, *(ROOT / "modules").glob("*/*/shaders")]
        routes = ("metal_buffer_lengths", "software_ray_queries", "native_ray_queries")
        querying = set()
        for name, recipe in recipes.items():
            pending = [SHADERS / recipe["source"]]
            seen = set()
            text = ""
            while pending:
                source = pending.pop()
                if source in seen:
                    continue
                seen.add(source)
                body = re.sub(r"//[^\n]*", "", source.read_text())
                text += body
                for relative in re.findall(r'^\s*#\s*include\s+"([^"\n]+)"', body, re.M):
                    pending.extend([path for root in [source.parent, *includes]
                                    if (path := (root / relative).resolve()).is_file()][:1])
            buffers = set(re.findall(r"\b(?:RW)?StructuredBuffer\s*<[^;>]+>\s+(\w+)", text))
            if any(re.search(rf"\b{buffer}\s*\.\s*GetDimensions\s*\(", text) for buffer in buffers):
                querying.add(name)
                self.assertTrue(any(recipe.get(route) for route in routes),
                                f"{name} queries a structured buffer's length; add metal_buffer_lengths to its recipe")
        self.assertIn("renderer_compute_skinning", querying)

    def test_unknown_and_duplicate_recipes_fail_configure(self):
        for names, diagnostic in [
            (["renderer_missing"], "Unknown renderer shader recipe"),
            (["renderer_lit", "renderer_lit"], "Duplicate renderer shader recipe"),
        ]:
            for installed in [False, True]:
                with self.subTest(names=names, installed=installed):
                    result, _ = self.configure(installed, names)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(diagnostic, result.stderr)

    def configure_slots(self, names):
        """Configure ludus_generate_renderer_shader_slots for `names` with a recording stub."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            (project / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.29)\nproject(Slots NONE)\n"
                "add_library(renderer INTERFACE)\n"
                "function(ludus_require_file path)\n"
                ' if(NOT EXISTS "${path}")\n message(FATAL_ERROR "Missing ${path}")\n endif()\n'
                "endfunction()\n"
                "function(ludus_generate_shader_slots)\n"
                ' cmake_parse_arguments(SLOTS "" "TARGET;NAME;SOURCE" "INCLUDES;DEFINES;DEPENDS" ${ARGN})\n'
                ' if(NOT EXISTS "${SLOTS_SOURCE}")\n message(FATAL_ERROR "Missing source")\n endif()\n'
                ' file(APPEND "${CMAKE_BINARY_DIR}/slots.txt" "${SLOTS_NAME}|${SLOTS_SOURCE}\\n")\n'
                "endfunction()\n"
                f'include("{ROOT / "cmake/LudusRendererShaders.cmake"}")\n'
                "ludus_generate_renderer_shader_slots(TARGET renderer SHADERS " + " ".join(names) + ")\n"
            )
            result = subprocess.run(
                ["cmake", "-S", str(project), "-B", str(root / "build")], text=True, capture_output=True, check=False
            )
            calls = root / "build/slots.txt"
            return result, calls.read_text().splitlines() if calls.exists() else []

    def test_slot_tables_come_from_lusl_recipe_sources(self):
        recipes = json.loads((SHADERS / "recipes.json").read_text())
        lusl = [name for name, recipe in recipes.items() if recipe["source"].endswith(".lusl")]
        self.assertIn("renderer_composite", lusl)
        result, calls = self.configure_slots(lusl)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual([call.split("|")[0] for call in calls], lusl)
        for call in calls:
            name, source = call.split("|")
            self.assertEqual(Path(source).name, recipes[name]["source"])
        # A Slang recipe has no slot table to bind by.
        result, calls = self.configure_slots(["renderer_gpu_preview"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("is not LUSL", result.stderr)
        self.assertEqual(calls, [])

    def test_consumers_do_not_duplicate_builtin_recipes(self):
        for name in [
            "apps/editor/CMakeLists.txt",
            "modules/graphics/renderer/CMakeLists.txt",
            "tests/sdk_consumer/renderer/CMakeLists.txt",
            "examples/reference-scene/CMakeLists.txt",
        ]:
            text = (ROOT / name).read_text()
            self.assertNotIn("renderer_vertex_entry", text)
            self.assertNotRegex(text, r"ludus_compile_shader\([^)]*NAME\s+renderer_")
            self.assertIn("ludus_compile_renderer_shaders(", text)

    def test_only_view_recipes_compile_the_lighting_views(self):
        """The diagnostic views made the shipping resolve spill registers, so they stay in recipes of their own."""
        recipes = json.loads((SHADERS / "recipes.json").read_text())
        states = {
            name: recipe.get("defines", {}).get("LUDUS_DEFERRED_LIGHTING_VIEW")
            for name, recipe in recipes.items()
            if recipe["source"] == "renderer_deferred_lighting.lusl"
        }
        views = {"renderer_deferred_lighting_view", "renderer_atmosphere_deferred_view"}
        self.assertEqual({name for name, state in states.items() if state == 1}, views)
        self.assertEqual({state for name, state in states.items() if name not in views}, {0})
        for view in views:
            shipping = dict(recipes[view.removesuffix("_view")])
            expected = {**shipping, "fragment_storage": True}
            expected["defines"] = {**shipping["defines"], "LUDUS_DEFERRED_LIGHTING_VIEW": 1}
            self.assertEqual(recipes[view], expected)


if __name__ == "__main__":
    unittest.main()

"""DIAGNOSTIC PROBE ONLY: run the near directional doorway on both WARPs with several shadow comparisons."""
import shutil
import subprocess
import sys
import time

VARIANTS = ("new", "before")


def probe(root, preset, environment):
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    build = root / "out/build" / preset
    shaders = root / "modules/graphics/renderer/shaders"
    environment = dict(environment, PYTHONUTF8="1")

    def execute(label, *command, timeout=2400):
        start = time.time()
        try:
            result = subprocess.run([str(part) for part in command], cwd=root, env=environment, timeout=timeout,
                                    capture_output=True, text=True, encoding="utf-8", errors="replace")
            code, text = result.returncode, result.stdout + result.stderr
        except subprocess.TimeoutExpired:
            code, text = "timeout", ""
        lines = text.splitlines()
        failures = sum("FAILED:" in line for line in lines)
        summary = [line for line in lines if "assertions" in line or "All tests passed" in line]
        print(f"PROBE {label}: exit {code}, {failures} failed checks, {time.time() - start:.0f} s, {summary[-1:]}", flush=True)
        if code != 0:
            first = next((i for i, line in enumerate(lines) if "FAILED:" in line or "error" in line.lower()), 0)
            print("\n".join(lines[first:first + 14]), flush=True)
        return code

    target = "ludus_render_graph_dxil_system_warp_tests"
    for variant in VARIANTS:
        for name in ("renderer_lit.luslh", "renderer_lit.slang"):
            shutil.copyfile(root / "tests/build_contract/warp_probe" / variant / name, shaders / name)
            (shaders / name).touch()
        if execute(f"{variant} build", "cmake", "--build", "--preset", preset, "--target", target) != 0:
            continue
        tests = next(path for path in build.rglob(target + ".exe"))
        suite = next(path for path in build.rglob("ludus_render_graph_dxil_tests.exe"))
        packages = [path for path in build.rglob("rg2_clustered_Default.lurgrt")]
        print("PROBE", variant, "packages", [path.stat().st_size for path in packages], flush=True)
        staged = tests.parent / "WARP"
        shutil.rmtree(staged, ignore_errors=True)
        if variant != "old":  # Its 430 failures are already reproduced (run 53156279561).
            execute(f"{variant} system WARP, whole suite", tests)
        shutil.copytree(suite.parent / "WARP", staged)
        execute(f"{variant} packaged WARP, doorway", tests, "[directional-near-replay]")
        shutil.rmtree(staged, ignore_errors=True)
        if variant in ("mid", "new"):
            execute(f"{variant} packaged WARP, shadow parity", suite, "[deferred-shadow-parity],[hybrid-shadows]")

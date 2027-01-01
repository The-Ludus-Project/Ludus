"""Create a fresh Linux Development project and qualify the one-shot PEC diagnostic."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "scripts/python"))
sys.path.insert(0, str(ROOT / "modules/runtime/render_callbacks/tests"))

from ludus_tools import render_graph_bindings as bindings
from experiment import run
from gpu import Device
from lifecycle import BUILD, CALLBACK, GRAPH, PRESET, WORLD, build, encode, verify


def create(output, sdk):
    project = output / "project"
    os.environ["LUDUS_SDK_PREFIX"] = str(sdk)
    host = [sys.executable, "-m", "ludus_tools"]
    environment = dict(os.environ, PYTHONPATH=str(ROOT / "scripts/python"))
    subprocess.run([*host, "project", "create", project, "--name", "UtdPower", "--sdk", sdk,
                    "--profile", PRESET, "--components", "GraphicsRenderer"], check=True, env=environment)
    subprocess.run([*host, "render-graph", "new", (project / GRAPH).parent], check=True, env=environment)
    for kind in ("configure", "build", "test"):
        subprocess.run(["cmake", "--list-presets=" + kind], cwd=project, check=True)
    shutil.copyfile(HERE.parent / "world_boundaries" / WORLD, project / WORLD)
    bindings.save(project, encode(dict(version=1, graphs={"main": GRAPH}, targets=[],
                                       shared=dict(allowed=["main"], default=dict(graph="main", configuration="Default")))))
    (project / CALLBACK).parent.mkdir(parents=True)
    shutil.copyfile(HERE / "power.cpp", project / CALLBACK)
    shutil.copyfile(HERE / "oracle.cpp", project / "src/oracle.cpp")
    shutil.copyfile(HERE / "measure.lusl", (project / GRAPH).parent / "measure.lusl")
    with (project / "CMakeLists.txt").open("a") as stream:
        stream.write("""
add_executable(oracle src/oracle.cpp)
target_link_libraries(oracle PRIVATE Ludus::GraphicsRenderer)
ludus_apply_app_policy(oracle)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ludus.render-scripts.json")
    ludus_add_render_callbacks(diagnostic WORLD aperture.world.json GRAPH main CONFIGURATION Default PREVIEW)
    add_test(NAME power_replay COMMAND diagnostic_replay)
    set_tests_properties(power_replay PROPERTIES TIMEOUT 30)
endif()
if(LUDUS_WARNINGS_AS_ERRORS)
    if(TARGET diagnostic)
        target_compile_options(diagnostic PRIVATE -Wall -Wextra -Werror)
    endif()
    target_compile_options(oracle PRIVATE -Wall -Wextra -Werror)
endif()
""")
    build(project)
    return project


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--slang", default="slangc")
    options = parser.parse_args()
    output = options.output.resolve()
    output.mkdir(parents=True)
    sdk = options.sdk.resolve()
    project = create(output, sdk)
    device = Device(sdk, output, options.slang, (project / GRAPH).parent / "measure.lusl")
    report = run(project / BUILD / "oracle", device, json.loads((project / WORLD).read_text()), output)
    verify(project, report)
    (output / "report.json").write_text(json.dumps(report, allow_nan=False, indent=2) + "\n")
    print(f"{report['draws_per_replica']} draws/replica, sensor {report['planes']['sensor']['sampled_W']:.9g} W, "
          f"sampling {report['sampling_percent']:+.4f}% ({report['baseline']['verdict']}), "
          f"balance {report['balance_percent']:+.4f}% ({report['balance']})")


if __name__ == "__main__":
    main()

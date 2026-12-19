"""Drive real worker publications while the World player pumps Application::Frame."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/shader-worker"))
sys.path.insert(0, str(ROOT / "scripts/python"))
from test_worker import wait_for_endpoint
from ludus_tools import render_graph_reload
from ludus_tools.errors import ToolingError


def wait_for_frame(player, marker):
    deadline = time.monotonic() + 30
    while not marker.exists():
        if player.poll() is not None or time.monotonic() >= deadline:
            raise RuntimeError(f"World player did not present {marker.name}")
        time.sleep(0.01)


def exercise(root, endpoint, executable, graph, helper, compiler, validator, dxc):
    source = root / "source"
    shutil.copytree(graph, source)
    output = root / "published"
    output.mkdir()
    package = output / "main.lurgrt"
    color = source / "main_shaders/color.slang"
    original = color.read_text()
    options = dict(helper=Path(helper), compiler=Path(compiler), worker_socket=endpoint)
    if sys.platform == "win32":
        options["dxc"] = Path(dxc)
    elif sys.platform != "darwin":
        options["validator"] = Path(validator)

    def publish(body):
        color.write_text(original.replace("return value.Color;", body))
        return render_graph_reload.rebuild(source / "main.lushader.json", root / "build", package, **options)

    with subprocess.Popen([executable, "[.world-live-graph]"], cwd=root) as player:
        try:
            wait_for_frame(player, output / "raster")
            red = publish("return float4(1,0,0,1);")
            wait_for_frame(player, output / "red")
            accepted = package.read_bytes()
            try:
                publish("invalid source")
            except ToolingError:
                if package.read_bytes() != accepted:
                    raise RuntimeError("Compiler failure replaced the live package")
            else:
                raise RuntimeError("The worker accepted invalid source")
            green = publish("return float4(0,1,0,1);")
            if red["runtime"]["interface_identity"] != green["runtime"]["interface_identity"]:
                raise RuntimeError("Color edit changed the World host interface")
            if player.wait(timeout=40) != 0:
                raise RuntimeError("World graph frame checks failed")
        finally:
            if player.poll() is None:
                player.kill()


def main(executable, worker, *arguments):
    with tempfile.TemporaryDirectory(prefix="world-") as directory:
        root = Path(directory)
        endpoint = (rf"\\.\pipe\ludus-world-{os.getpid()}" if sys.platform == "win32"
                    else str(root / "worker.sock"))
        with subprocess.Popen([worker, "--serve", endpoint]) as process:
            try:
                wait_for_endpoint(process, endpoint)
                exercise(root, endpoint, executable, *arguments)
            finally:
                process.terminate()


if __name__ == "__main__":
    main(*sys.argv[1:])

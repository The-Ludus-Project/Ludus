"""Stage the World player's host interface from the editable presentation template."""
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/python"))
from ludus_tools import render_graph


def stage(destination, profile):
    with tempfile.TemporaryDirectory(dir=destination.parent) as temporary:
        source = render_graph.new_workspace(Path(temporary) / "graph", renderer_static=True, profiles=(profile,))
        graph = json.loads(source.read_text())
        graph["version"] = 2
        # Use physical drawable pixels, including after a resize or display-scale change.
        for configuration in graph["configurations"]:
            configuration["nodes"].append({"id": "drawable", "kind": "OutputSize", "extent": "Viewport"})
            for node in configuration["nodes"]:
                if node["kind"] == "Target":
                    node["extent"] = "RenderSize"
                    configuration["edges"].append({"from": "drawable.size", "to": node["id"] + ".size"})
        source.write_text(json.dumps(graph, indent=2) + "\n")
        render_graph.compile_graph(source)
        for path in source.parent.rglob("*"):
            if path.is_file():
                target = destination / path.relative_to(source.parent)
                target.parent.mkdir(parents=True, exist_ok=True)
                data = path.read_bytes()
                if not target.exists() or target.read_bytes() != data:
                    target.write_bytes(data)


if __name__ == "__main__":
    stage(Path(sys.argv[1]), sys.argv[2])

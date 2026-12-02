"""Repeated instances for the Editor/CLI logical resource-use acceptance journey."""
import json
from pathlib import Path
import sys

from ludus_tools import render_graph as graph


def create(directory):
    path = graph.new_workspace(directory, output="offscreen", renderer_static=True,
                               profiles=("metal", "spirv"), template="tiled-vbuffer-nee")
    document = json.loads(path.read_text())
    config = document["configurations"][0]
    nodes, edges = config["nodes"], config["edges"]
    color = next(node for node in nodes if node["id"] == "color")
    lighting = next(node for node in nodes if node["id"] == "lighting")

    def connect(source, destination):
        edges.append({"from": source, "to": destination})

    def export(identity, source):
        nodes.append({"id": identity, "kind": "Export", "type": "ColorTexture"})
        connect(source, identity + ".texture")

    nodes.extend([dict(color, id="otherColor"), dict(lighting, id="otherLighting")])
    for edge in list(edges):
        if edge["to"].startswith("lighting."):
            connect("otherColor.texture" if edge["from"] == "color.texture" else edge["from"],
                    edge["to"].replace("lighting.", "otherLighting.", 1))
    connect("renderSize.size", "otherColor.size")
    export("otherOutput", "otherLighting.color")

    reader = {"version": 2, "id": "SampleLibrary", "default": "Default", "configurations": [{
        "id": "Default",
        "inputs": [{"id": port, "type": "ColorTexture"} for port in ("color", "destination")],
        "outputs": [{"id": "color", "type": "ColorTexture", "source": "sample.color", "required": True}],
        "nodes": [{"id": "sample", "kind": "Upscale", "algorithm": "bilinear"}],
        "edges": [{"from": "input." + port, "to": "sample." + port} for port in ("color", "destination")],
    }]}
    path.with_name("sample.lurender.json").write_bytes(graph.canonical_asset(reader))
    for instance in ("readerA", "readerB"):
        target = instance + "Color"
        nodes.extend([dict(color, id=target), {"id": instance, "kind": "Subgraph",
                                               "asset": "sample.lurender.json", "configuration": "Default"}])
        connect("renderSize.size", target + ".size")
        connect("lighting.visibility", instance + ".color")
        connect(target + ".texture", instance + ".destination")
        export(instance + "Output", instance + ".color")

    direct = dict(color, id="direct", extent=[64, 64], imported=True, initialized=True)
    nodes.append(direct)
    export("directOutput", "direct.texture")
    config["outputs"].append({"id": "directInterface", "type": "ColorTexture",
                              "source": "direct.texture", "required": True})
    path.write_bytes(graph.canonical_asset(document))
    return path


if __name__ == "__main__":
    create(Path(sys.argv[1]))

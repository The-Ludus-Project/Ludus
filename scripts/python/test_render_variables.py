"""Native-header fixture and project metadata acceptance at the RS1 boundary."""
import json
from pathlib import Path
import sys
import tempfile

from ludus_tools import render_graph_bindings as bindings, render_graph_scripts as scripts
from ludus_tools import render_variables as variables, render_variable_header
from test_render_graph_bindings import FIXTURE, WORLD, stage_project


def request(row, access):
    return {**{key: row[key] for key in ("id", "type", "scope", "unit")}, "access": access}


def stage(root):
    fixture = json.loads(FIXTURE.read_text())
    stage_project(root, fixture)
    bindings.save(root, json.dumps(fixture["bindings"]).encode())
    (root / "meter.luau").write_text("error('never run on open')")
    reader = fixture["scripts"]["attachments"][0]
    writer = dict(reader, id="producer", cadence="BeforeRender", ports=[])
    rows = [dict(id=f"v{i}", namespace="Meter", name=scope, scope=scope, type="Float32", unit="W",
                 bounds=[0, 10], default=1, readers=["gallery"], writer="producer")
            for i, scope in enumerate(variables.SCOPES)]
    rows[5]["default"] = None
    rows.append(dict(rows[3], id="v7", name="History", writer=None, carry={"from": "v5", "missing": "Keep"}))
    shape = {"array": {"record": [{"id": "axis", "type": {"vector": "Float64", "length": 2}},
                                 {"id": "id", "type": "UInt64"}, {"id": "done", "type": "Boolean"}]},
             "capacity": 2}
    code = dict(id="v8", namespace="Meter", name="Collection", scope="Target", type=shape, unit="",
                default=[{"axis": [0, -2.5], "id": 2**64 - 1, "done": True}], readers=["gallery"], writer="producer")
    source = root / "owner.cpp"
    source.write_text("#error never compile or execute providers\n// ludus-variable-v1 " + json.dumps(code) + "\n")
    # RV2: a derived World integral of watched sources, with a prior-version history read.
    integral = dict(id="w0", namespace="Aperture", name="Power", scope="Target", type="Float64", unit="W",
                    default=None, readers=["gallery"], writer="integral")
    history = dict(integral, id="w1", name="Previous power", default=0.0, readers=["integral"])
    derived = dict(writer, id="integral", cadence="InputsChanged", watch=[
        {"entity": "slit", "changes": ["Placement", "Topology"]},
        {"entity": "lamp", "component": "Light", "fields": ["Intensity", "Wavelength"]},
        {"collection": "AnyGeometry", "changes": ["Membership"]},
        {"setting": "samples"}])
    derived["bindings"] = [request(integral, "Write"), request(history, "Write"), request(history, "Previous")]
    reader["bindings"] = [request(row, "Read") for row in rows + [code, integral]]
    writer["bindings"] = [request(row, "Write") for row in rows + [code] if row["writer"]]
    return {"version": 2, "attachments": [reader, writer, derived], "variables": rows + [integral, history],
            "sources": [{"path": source.name, "variables": []}]}


def resolve(root):
    return scripts.resolve(root, "world", WORLD, configuration="Default")["scripts"]


def generate(path):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory) / "project"
        scripts.save(root, json.dumps(stage(root)).encode(), apply=True)
        path.write_text(render_variable_header.generate(resolve(root)), encoding="utf-8")


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] != "--generate":
        raise SystemExit("Pass --generate HEADER to emit the native test fixture.")
    generate(Path(sys.argv[2]))

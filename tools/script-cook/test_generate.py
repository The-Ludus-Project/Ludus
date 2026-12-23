"""Regressions for the manifest boundary and stale/modified cook admission."""
import copy
import json
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
GEN = runpy.run_path(str(ROOT / "tools/script-cook/generate.py"), run_name="generator")
TOOL = runpy.run_path(str(ROOT / "scripts/script-interaction"), run_name="tool")
EDITOR_COOK = runpy.run_path(str(ROOT / "scripts/python/ludus_tools/behavior_cook.py"))
DATA = json.loads((ROOT / "tools/script-interaction/interaction.json").read_text())


class ManifestTests(unittest.TestCase):
    def load(self, text):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "manifest.json"
            path.write_text(text)
            return GEN["load"](path)

    def test_duplicate_keys_ids_and_unknown_keys_rejected(self):
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            self.load('{"version":1,"version":1}')
        for mutation in (
            lambda d: d.update(typo=1),
            lambda d: d["schemas"]["State"].update(id=100),
            lambda d: d["schemas"]["State"]["fields"][1].update(id=1),
            lambda d: d["operation"].update(id=100),
        ):
            data = copy.deepcopy(DATA)
            mutation(data)
            with self.assertRaises(ValueError):
                self.load(json.dumps(data))

    def test_types_bounds_and_injection_rejected(self):
        for key, value in (("name", 'State";system("bad")'), ("type", "uint64"),
                           ("default", True), ("min", -1), ("max", 1 << 32)):
            data = copy.deepcopy(DATA)
            data["schemas"]["State"]["fields"][0][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.load(json.dumps(data))
        for key, value in (("phase", "Intent"), ("capability", "Everything"), ("effect", "DirectMutation")):
            data = copy.deepcopy(DATA)
            data["operation"][key] = value
            with self.assertRaises(ValueError):
                self.load(json.dumps(data))

    def test_generation_changes_definitions_bounds_and_operation_together(self):
        original = self.load(json.dumps(DATA))
        before = GEN["generate"](original, "a" * 64)
        changed = copy.deepcopy(original)
        changed["schemas"]["State"]["fields"][0]["max"] = 7
        changed["operation"]["id"] = 201
        after = GEN["generate"](changed, "b" * 64)
        self.assertNotEqual(before["contract.h"], after["contract.h"])
        self.assertIn("OPERATION_ID = 201", after["contract.h"])
        self.assertIn("value.Interactions <= 7", after["contract.h"])
        self.assertIn("Number(state, 3, { .Min = 0, .Max = 7 })", after["bindings.cpp"])
        self.assertIn("RequestDoorOpen", after["contract.d.luau"])
        self.assertIn("OPERATION_ID", after["bindings.cpp"])
        self.assertNotIn("RequestDoorOpen_ID", after["bindings.cpp"])

    def named_references(self):
        data = copy.deepcopy(DATA)
        data["schemas"]["Config"]["fields"] += [
            {"id": 2, "name": "Finish", "type": "AssetRef", "kind": "material", "default": "material/brass"},
            {"id": 3, "name": "Prop", "type": "AssetRef", "default": "mesh/handle"},
            {"id": 4, "name": "Home", "type": "WorldEntityRef", "default": "door/north"}]
        data["operation"]["arguments"][0]["type"] = "WorldEntityRef"
        return data

    def test_named_references_declare_types_and_bindings(self):
        output = GEN["generate"](self.load(json.dumps(self.named_references())), "a" * 64)
        for declaration in ("type AssetRef = string\n", "type MaterialAssetRef = string\n", "type WorldEntityRef = string\n",
                            "Finish: MaterialAssetRef,", "Prop: AssetRef,", "Home: WorldEntityRef,",
                            "RequestDoorOpen: (WorldEntityRef, number) -> CommandResult"):
            self.assertIn(declaration, output["contract.d.luau"])
        self.assertIn('const char* Finish = "material/brass";', output["contract.h"])
        self.assertIn("ResolveWorldEntity(const Transaction&", output["contract.h"])
        self.assertIn("lua_pushstring(state, txn.Configuration.Home);", output["bindings.cpp"])
        self.assertIn("const EntityRef target = NamedEntity(state, 1);", output["bindings.cpp"])
        plain = GEN["generate"](self.load(json.dumps(DATA)), "a" * 64)
        self.assertNotIn("AssetRef", "".join(plain.values()))
        self.assertNotIn("WorldEntity", "".join(plain.values()))
        self.assertNotIn("NAMED_TARGET", "".join(plain.values()))

    def test_named_references_are_closed_and_config_bound(self):
        reference = {"id": 9, "name": "Extra", "type": "WorldEntityRef", "default": "door/north"}
        for mutate, message in (
            (lambda d: d["schemas"]["State"]["fields"].append(reference), "only supported in Config"),
            (lambda d: d["schemas"]["Interact"]["fields"].append(reference), "only supported in Config"),
            (lambda d: d["schemas"]["Config"]["fields"][1].update(kind="sound"), "invalid asset kind"),
            (lambda d: d["schemas"]["Config"]["fields"][1].update(default='a"; system("bad'), "invalid reference default"),
            (lambda d: d["schemas"]["Config"]["fields"][3].pop("default"), "invalid reference default"),
            (lambda d: d["schemas"]["Config"]["fields"][3].update(kind="mesh"), "unknown or missing keys"),
            (lambda d: d["operation"]["arguments"][0].update(type="AssetRef"), "unsupported signature"),
        ):
            data = self.named_references()
            mutate(data)
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                self.load(json.dumps(data))

    def test_stale_and_modified_generated_inputs_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            cooked = work / "cooked"
            cooked.mkdir()
            (work / "host.json").write_text("{}")
            (cooked / "contract.h").write_text("checked")
            evidence = {"inputs": {"fixture": "current"}, "host": {},
                        "outputs": {"contract.h": TOOL["sha"](b"checked")}}
            (cooked / "evidence.json").write_text(json.dumps(evidence))
            variables = TOOL["verify"].__globals__
            with patch.dict(variables, WORK=work, inputs=lambda: {"fixture": "current"}, check_host=lambda: None):
                TOOL["verify"]()
                (cooked / "contract.h").write_text("modified")
                with self.assertRaisesRegex(RuntimeError, "Modified S1"):
                    TOOL["verify"]()
            with patch.dict(variables, WORK=work, inputs=lambda: {"fixture": "changed"}, check_host=lambda: None):
                with self.assertRaisesRegex(RuntimeError, "Stale S1"):
                    TOOL["verify"]()

    def test_references_cannot_be_persistent_state_in_this_slice(self):
        data = copy.deepcopy(DATA)
        data["schemas"]["State"]["fields"][0] = {"id": 1, "name": "Handle", "type": "EntityRef"}
        with self.assertRaisesRegex(ValueError, "references only supported in events"):
            self.load(json.dumps(data))


class EditorContractTests(unittest.TestCase):
    def test_hosted_binding_example_follows_generated_contract_identity(self):
        sample = ROOT / "examples/scripted-game/behaviors/contract.json"
        current = EDITOR_COOK["editor_definitions"](sample)
        self.assertIn("export type Api", current["definitions"])
        self.assertIn("RequestDoorOpen", current["definitions"])
        self.assertIn("behavior-s4.md", current["example"])
        with tempfile.TemporaryDirectory() as directory:
            candidate = Path(directory) / "contract.json"
            edited = json.loads(sample.read_text())
            edited["config"][0]["default"] += 1
            candidate.write_text(json.dumps(edited))
            regenerated = EDITOR_COOK["editor_definitions"](candidate)
        self.assertNotEqual(current["contract"], regenerated["contract"])
        self.assertEqual(regenerated["example"], "")
        self.assertNotIn("Binding example", regenerated["definitions"])

    def test_mapped_locations_remove_preamble_and_count_unicode_scalars(self):
        program = {"asset": "0000000000000101", "source": "encounter.luau",
                   "text": "--!strict\nlocal é = unknown\n", "authored": "draft"}
        diagnostic, = EDITOR_COOK["map_analyzer_errors"](
            b"0000000000000101.luau(24,12): TypeError: Unknown global\n", [program], 23)
        self.assertEqual(diagnostic, {"file": "encounter.luau", "source": "draft", "line": 2,
                                      "column": 11, "message": "TypeError: Unknown global"})


if __name__ == "__main__":
    unittest.main()

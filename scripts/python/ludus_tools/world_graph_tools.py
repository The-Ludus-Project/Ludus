"""Keep the selected World graph toolchain stable through Release archive publication."""
from __future__ import annotations

import os
from pathlib import Path

from . import render_graph_binding_cook as bound
from . import render_graph_bindings as bindings
from . import render_graph_build as build
from . import render_graph_scripts as scripts
from . import render_logic_cook, render_script_compiler
from .errors import ToolingError
from .release_model import DIGEST, fail, fields
from .render_graph_project import resolve_selected_tools


def verify_record(record):
    """Only portable content identities belong in a moved package."""
    fields(record, {"sdkStampSha256", "playerSha256", "helpersSha256", "stageHelperSha256",
                    "slangcSha256", "toolchainSha256"},
           {"recipesSha256", "spirvCrossSha256", "validatorSha256", "luslcSha256"}, "World graph tools")
    if any(not isinstance(value, str) or not DIGEST.fullmatch(value) for value in record.values()):
        fail("Invalid World graph tool identity. Package the World again.", "InvalidPackage")


class WorldGraphTools:
    """One player selection, one bound root. Engine Raster never requires shader tools."""

    def __init__(self, project, executable):
        self.project = project
        self.root = project.paths.project_dir.resolve()
        self.hash_file = build.ToolFileHashes()
        self.binding = self._document_digest(bindings)
        self.player = project.resolution.prefix / "share/Ludus/players" / executable
        self.behavior = project.resolution.prefix / "share/Ludus/behavior"
        self.script_sources = {}
        self.script_profile = None
        self.options = None
        self.record = None

    def _document_digest(self, document):
        path = self.root / document.FILE_NAME
        if path.is_symlink():
            fail(f"Use a regular project file for {document.FILE_NAME}.", "GraphUnavailable")
        return build.digest(build.read(path, document.MAX_BYTES)) if path.is_file() else None

    def __call__(self, manifest):
        """Resolve once, before RG1 starts lowering sources or invoking the host tools."""
        self.manifest = Path(manifest)
        self.options, _ = resolve_selected_tools(self.project, self.manifest)
        # Never pick up a Development compiler from LUDUS_LUSLC. Slang-only graphs
        # can still build with older SDKs that do not install the LUSL compiler.
        self.options["luslc"] = self.project.resolution.prefix / "bin/luslc"
        try:
            self.frozen, self.record = self._snapshot()
        except OSError as error:
            fail(f"Cannot read the selected graph tools ({error}). Repair the Release SDK and retry.", "MissingTools")
        return self.options

    def _profile_digest(self):
        return build.digest(build.read(self.behavior / "profile.json", render_script_compiler.MAX_PROFILE_BYTES))

    def script_compiler(self):
        """Resolve shipping bytecode tools only when a selected callback requires them."""
        self.script_profile = self._profile_digest()
        return render_script_compiler.make_provider(self.behavior, is_shipping=True)()

    def track_scripts(self, manifest):
        self.script_sources = manifest["scripts"]

    def _scripts_unchanged(self):
        if self.script_profile is not None:
            render_script_compiler.find_tools(self.behavior)
            if self._profile_digest() != self.script_profile:
                return False
        return all(render_logic_cook.source_digest(self.root, path) == digest
                   for path, digest in self.script_sources.items())

    def _snapshot(self):
        options = self.options
        helper = options["helper"]
        # The installed helper layout is flat. Include recipe sources and headers beyond
        # RG1's compiler scripts, but never the interpreter's __pycache__ directory.
        helpers = {path.name: self.hash_file(path) for path in helper.iterdir() if path.is_file()}
        luslc = options["luslc"]
        hashes, paths = build.tool_identity(
            helper, options["compiler"], options.get("validator"), options.get("spirv_cross"),
            worker_socket=os.environ.get("LUDUS_SHADER_WORKER_SOCKET"),
            luslc=luslc if luslc.is_file() else None,
            dxc=options.get("dxc"), hash_file=self.hash_file)
        record = {"sdkStampSha256": self.project.resolution.stamp, "playerSha256": self.hash_file(self.player),
                  "helpersSha256": build.identity(helpers), "stageHelperSha256": hashes["helper/compile_graph_stage.py"],
                  "slangcSha256": hashes["tool/slangc"], "toolchainSha256": build.identity(hashes)}
        if "recipes.json" in helpers:
            record["recipesSha256"] = helpers["recipes.json"]
        for name, key in (("spirv-cross", "spirvCrossSha256"), ("spirv-val", "validatorSha256"),
                          ("luslc", "luslcSha256")):
            if "tool/" + name in hashes:
                record[key] = hashes["tool/" + name]
        sources = bound.snapshot_sources(self.manifest.parent)
        sidecar = self._document_digest(scripts)
        return (sources, sidecar, paths), record

    def verify(self):
        """RG1 checks its own publication. Signing and archive verification happen later."""
        try:
            if self.binding == self._document_digest(bindings):
                if self.options is None:
                    return
                self.options["cancel"]()
                if self._scripts_unchanged() and self._snapshot() == (self.frozen, self.record):
                    return
        except (OSError, ToolingError) as error:
            fail(f"Cannot recheck the World graph inputs ({error}). Restore the selected Release SDK and "
                 "package again.", "Conflict")
        fail("World graph sources, SDK helpers or shader tools changed during packaging. Save the project "
             "and package again.", "Conflict")

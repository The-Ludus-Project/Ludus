"""Change a project's recorded target platforms and keep its generated CI in step.

``ludus project platforms`` and the Editor's Project Settings share this
operation. ``ludus.platforms.json`` (``target_platforms``) records the choice. When
``.github/workflows/ci.yml`` is unedited generator output
(``ci_setup.is_unmodified_workflow``, the check ``ci init --refresh`` uses), it is
regenerated for the new platforms. An edited workflow is the user's: it is never
rewritten, and the result says which jobs to add or delete by hand. Job
selection stays here; ``ci_setup`` and ``workflow_steps`` own the job contents,
so a change to how jobs acquire an SDK needs no change here.
"""
from __future__ import annotations

import os
import re
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional, Sequence

from . import descriptor, operations, workflow_steps
from .errors import INVALID_PROJECT, ToolingError
from .target_platforms import PLATFORMS_RELPATH, order_platforms, read_recorded_platforms, serialize_platforms

_VARIABLE_RE = re.compile(r"\bvars\.([A-Z][A-Z0-9_]*)")

# What a workflow on disk is, relative to the generator.
WORKFLOW_ABSENT = "absent"
WORKFLOW_GENERATED = "generated"
WORKFLOW_EDITED = "edited"


@dataclass
class PlatformChange:
    """The outcome of ``set_platforms``.

    ``workflow`` is ``absent``, ``generated`` (rewritten, or already matching)
    or ``edited`` (left unchanged; ``instructions`` say what to change by hand).
    """

    platforms: list[str]
    previous: list[str]
    recorded_changed: bool
    workflow: str
    workflow_changed: bool = False
    # The rewrite also adopted the current generator's steps, as ``ci init --refresh`` would.
    workflow_refreshed: bool = False
    new_variables: list[str] = field(default_factory=list)
    retired_variables: list[str] = field(default_factory=list)
    instructions: str = ""

    def to_json(self) -> dict:
        return {
            "platforms": self.platforms,
            "previous": self.previous,
            "recorded_changed": self.recorded_changed,
            "workflow": self.workflow,
            "workflow_changed": self.workflow_changed,
            "workflow_refreshed": self.workflow_refreshed,
            "new_variables": self.new_variables,
            "retired_variables": self.retired_variables,
            "instructions": self.instructions,
        }

    def summary(self) -> str:
        """Return a human summary: what changed, then any manual step."""
        names = ", ".join(self.platforms)
        lines = [f"Target platforms: {names}" + ("" if self.recorded_changed else " (unchanged)")]
        if self.workflow == WORKFLOW_ABSENT:
            lines.append("No CI workflow: `ludus project ci init` builds these platforms when you add one.")
        elif self.workflow == WORKFLOW_GENERATED:
            if self.workflow_changed:
                lines.append(f"Updated {_workflow_relpath()} to build {names}.")
            elif self.instructions == "":
                lines.append(f"{_workflow_relpath()} already builds {names}.")
            if self.workflow_refreshed:
                lines.append("The rewrite also brings the unedited workflow up to the current generated steps, "
                             "as `ludus project ci init --refresh` does; review the diff before you commit it.")
            if self.new_variables:
                retired = ""
                if self.retired_variables:
                    retired = (" in place of " + ", ".join(self.retired_variables)
                               + "; if you set those on GitHub, set the new names instead")
                lines.append("The workflow now reads these optional repository variables for a prebuilt SDK: "
                             + ", ".join(self.new_variables) + retired + ".")
        if self.instructions:
            lines.append(self.instructions)
        return "\n".join(lines)


def _workflow_relpath() -> str:
    from .ci_setup import WORKFLOW_RELPATH
    return WORKFLOW_RELPATH


def recorded_platforms(project_dir: Path, model: descriptor.Descriptor) -> list[str]:
    """Return the project's recorded platforms, or the preset's platform for a project that records none."""
    recorded = read_recorded_platforms(project_dir)
    if recorded is not None:
        return recorded
    from .ci_setup import platform_for_preset
    return [platform_for_preset(model.preset)]


def _ci_flavor(preset: str) -> str:
    from .native import PRESET_FLAVOR
    return PRESET_FLAVOR[preset]


def _job_text(platform: str, flavor: str) -> str:
    """Return one platform's job as it appears in a multi-platform generated workflow."""
    from .ci_setup import workflow_text

    other = next(candidate for candidate in workflow_steps.HOSTED_PLATFORMS if candidate != platform)
    text = workflow_text(platform, other, preset=f"linux-clang-{flavor.lower()}")
    body = text.split("jobs:\n", 1)[1]
    marker = f"  build-and-test-{other}:\n"
    start = body.index(f"  build-and-test-{platform}:\n")
    end = body.index(marker) if body.index(marker) > start else len(body)
    return body[start:end]


def _manual_instructions(added: Sequence[str], removed: Sequence[str], flavor: str) -> str:
    relpath = _workflow_relpath()
    lines = [f"{relpath} has been edited, so Ludus left it unchanged. Update it by hand:"]
    for platform in removed:
        lines.append(f"- Delete the job that runs on `{workflow_steps.runner_for(platform)}` "
                     f"(generated as `build-and-test` or `build-and-test-{platform}`).")
    for platform in added:
        lines.append(f"- Add this job under `jobs:` to build {platform}:")
        lines.append("")
        lines.append(_job_text(platform, flavor).rstrip("\n"))
        lines.append("")
    lines.append(f"Or delete {relpath} and run `ludus project ci init <project> --tools-ref <commit>` "
                 "to generate it again for the recorded platforms.")
    return "\n".join(lines)


def _replace(path: Path, data: bytes) -> None:
    """Write ``data`` beside ``path`` and rename it into place."""
    handle, temporary = tempfile.mkstemp(prefix="." + path.name + ".", dir=path.parent)
    try:
        with os.fdopen(handle, "wb") as output:
            output.write(data)
        os.replace(temporary, path)
    except BaseException:
        Path(temporary).unlink(missing_ok=True)
        raise


def set_platforms(project: Path, platforms: Sequence[str]) -> PlatformChange:
    """Record ``platforms`` in ``ludus.platforms.json`` and regenerate a still-generated CI workflow.

    Fails with ``InvalidProject`` for an unknown or empty platform list, a
    project that is not a saved version-2 CMake project, a
    ``ludus.platforms.json`` that is not a regular file, or a generated
    workflow asked to build a platform hosted runners cannot provision. An
    invalid record's contents are replaced by ``platforms``. Failure leaves both files unchanged; the
    workflow is rewritten only when it equals generator output.
    """
    from .ci_setup import WORKFLOW_RELPATH, is_unmodified_workflow, select_platforms, workflow_text

    if len(platforms) == 0:
        raise ToolingError(INVALID_PROJECT, "choose at least one target platform")
    requested = order_platforms(platforms)
    paths = operations.locate_project(project)
    root = paths.project_dir.resolve()
    model = descriptor.parse_descriptor_file(paths.descriptor_path)
    if model.version != 2 or model.provider != "cmake" or model.engine is None:
        raise ToolingError(INVALID_PROJECT, "target platforms require a saved version-2 CMake project")
    platforms_path = root / PLATFORMS_RELPATH
    original: Optional[bytes] = None
    try:
        recorded = read_recorded_platforms(root)
    except ToolingError:
        # An explicit choice replaces an invalid record: it is the repair the error offers.
        if platforms_path.is_symlink() or platforms_path.is_file() is False:
            raise
        recorded = None
        original = platforms_path.read_bytes()
    if recorded is not None:
        original = platforms_path.read_bytes()
    if recorded is not None:
        previous = recorded
    else:
        from .ci_setup import platform_for_preset
        previous = [platform_for_preset(model.preset)]

    workflow_path = root / WORKFLOW_RELPATH
    state = WORKFLOW_ABSENT
    old_text = ""
    new_text: Optional[str] = None
    is_refreshed = False
    instructions = ""
    if workflow_path.is_symlink() or workflow_path.exists():
        try:
            old_text = workflow_path.read_text(encoding="utf-8") if workflow_path.is_file() else ""
        except (OSError, UnicodeDecodeError):
            old_text = ""
        if workflow_path.is_symlink() is False and is_unmodified_workflow(old_text) is True:
            state = WORKFLOW_GENERATED
            # Refuse before writing anything when a requested platform has no hosted toolchain.
            select_platforms(requested)
            # Generate as `ci init --refresh` does: the descriptor's preset picks the flavor.
            regenerated = workflow_text(*requested, preset=model.preset)
            if requested != previous and regenerated != old_text:
                new_text = regenerated
                try:
                    is_refreshed = workflow_text(*previous, preset=model.preset) != old_text
                except ToolingError:
                    is_refreshed = True
            elif regenerated != old_text:
                instructions = (f"{WORKFLOW_RELPATH} is unedited but is not what this Ludus generates for "
                                f"{', '.join(requested)}; `ludus project ci init {project} --tools-ref <commit in "
                                f"{workflow_steps.TOOLS_REVISION_RELPATH}> --refresh` replaces it.")
        else:
            state = WORKFLOW_EDITED
            flavor = _ci_flavor(model.preset)
            added = [platform for platform in requested if platform not in previous]
            removed = [platform for platform in previous if platform not in requested]
            unavailable = [platform for platform in added if platform not in workflow_steps.HOSTED_PLATFORMS]
            if unavailable:
                workflow_steps.require_hosted_toolchain(unavailable[0])
            if added or removed:
                instructions = _manual_instructions(added, removed, flavor)

    platforms_text = serialize_platforms(requested).encode("utf-8")
    recorded_changed = platforms_text != original
    old_variables = set(_VARIABLE_RE.findall(old_text))
    new_variables: list[str] = []
    retired_variables: list[str] = []
    if new_text is not None:
        current_variables = set(_VARIABLE_RE.findall(new_text))
        new_variables = sorted(current_variables - old_variables)
        retired_variables = sorted(old_variables - current_variables)

    if new_text is not None:
        _replace(workflow_path, new_text.encode("utf-8"))
    if recorded_changed:
        try:
            _replace(platforms_path, platforms_text)
        except BaseException:
            if new_text is not None:
                _replace(workflow_path, old_text.encode("utf-8"))
            raise
    return PlatformChange(platforms=requested, previous=previous, recorded_changed=recorded_changed,
                          workflow=state, workflow_changed=new_text is not None,
                          workflow_refreshed=new_text is not None and is_refreshed, new_variables=new_variables,
                          retired_variables=retired_variables, instructions=instructions)


def change_platforms(project: Path, *, add: Sequence[str] = (), remove: Sequence[str] = ()) -> PlatformChange:
    """Add and remove platforms relative to the recorded list, then apply ``set_platforms``."""
    paths = operations.locate_project(project)
    model = descriptor.parse_descriptor_file(paths.descriptor_path)
    current = (recorded_platforms(paths.project_dir, model)
               if model.version == 2 and model.provider == "cmake" else [])
    order_platforms([*add, *remove])
    selected = [platform for platform in (*current, *add) if platform not in remove]
    if len(selected) == 0:
        raise ToolingError(INVALID_PROJECT, "a project keeps at least one target platform; add another before "
                                            "removing " + ", ".join(remove))
    return set_platforms(project, selected)

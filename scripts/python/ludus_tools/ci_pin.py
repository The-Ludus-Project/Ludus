"""Move a project's CI pin to another Ludus revision.

Generated CI and release workflows build against the Ludus commit in
``config/ludus-tools-revision.txt``. When a project moves to a newer engine,
for example with the Editor's **Use this editor's engine**, its CI must move
too, or CI keeps building the old engine. ``ludus project ci pin`` and the
Editor's follow-up offer share this operation:

- ``plan_ci_pin`` reads the project and reports which files a move would change
  (read-only, no network).
- ``check_publication`` reads the ``sdk-<commit>`` release manifest that
  ``published_sdk`` describes. It says whether CI will install published SDKs
  or build the SDK from source; a commit without published SDKs is a warning,
  not a refusal.
- ``pin_ci`` writes the pin and, with ``refresh``, regenerates an unedited
  generated workflow (``ci_setup.is_unmodified_workflow``). An edited workflow
  is never rewritten: with ``refresh`` it is a ``Conflict`` that changes nothing
  and names the manual adoption steps.
- A project may also check the engine it builds against during configuration,
  either with the SDK's ``ludus_check_engine_pin()``, which reads the pin file,
  or with a check that spells the pinned commit. ``pin_ci`` rewrites that
  commit in the project's CMake files (``REVISION_CHECK_PATTERNS``) too, so a
  local configure keeps agreeing with CI; the plan lists each such file.

See docs/development/project-sdk-workflow.md#update-a-project-to-a-new-engine-revision.
"""
from __future__ import annotations

import json
import re
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Optional

from . import descriptor, operations, published_sdk, workflow_steps
from .errors import CONFLICT, INVALID_PROJECT, ToolingError
from .project_platforms import WORKFLOW_ABSENT, WORKFLOW_EDITED, WORKFLOW_GENERATED, _replace, recorded_platforms

# What ``check_publication`` found for the pinned commit.
PUBLICATION_PUBLISHED = "published"      # A valid manifest; ``variants`` lists the archives it names.
PUBLICATION_UNPUBLISHED = "unpublished"  # No release: not a promoted main commit, or not published yet.
PUBLICATION_UNREACHABLE = "unreachable"  # The release could not be read; CI decides on its own run.
PUBLICATION_INVALID = "invalid"          # A manifest generated CI would refuse, failing the job.
PUBLICATION_NOT_CHECKED = "not_checked"

# The project's CMake files that may check its engine revision during configuration.
REVISION_CHECK_PATTERNS = ("CMakeLists.txt", "cmake/*.cmake")
# A larger CMake file is not read for a revision check.
MAX_REVISION_CHECK_FILE_BYTES = 1024 * 1024
# The SDK's CMake helper that compares the selected engine with the pin (LudusConfig.cmake.in).
ENGINE_PIN_CHECK_COMMAND = "ludus_check_engine_pin"
_FULL_COMMIT = re.compile(r"[0-9a-f]{40}")

# Seconds to wait for the release manifest before reporting it unreachable.
MANIFEST_TIMEOUT_SECONDS = 20
ADOPTION_GUIDE = "docs/development/project-sdk-workflow.md#adopt-the-current-generated-workflow"

# Reads a URL and returns at most ``limit`` + 1 bytes; raises ``urllib.error.HTTPError`` for a missing release.
ManifestReader = Callable[[str, int], bytes]


def _read_url(url: str, limit: int) -> bytes:
    with urllib.request.urlopen(url, timeout=MANIFEST_TIMEOUT_SECONDS) as response:  # noqa: S310 - fixed HTTPS URL
        return response.read(limit + 1)


@dataclass
class Publication:
    """Whether Ludus published SDKs for a commit, and which of a project's CI jobs can use them."""

    state: str
    url: str
    # (platform, flavor) pairs the manifest names.
    variants: list[tuple[str, str]] = field(default_factory=list)
    detail: str = ""

    def to_json(self) -> dict:
        return {"state": self.state, "url": self.url,
                "variants": [{"platform": platform, "flavor": flavor} for platform, flavor in self.variants],
                "detail": self.detail}

    def describe(self, commit: str, platforms: list[str], flavor: str) -> list[str]:
        """Return report lines for CI jobs that build ``flavor`` on ``platforms``."""
        short = commit[:8]
        source_build = (f"CI checks out {commit} from github.com/{published_sdk.PUBLISHING_REPOSITORY}, so it "
                        f"must be pushed there.")
        if self.state == PUBLICATION_NOT_CHECKED:
            return [f"Publication not checked: if {short} has no published SDK, CI builds the SDK from source."]
        if self.state == PUBLICATION_UNPUBLISHED:
            return [f"Warning: {short} has no published Ludus SDK release ({published_sdk.tag_for(commit)}). It is "
                    f"not a promoted main commit yet, or its SDKs are not published yet, so CI builds the SDK "
                    f"from source, which takes most of an hour per job. {source_build} Pin a promoted main commit "
                    f"to install published SDKs instead."]
        if self.state == PUBLICATION_UNREACHABLE:
            return [f"Warning: could not read {self.url} ({self.detail}). If {short} has no published SDK, CI "
                    f"builds the SDK from source."]
        if self.state == PUBLICATION_INVALID:
            return [f"Warning: {self.url} is not a valid {published_sdk.SCHEMA} manifest for {short} "
                    f"({self.detail}). Generated CI fails the job rather than install it; pin another promoted "
                    f"main commit."]
        available = [platform for platform in platforms if (platform, flavor) in self.variants]
        missing = [platform for platform in platforms if platform not in available]
        lines = [f"{short} is a promoted main commit with published Ludus SDKs."]
        if available:
            lines.append(f"CI installs the published {flavor} SDK for {', '.join(available)}.")
        if missing:
            reason = ("Ludus publishes no Debug SDKs" if flavor not in published_sdk.FLAVORS
                      else "the release has no such archive")
            lines.append(f"Warning: no published {flavor} SDK for {', '.join(missing)} ({reason}); "
                         f"{'that job builds' if len(missing) == 1 else 'those jobs build'} the SDK from source.")
        return lines


def check_publication(commit: str, *, reader: Optional[ManifestReader] = None) -> Publication:
    """Read the published-SDK manifest for ``commit``; never raises for network or manifest problems."""
    url = published_sdk.download_url(commit, published_sdk.MANIFEST_NAME)
    read = reader or _read_url
    try:
        data = read(url, published_sdk.MAX_MANIFEST_BYTES)
    except urllib.error.HTTPError as error:
        if error.code == 404:
            return Publication(PUBLICATION_UNPUBLISHED, url)
        return Publication(PUBLICATION_UNREACHABLE, url, detail=f"HTTP {error.code}")
    except (urllib.error.URLError, OSError, ValueError) as error:
        return Publication(PUBLICATION_UNREACHABLE, url, detail=str(getattr(error, "reason", error)))
    if len(data) > published_sdk.MAX_MANIFEST_BYTES:
        return Publication(PUBLICATION_INVALID, url, detail=f"larger than {published_sdk.MAX_MANIFEST_BYTES} bytes")
    try:
        manifest = json.loads(data)
    except (UnicodeDecodeError, ValueError):
        return Publication(PUBLICATION_INVALID, url, detail="not JSON")
    if isinstance(manifest, dict) is False or manifest.get("schema") != published_sdk.SCHEMA:
        return Publication(PUBLICATION_INVALID, url, detail="unexpected schema")
    if manifest.get("commit") != commit:
        return Publication(PUBLICATION_INVALID, url, detail="it names another commit")
    archives = manifest.get("archives")
    if isinstance(archives, list) is False:
        return Publication(PUBLICATION_INVALID, url, detail="no archive list")
    variants = sorted({(entry.get("platform"), entry.get("flavor")) for entry in archives
                       if isinstance(entry, dict) and isinstance(entry.get("platform"), str)
                       and isinstance(entry.get("flavor"), str)})
    return Publication(PUBLICATION_PUBLISHED, url, variants=variants)


@dataclass
class CiPinPlan:
    """What moving a project's CI pin to ``tools_ref`` changes. Read-only; see ``plan_ci_pin``."""

    tools_ref: str
    previous: str               # The pinned commit before the move; "" when there is no pin file.
    workflow: str               # ``absent``, ``generated`` (unedited generator output) or ``edited``.
    refresh: bool               # Whether the move regenerates the workflow.
    files: list[str]            # Project-relative files the move writes, in write order.
    platforms: list[str]        # The platforms generated CI builds.
    flavor: str                 # The SDK flavor generated CI installs.
    # An unedited workflow that differs from the current generator's output.
    is_workflow_stale: bool = False
    # The regenerated workflow text when ``refresh`` is set.
    workflow_text: Optional[str] = field(default=None, repr=False)
    # Project CMake files whose engine revision check spells ``previous``; the move rewrites it.
    revision_checks: list[str] = field(default_factory=list)

    @property
    def is_needed(self) -> bool:
        return len(self.files) > 0

    def to_json(self) -> dict:
        return {"tools_ref": self.tools_ref, "previous": self.previous, "workflow": self.workflow,
                "refresh": self.refresh, "files": self.files, "platforms": self.platforms, "flavor": self.flavor}

    def describe(self) -> str:
        """Return what the move changes, for a confirmation prompt."""
        short = self.tools_ref[:8]
        if self.is_needed is False:
            return f"CI already builds Ludus {short}, and its workflow is current."
        if self.previous:
            lines = [f"CI builds Ludus {self.previous[:8]}. Moving it to {short} changes:"]
        else:
            lines = [f"The project has no CI pin yet. Pinning Ludus {short} changes:"]
        lines += [f"- {relpath} (its engine revision check names {self.previous[:8]})"
                  if relpath in self.revision_checks else f"- {relpath}" for relpath in self.files]
        if self.workflow == WORKFLOW_EDITED:
            lines.append(f"{_workflow()} has been edited, so it is left unchanged. If it lacks the published-SDK "
                         f"steps, adopt them by hand ({ADOPTION_GUIDE}).")
        elif self.workflow == WORKFLOW_ABSENT:
            lines.append(f"The project has no {_workflow()}; the pin is shared with its release workflow.")
        return "\n".join(lines)


@dataclass
class CiPinChange:
    """The outcome of ``pin_ci``."""

    plan: CiPinPlan
    publication: Publication
    files: list[str]

    def to_json(self) -> dict:
        return {"plan": self.plan.to_json(), "publication": self.publication.to_json(), "files": self.files}

    def summary(self) -> str:
        """Return a human summary: what changed, the SDK source CI will use, then any manual step."""
        plan = self.plan
        short = plan.tools_ref[:8]
        if self.files:
            lines = [f"Moved the CI pin to Ludus {short}: " + ", ".join(self.files) + "."]
        else:
            lines = [f"CI already builds Ludus {short}; nothing changed."]
        lines += self.publication.describe(plan.tools_ref, plan.platforms, plan.flavor)
        if plan.workflow == WORKFLOW_EDITED:
            lines.append(f"{_workflow()} has been edited and was left unchanged; it builds the new pin if it still "
                         f"reads {workflow_steps.TOOLS_REVISION_RELPATH}. To install published SDKs, adopt the "
                         f"current generated steps by hand ({ADOPTION_GUIDE}).")
        elif plan.workflow == WORKFLOW_GENERATED and plan.refresh is False and plan.is_workflow_stale is True:
            lines.append(f"{_workflow()} is unedited but older than this Ludus's generator; rerun with --refresh "
                         f"to adopt the current generated workflow.")
        if self.files:
            lines.append("Review and commit the changed files; CI uses the new pin after you push.")
        return "\n".join(lines)


def _workflow() -> str:
    from .ci_setup import WORKFLOW_RELPATH
    return WORKFLOW_RELPATH


def _read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        return ""


def _revision_check_files(root: Path) -> list[Path]:
    """Return the project's regular CMake files that may hold an engine revision check, in a stable order."""
    found: list[Path] = []
    for pattern in REVISION_CHECK_PATTERNS:
        for path in sorted(root.glob(pattern)):
            try:
                if path.is_symlink() or path.is_file() is False or path.stat().st_size > MAX_REVISION_CHECK_FILE_BYTES:
                    continue
            except OSError:
                continue
            found.append(path)
    return found


def find_revision_checks(root: Path, previous: str) -> list[str]:
    """Return the project-relative CMake files that spell the pinned commit ``previous``."""
    if _FULL_COMMIT.fullmatch(previous) is None:
        return []
    return [path.relative_to(root).as_posix() for path in _revision_check_files(root) if previous in _read_text(path)]


def checks_engine_pin(project_dir: Path, previous: str) -> bool:
    """Return whether the project's configuration compares its engine with the CI pin ``previous``.

    True when a project CMake file calls ``ludus_check_engine_pin`` or spells
    the pinned commit. Such a project fails to configure with any other engine
    until the pin moves too. Reads files only.
    """
    root = Path(project_dir).resolve()
    if find_revision_checks(root, previous):
        return True
    return any(ENGINE_PIN_CHECK_COMMAND in _read_text(path) for path in _revision_check_files(root))


def plan_ci_pin(project: Path, tools_ref: Optional[str], *, refresh: bool = False) -> CiPinPlan:
    """Return what ``pin_ci`` would change; reads files only.

    Fails with ``InvalidProject`` for an invalid commit, a project that is not a
    saved version-2 CMake project, or a project with neither a CI pin nor a
    workflow (``ludus project ci init`` adds them). Fails with ``Conflict`` for
    a pin that is not a regular file, and, with ``refresh``, for an edited
    workflow.
    """
    from .ci_setup import WORKFLOW_RELPATH, is_unmodified_workflow, require_tools_ref, workflow_text
    from .native import PRESET_FLAVOR

    tools_ref = require_tools_ref(tools_ref)
    paths = operations.locate_project(project)
    root = paths.project_dir.resolve()
    model = descriptor.parse_descriptor_file(paths.descriptor_path)
    if model.version != 2 or model.provider != "cmake" or model.engine is None:
        raise ToolingError(INVALID_PROJECT, "moving the CI pin requires a saved version-2 CMake project")
    pin_path = root / workflow_steps.TOOLS_REVISION_RELPATH
    workflow_path = root / WORKFLOW_RELPATH
    has_pin = pin_path.is_symlink() or pin_path.exists()
    has_workflow = workflow_path.is_symlink() or workflow_path.exists()
    if has_pin is False and has_workflow is False:
        raise ToolingError(INVALID_PROJECT, f"the project has no CI pin ({workflow_steps.TOOLS_REVISION_RELPATH}) "
                                            f"or workflow; add them with `ludus project ci init {project} "
                                            f"--tools-ref {tools_ref}`")
    if has_pin and (pin_path.is_symlink() or pin_path.is_file() is False):
        raise ToolingError(CONFLICT, f"{workflow_steps.TOOLS_REVISION_RELPATH} is not a regular file; replace it "
                                     f"with a file that holds the 40-character Ludus commit")
    previous = _read_text(pin_path).strip() if has_pin else ""

    platforms = recorded_platforms(root, model)
    flavor = PRESET_FLAVOR.get(model.preset, "")
    state = WORKFLOW_ABSENT
    regenerated: Optional[str] = None
    stale = False
    if has_workflow:
        old_text = "" if workflow_path.is_symlink() else _read_text(workflow_path)
        if workflow_path.is_symlink() is False and is_unmodified_workflow(old_text):
            state = WORKFLOW_GENERATED
            try:
                current: Optional[str] = workflow_text(*platforms, preset=model.preset)
            except ToolingError:
                # The recorded platforms or preset have no generated workflow; only a refresh needs one.
                if refresh:
                    raise
                current = None
            stale = current is not None and current != old_text
            if refresh and stale:
                regenerated = current
        else:
            state = WORKFLOW_EDITED
            if refresh:
                raise ToolingError(
                    CONFLICT,
                    f"{WORKFLOW_RELPATH} has been edited or was not generated by `ludus project ci init`; --refresh "
                    f"never replaces it, and nothing was changed. Rerun without --refresh to move only the pin, "
                    f"then adopt the current generated steps by hand: generate a workflow in a scratch project "
                    f"and copy Choose the Ludus SDK source, Restore the pinned LLVM archive, Install the pinned "
                    f"LLVM and Install the published SDK steps ({ADOPTION_GUIDE})")
    files = []
    revision_checks: list[str] = []
    if previous != tools_ref:
        files.append(workflow_steps.TOOLS_REVISION_RELPATH)
        revision_checks = find_revision_checks(root, previous)
        files += revision_checks
    if regenerated is not None:
        files.append(WORKFLOW_RELPATH)
    return CiPinPlan(tools_ref=tools_ref, previous=previous, workflow=state, refresh=regenerated is not None,
                     files=files, platforms=platforms, flavor=flavor, is_workflow_stale=stale,
                     workflow_text=regenerated, revision_checks=revision_checks)


def pin_ci(project: Path, tools_ref: Optional[str], *, refresh: bool = False,
           check: bool = True, reader: Optional[ManifestReader] = None,
           expected_files: Optional[list[str]] = None) -> CiPinChange:
    """Move the project's CI pin to ``tools_ref`` and report which SDK source CI will use.

    With ``refresh``, an unedited generated workflow is regenerated by the
    current generator, as ``ludus project ci init --refresh`` does. Fails as
    ``plan_ci_pin`` does, before writing anything. ``check`` reads the
    published-SDK manifest (``check_publication``); a commit without one is
    reported, never refused. ``expected_files`` (from an earlier plan the user
    confirmed) makes any other set of changes a ``Conflict``. A failed write
    restores the files already written.
    """
    plan = plan_ci_pin(project, tools_ref, refresh=refresh)
    if expected_files is not None and list(expected_files) != plan.files:
        raise ToolingError(CONFLICT, "the project's CI files changed after the move was confirmed; nothing was "
                                     "changed. Review the new offer and confirm it again")
    publication = check_publication(plan.tools_ref, reader=reader) if check else \
        Publication(PUBLICATION_NOT_CHECKED, published_sdk.download_url(plan.tools_ref, published_sdk.MANIFEST_NAME))
    root = operations.locate_project(project).project_dir.resolve()
    written: list[tuple[Path, Optional[bytes]]] = []
    try:
        for relpath in plan.files:
            path = root / relpath
            original = path.read_bytes() if path.exists() else None
            if relpath == workflow_steps.TOOLS_REVISION_RELPATH:
                content = plan.tools_ref + "\n"
            elif relpath in plan.revision_checks:
                content = (original or b"").decode("utf-8").replace(plan.previous, plan.tools_ref)
            else:
                content = plan.workflow_text or ""
            path.parent.mkdir(parents=True, exist_ok=True)
            _replace(path, content.encode("utf-8"))
            written.append((path, original))
    except BaseException:
        for path, original in reversed(written):
            if original is None:
                path.unlink(missing_ok=True)
            else:
                _replace(path, original)
        raise
    return CiPinChange(plan=plan, publication=publication, files=list(plan.files))


def offer_ci_pin(project: Path, tools_ref: str) -> Optional[CiPinPlan]:
    """Return the CI pin move to offer after the project's engine moved to ``tools_ref``, or ``None``.

    The Editor asks this after a repair moves the project to this editor's
    engine (**Use this editor's engine** or Automatic repair), and after such a
    repair fails to configure a project that ``checks_engine_pin``. An unedited
    generated workflow is regenerated with the pin; an edited one is left
    unchanged. ``None`` means nothing to offer: the project has no CI pin or
    workflow, it already pins ``tools_ref`` with a current workflow, or its CI
    files cannot be read. Never raises and never writes.
    """
    for refresh in (True, False):
        try:
            plan = plan_ci_pin(project, tools_ref, refresh=refresh)
        except ToolingError as error:
            if refresh is True and error.code == CONFLICT:
                continue  # An edited workflow: offer to move only the pin.
            return None
        return plan if plan.is_needed else None
    return None

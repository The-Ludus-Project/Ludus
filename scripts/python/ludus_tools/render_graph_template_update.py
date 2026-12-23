"""Explicit, conservative upgrades of copied template shaders; authored edits are preserved."""
from pathlib import Path
import hashlib
import os
import tempfile

from . import render_graph_build as build
from . import render_graph_templates as templates

# Original initial RIS source shipped before batched emitter selection. Exact bytes,
# rather than a filename or callback-name heuristic, establish an unedited template.
RESTIR_INITIAL_V1_SHA256 = '9e731a473fb2ff1a140b44b10c857732237040a1a67000b577204c42bc5a8d87'
RESTIR_INITIAL_V2_SHA256 = 'c97c82bf0242b341fae9438e843b109cbb17b263b26a3fd3d3695a252a940ae6'
# The LUSL callback shipped before its branch body gained braces.
RESTIR_INITIAL_V3_SHA256 = 'feaf8f7677bb18451a0df6802612655e960a22d7b96784e5ad4b14fad1465ef4'
RESTIR_SHIPPED_INITIAL_SHA256 = (RESTIR_INITIAL_V1_SHA256, RESTIR_INITIAL_V2_SHA256, RESTIR_INITIAL_V3_SHA256)
RESTIR_ALIAS_HELPER = 'initial_emitter_sampling.luslh'
# Exact alias helper revisions before and after the scene sampling API rename.
RESTIR_ALIAS_HELPER_SHA256 = (
    'b318afa75c31290067fa47808407c49b59e463b9387b217ddbe2dc407656dac1',
    'ff5ca1ddff32a77054993370aa51fc835a7e899b4d575d555931b2ebaa10efb2',
)
RESTIR_INITIAL_RESERVOIR = 'initial_reservoir.luslh'
# The initial reservoir helper shipped before the initial candidate proposal binding.
RESTIR_INITIAL_RESERVOIR_SHA256 = ('00a651e9d7b1441f2a473e5c55fe741caf7cdacd6f7207e9c5b854920e695371',)
# The project's proposal binding. The upgrade publishes it when missing and never replaces it.
RESTIR_PROPOSAL_BINDING = 'initial_candidate_proposal.luslh'
RESTIR_HELPERS = (RESTIR_ALIAS_HELPER, 'standard_emitter_proposal.luslh', RESTIR_PROPOSAL_BINDING,
                  RESTIR_INITIAL_RESERVOIR)
# Exact shipped revisions of each helper that the upgrade may replace, after backing them up.
RESTIR_SHIPPED_HELPER_SHA256 = {
    RESTIR_ALIAS_HELPER: RESTIR_ALIAS_HELPER_SHA256,
    RESTIR_INITIAL_RESERVOIR: RESTIR_INITIAL_RESERVOIR_SHA256,
}


def publish_new(path, data):
    """Publish complete same-directory bytes exclusively; retain any existing destination."""
    descriptor, temporary = tempfile.mkstemp(prefix='.template-update-', dir=path.parent)
    try:
        with os.fdopen(descriptor, 'wb') as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.link(temporary, path)
    finally:
        Path(temporary).unlink(missing_ok=True)


def update_restir_sampling(manifest_path, *, apply=False):
    """Preview/apply a copied-template upgrade, backing up originals and preserving custom sources.

    Save and close the editor graph first. Package-confined snapshots detect disk changes;
    the include is published before its callback. A failed write rolls back this operation's
    bytes when they have not changed externally. Backups remain under the package's out/.

    The upgrade also delivers the initial candidate proposal binding: it replaces an unedited
    previous initial reservoir helper, adds the default provider and adds the binding file when
    the package has none. An existing binding file keeps the project's provider.
    """
    from . import render_graph as graph
    manifest_path = Path(manifest_path).resolve()
    snapshot = build.Snapshot(manifest_path.parent)
    manifest = build.document(snapshot.load(manifest_path.name), str(manifest_path))
    build.validate_manifest(manifest)
    canonical = templates.template_files('restir-di', manifest['profiles'], graph)
    initial = canonical['main_shaders/initial.lusl'].encode()
    helpers = {name: canonical['main_shaders/' + name].encode() for name in RESTIR_HELPERS}
    changes = {}
    custom = []
    unchanged = []
    visited = set()
    for program in manifest['programs']:
        source = program['source']
        if program['stage'] != 'closest_hit' or source in visited:
            continue
        visited.add(source)
        previous = snapshot.load(source)
        is_current = previous == initial
        if not is_current and hashlib.sha256(previous).hexdigest() not in RESTIR_SHIPPED_INITIAL_SHA256:
            if program['id'].endswith('InitialClosest'):
                custom.append(source)
            continue
        for name, helper in helpers.items():
            helper_path = (Path(source).parent / name).as_posix()
            target = snapshot.path(helper_path)
            if target.exists():
                previous_helper = snapshot.load(helper_path)
                # An existing binding is the project's choice of provider, whatever it names.
                if previous_helper != helper and name != RESTIR_PROPOSAL_BINDING:
                    is_shipped = (hashlib.sha256(previous_helper).hexdigest()
                                  in RESTIR_SHIPPED_HELPER_SHA256.get(name, ()))
                    build.require(is_shipped, 'Conflict', helper_path,
                                  'existing helper differs; no files changed')
                    changes[helper_path] = (previous_helper, helper)
            else:
                changes[helper_path] = (None, helper)
        if is_current:
            unchanged.append(source)
        else:
            changes[source] = (previous, initial)
    result = {'template': 'restir-di', 'applied': False, 'updates': sorted(changes),
              'custom_sources_preserved': sorted(custom), 'unchanged': sorted(unchanged)}
    if not apply or not changes:
        return result
    lock = snapshot.root / '.ludus-editor-render-graph.lock'
    build.require(not lock.exists(), 'Conflict', str(lock), 'editor Save is active; retry after closing the graph')
    snapshot.verify()
    backup_root = snapshot.path('out/template-updates/restir-initial-sampling-v6')
    # Prepare every backup before changing any authored bytes. Never replace another backup.
    for relative, (previous, _) in changes.items():
        if previous is None:
            continue
        backup = snapshot.path((backup_root.relative_to(snapshot.root) / relative).as_posix())
        backup.parent.mkdir(parents=True, exist_ok=True)
        if backup.exists():
            build.require(build.read(backup) == previous, 'Conflict', str(backup), 'backup already has different bytes')
        else:
            publish_new(backup, previous)
    written = []
    try:
        for relative, (previous, replacement) in changes.items():
            target = snapshot.path(relative)
            if previous is None:
                # Do not replace a file created after the snapshot.
                publish_new(target, replacement)
            else:
                build.require(build.read(target) == previous, 'Conflict', relative, 'source changed during upgrade')
                build.atomic(target, replacement)
            written.append(relative)
    except BaseException:
        for relative in reversed(written):
            target = snapshot.path(relative)
            previous, replacement = changes[relative]
            if target.exists() and build.read(target) == replacement:
                if previous is None:
                    target.unlink()
                else:
                    build.atomic(target, previous)
        raise
    result['applied'] = True
    result['backup'] = str(backup_root)
    return result

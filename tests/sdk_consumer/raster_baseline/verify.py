"""Compare the Editor and a relocated SDK app to the projected cubes of the saved raster baseline Worlds.

cube.world.json checks a flat colour export. labels.world.json checks a categorical label export and its
matching colour export (see labels.py), under appearance-only and geometry edits and a label swap.
masked.world.json checks a split raster calculation: a masked visibility producer over an opaque one and
their resolve, with the coverage values the saved World supplies by name, against a forward control that
writes the same values without the split. It covers a threshold edit, both submission orders, a masked
surface behind an opaque one, an opaque-mode control and a deliberately mismatched producer. The split
checks follow Mark and Proudfoot's distinction between a raster fragment's intermediate results and the
values stored at its screen address (The F-Buffer, Graphics Hardware 2001, sections 1 and 3,
https://graphics.stanford.edu/projects/shading/pubs/hwws2001-fbuffer/fbuffer.pdf).
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

import labels


FIXTURE = Path(__file__).resolve().parent
ROOT = FIXTURE.parents[2]
EXTENT = (96, 64)
# The camera sees 12 x 8 metres. The cube covers [-2,0] x [0,2] relative to
# the optical axis, so its boundaries fall between pixel centres on every side.
CUBE = (32, 16, 48, 32)  # right and bottom exclusive
# Label views: background black, the foreground orange and the rear cyan; any other label magenta.
LABEL_VIEW_COLORS = {0: (0, 0, 0), 1: (255, 128, 0), 2: (0, 192, 255)}
LABEL_VIEW_UNKNOWN = (255, 0, 255)
# Moving the foreground cube 0.5 m (four pixels) right uncovers a 4 x 16 strip of background and covers
# 4 x 16 pixels to its right: rows 16-23 become foreground over background and rows 24-31 over the rear cube.
CAPTURE_LOG_TAIL = 4000  # characters of a failed host's log repeated in the job output
GEOMETRY_SHIFT = 0.5
GEOMETRY_CHANGED_PIXELS = 2 * 4 * 16


def write_expectation(path, color):
    image = Image.new('RGB', EXTENT)
    image.paste(color, CUBE)
    image.save(path)


def capture(command, package, evidence, name, environment, outputs=('capture.png',)):
    """Run one host; move each output PNG to <evidence>/<name>.png, or <name>-<output> for several."""
    for output in outputs:
        (package / output).unlink(missing_ok=True)
    with (evidence / f'{name}.log').open('w') as log:
        process = subprocess.run(command, cwd=package, env=environment, stdout=log,
                                 stderr=subprocess.STDOUT, timeout=150)
    if process.returncode or not all((package / output).is_file() for output in outputs):
        # Show the host's own diagnostics in the job log as well as in the retained artifact.
        print((evidence / f'{name}.log').read_text(errors='replace')[-CAPTURE_LOG_TAIL:], file=sys.stderr)
        raise RuntimeError(f'{name} failed to capture with exit {process.returncode}. Inspect {log.name}')
    for output in outputs:
        shutil.move(package / output, evidence / (f'{name}.png' if len(outputs) == 1 else f'{name}-{output}'))


def compare(evidence, label, candidates, expected_code):
    report = evidence / f'{label}.json'
    with report.open('x') as output:
        process = subprocess.run([sys.executable, ROOT / 'scripts/compare-render', 'expected.png',
                                  *candidates, '--max-rmse', '0', '-o', f'{label}.html'],
                                 cwd=evidence, stdout=output)
    if process.returncode != expected_code:
        raise RuntimeError(f'{label}: expected exit {expected_code}, got {process.returncode}. See {report}')


def write_label_view(path, grid):
    """Draw a label grid with one fixed colour per label, for the HTML heatmap; zero stays black."""
    image = Image.new('RGB', EXTENT)
    image.putdata([LABEL_VIEW_COLORS.get(label, LABEL_VIEW_UNKNOWN) for row in grid for label in row])
    image.save(path)


def check_labels(evidence, name, grid, triangles):
    """Check <name>-labels.png against a prediction; return whether it matched and the captured grid."""
    with Image.open(evidence / f'{name}-labels.png') as image:
        if image.mode != 'RGBA':
            raise RuntimeError(f'{name}: the label export must be saved with its alpha identity')
        report, captured = labels.check(image, grid, triangles)
    (evidence / f'{name}-labels.json').write_text(json.dumps(report, indent=2) + '\n')
    write_label_view(evidence / f'{name}-label-view.png', captured)
    return report['passed'], captured


def verify_labels(routes, package, evidence, environment, label_graph):
    """Run the label baseline: positives, an appearance edit, a geometry edit and a label swap."""
    evidence = evidence / 'labels'
    evidence.mkdir()
    shutil.copyfile(label_graph, package / 'labels.lurgrt')
    shutil.copyfile(str(label_graph) + '.resources.json', package / 'labels.lurgrt.resources.json')
    shutil.copyfile(str(label_graph) + '.resources.json', evidence / 'graph.resources.json')
    world_path = package / 'labels.world.json'
    saved = json.loads((FIXTURE / world_path.name).read_text())
    mesh = labels.read_mesh(package / 'authoring/cube.mesh.json')
    commands = {'editor': routes['editor'][:1] + ['[.sdk-label-baseline]'],
                'sdk': routes['sdk'] + ['labels.world.json', 'labels.lurgrt',
                                        'Main/labels', 'labels.png', 'Main/color', 'color.png']}

    def run(world, phase):
        world_path.write_text(json.dumps(world, indent=2) + '\n')
        shutil.copyfile(world_path, evidence / f'{phase}.world.json')
        grid, triangles, colors = labels.predict(world, mesh, EXTENT)
        write_label_view(evidence / f'{phase}-expected-label-view.png', grid)
        expected = Image.new('RGB', EXTENT)
        expected.putdata([pixel for row in labels.paint_colors(grid, colors) for pixel in row])
        expected.save(evidence / f'{phase}-expected-color.png')
        names = []
        for host, command in commands.items():
            name = f'{host}-{phase}'
            capture(command, package, evidence, name, environment, outputs=('labels.png', 'color.png'))
            names.append(name)
        return grid, triangles, names

    def compare_views(phase, names, expected_view, expected_code):
        for kind, suffix in (('label', 'label-view'), ('color', 'color')):
            candidates = [f'{name}-{suffix}.png' for name in names]
            report = evidence / f'{phase}-{kind}.json'
            with report.open('x') as output:
                process = subprocess.run([sys.executable, ROOT / 'scripts/compare-render',
                                          expected_view if kind == 'label' else f'{phase}-expected-color.png',
                                          *candidates, '--max-rmse', '0', '-o', f'{phase}-{kind}.html'],
                                         cwd=evidence, stdout=output)
            if process.returncode != (expected_code if kind == 'label' else 0):
                raise RuntimeError(f'{phase} {kind}: expected exit {expected_code}, got {process.returncode}. See {report}')

    baseline_grid = None
    for phase in ('first', 'repeat'):
        baseline_grid, triangles, names = run(saved, phase)
        for name in names:
            if not check_labels(evidence, name, baseline_grid, triangles)[0]:
                raise RuntimeError(f'{name}: labels differ from the projected cubes. See {name}-labels.json')
        compare_views(phase, names, f'{phase}-expected-label-view.png', 0)

    # Appearance only: new tints, identical labels.
    tinted = json.loads(json.dumps(saved))
    for entity, rgb in zip(tinted['entities'], ((0, 1, 0), (1, 1, 0))):
        entity['components']['renderable'].update(r=rgb[0], g=rgb[1], b=rgb[2])
    grid, triangles, names = run(tinted, 'appearance')
    if grid != baseline_grid:
        raise RuntimeError('An appearance edit must not change the predicted labels')
    for name in names:
        if not check_labels(evidence, name, grid, triangles)[0]:
            raise RuntimeError(f'{name}: an appearance edit changed the labels. See {name}-labels.json')
        with Image.open(evidence / f'{name}-labels.png') as edited, \
                Image.open(evidence / f'{name.split("-")[0]}-first-labels.png') as first:
            if edited.tobytes() != first.tobytes():
                raise RuntimeError(f'{name}: label bytes changed under an appearance edit')
    compare_views('appearance', names, 'appearance-expected-label-view.png', 0)

    # Geometry: the foreground moves right by GEOMETRY_SHIFT metres; only its silhouette's sweep changes.
    moved = json.loads(json.dumps(saved))
    moved['entities'][0]['components']['transform']['x'] += GEOMETRY_SHIFT
    grid, triangles, names = run(moved, 'geometry')
    changed = sum(a != b for old, new in zip(baseline_grid, grid) for a, b in zip(old, new))
    if changed != GEOMETRY_CHANGED_PIXELS:
        raise RuntimeError(f'The geometry edit should change {GEOMETRY_CHANGED_PIXELS} labels, not {changed}')
    for name in names:
        if not check_labels(evidence, name, grid, triangles)[0]:
            raise RuntimeError(f'{name}: labels do not follow the geometry edit. See {name}-labels.json')
    compare_views('geometry', names, 'geometry-expected-label-view.png', 0)

    # Negative control: reorder the renderables, which swaps their labels, and keep the saved expectation.
    swapped = json.loads(json.dumps(saved))
    swapped['entities'][:2] = swapped['entities'][1::-1]
    swapped_grid, swapped_triangles, names = run(swapped, 'swap')
    foreground = sum(label != 0 for row in baseline_grid for label in row)
    for name in names:
        matches, captured = check_labels(evidence, name, swapped_grid, swapped_triangles)
        if not matches:
            raise RuntimeError(f'{name}: the swapped World must produce the swapped labels. See {name}-labels.json')
        differing = sum(a != b for old, new in zip(baseline_grid, captured) for a, b in zip(old, new))
        if differing != foreground:
            raise RuntimeError(f'{name}: the swap should change all {foreground} labelled pixels, not {differing}')
    compare_views('swap', names, 'first-expected-label-view.png', 1)

    # Place the foreground cube last, at the first unrepresentable extraction index.
    foreground, rear, *other = saved['entities']
    overflow = [{**rear, 'id': f'labels.rear.{index}'} for index in range(254)]
    world_path.write_text(json.dumps({**saved, 'entities': [*overflow, foreground, *other]}) + '\n')
    rejected = subprocess.run(commands['sdk'], cwd=package, env=environment, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=150, text=True)
    (evidence / 'sdk-overflow.log').write_text(rejected.stdout)
    if (rejected.returncode == 0 or '255 renderables exceed the RGBA8 visibility limit of 254' not in rejected.stdout
            or any((package / name).exists() for name in ('labels.png', 'color.png'))):
        raise RuntimeError('Expected a capacity rejection before either export. See sdk-overflow.log')


# The masked baseline's resolve and forward control colour each pixel by its visible renderable
# (masked/main_shaders/instance_colors.slang); the background stays black.
RESOLVED_COLORS = {0: (0, 0, 0), 1: (255, 0, 0), 2: (0, 255, 0), 3: (255, 255, 0)}
# Raising the near cube's threshold from 0.5 to 0.75 m discards two more columns of its 16 rows.
MASKED_THRESHOLD_EDIT = 0.75
MASKED_THRESHOLD_CHANGED_PIXELS = 2 * 16
# The far-masked phase makes the near cube opaque and masks the rear one from 0.5 m left of its centre, so part of
# the rear's kept half lies behind the near cube and only the depth test hides it.
FAR_MASKED_THRESHOLD = -0.5
# The mismatched producer keeps fragments only from this far right of the authored coverage boundary
# (masked_mismatched/main_shaders/masked.slang), two pixel columns at 8 pixels per metre.
COVERAGE_MISMATCH_METRES = 0.25
MASKED_EXPORTS = ('labels.png', 'resolved.png', 'forward.png')


def enable_coverage(authoring):
    """Opt the copied starter schema and preview descriptor in to renderable coverage, as a project does."""
    schema_path = authoring / 'world.schema.json'
    schema = json.loads(schema_path.read_text())
    renderable = next(component for component in schema['components'] if component['id'] == 'renderable')
    renderable['properties'].append({'id': 'coverage', 'label': 'Coverage', 'help': 'Render-graph coverage.',
                                     'unit': '', 'type': 'coverage', 'default': {'mode': 'opaque'}})
    schema_path.write_text(json.dumps(schema, indent=2) + '\n')
    descriptor_path = authoring / 'render.preview.json'
    descriptor = json.loads(descriptor_path.read_text())
    descriptor['renderable']['properties']['coverage'] = 'coverage'
    descriptor_path.write_text(json.dumps(descriptor, indent=2) + '\n')


def shift_coverage(world, offset):
    """Return a copy of the World with every masked threshold moved by offset metres."""
    shifted = json.loads(json.dumps(world))
    for entity in shifted['entities']:
        coverage = entity['components'].get('renderable', {}).get('coverage', {})
        if coverage.get('mode') == 'masked':
            coverage['values']['Threshold'] += offset
    return shifted


def install_graph(graph, package, evidence, label):
    """Copy a cooked package and its names beside the app as masked.lurgrt, keeping the names as evidence."""
    shutil.copyfile(graph, package / 'masked.lurgrt')
    shutil.copyfile(str(graph) + '.resources.json', package / 'masked.lurgrt.resources.json')
    shutil.copyfile(str(graph) + '.resources.json', evidence / f'{label}.resources.json')


def count_changes(before, after):
    return sum(a != b for old, new in zip(before, after) for a, b in zip(old, new))


def verify_masked(routes, package, evidence, environment, masked_graph):
    """Run the split-raster baseline against its prediction and its forward control, with negative controls."""
    evidence = evidence / 'masked'
    evidence.mkdir()
    enable_coverage(package / 'authoring')
    shutil.copyfile(package / 'authoring/world.schema.json', evidence / 'world.schema.json')
    # The mismatched variant is cooked beside the masked baseline (apps/editor/CMakeLists.txt).
    mismatched_graph = (masked_graph.parent.parent / 'editor_masked_mismatched_baseline' /
                        'editor_masked_mismatched_baseline.lurgrt')
    install_graph(masked_graph, package, evidence, 'graph')
    world_path = package / 'masked.world.json'
    saved = json.loads((FIXTURE / world_path.name).read_text())
    mesh = labels.read_mesh(package / 'authoring/cube.mesh.json')
    commands = {'editor': routes['editor'][:1] + ['[.sdk-masked-baseline]'],
                'sdk': routes['sdk'] + ['masked.world.json', 'masked.lurgrt', 'Main/labels', 'labels.png',
                                        'Main/resolved', 'resolved.png', 'Main/forward', 'forward.png']}

    def write_resolved(path, grid):
        image = Image.new('RGB', EXTENT)
        image.putdata([RESOLVED_COLORS.get(label, LABEL_VIEW_UNKNOWN) for row in grid for label in row])
        image.save(path)

    def run(world, phase, producer=None):
        """Capture a phase; producer, when given, is the World whose prediction the split producer must match."""
        world_path.write_text(json.dumps(world, indent=2) + '\n')
        shutil.copyfile(world_path, evidence / f'{phase}.world.json')
        grid, triangles, _ = labels.predict(producer or world, mesh, EXTENT)
        write_label_view(evidence / f'{phase}-expected-label-view.png', grid)
        write_resolved(evidence / f'{phase}-expected-resolved.png', grid)
        names = []
        for host, command in commands.items():
            name = f'{host}-{phase}'
            capture(command, package, evidence, name, environment, outputs=MASKED_EXPORTS)
            if not check_labels(evidence, name, grid, triangles)[0]:
                raise RuntimeError(f'{name}: labels differ from the masked prediction. See {name}-labels.json')
            names.append(name)
        if producer is None:
            # The split calculation and the forward control agree with the prediction, so with each other.
            compare_resolved(phase, names, f'{phase}-expected-resolved.png', 0, 'forward')
        return grid, names

    def compare_resolved(phase, names, expected, expected_code, export='resolved'):
        label = f'{phase}-{export}'
        report = evidence / f'{label}.json'
        with report.open('x') as output:
            process = subprocess.run([sys.executable, ROOT / 'scripts/compare-render', expected,
                                      *[f'{name}-{export}.png' for name in names], '--max-rmse', '0',
                                      '-o', f'{label}.html'], cwd=evidence, stdout=output)
        if process.returncode != expected_code:
            raise RuntimeError(f'{label}: expected exit {expected_code}, got {process.returncode}. See {report}')

    baseline_grid = None
    for phase in ('first', 'repeat'):
        baseline_grid, names = run(saved, phase)
        compare_resolved(phase, names, f'{phase}-expected-resolved.png', 0)

    # The threshold is a per-draw value read by name: raising it discards exactly the predicted columns.
    raised = json.loads(json.dumps(saved))
    raised['entities'][0]['components']['renderable']['coverage']['values']['Threshold'] = MASKED_THRESHOLD_EDIT
    grid, names = run(raised, 'threshold')
    changed = count_changes(baseline_grid, grid)
    if changed != MASKED_THRESHOLD_CHANGED_PIXELS:
        raise RuntimeError(f'The threshold edit should change {MASKED_THRESHOLD_CHANGED_PIXELS} labels, not {changed}')
    compare_resolved('threshold', names, 'threshold-expected-resolved.png', 0)

    # Negative control: the near cube made opaque covers its discarded part, so the saved expectation fails.
    opaque = json.loads(json.dumps(saved))
    opaque['entities'][0]['components']['renderable']['coverage']['mode'] = 'opaque'
    opaque_grid, names = run(opaque, 'opaque')
    if opaque_grid == baseline_grid:
        raise RuntimeError('The opaque control must change the predicted labels')
    compare_resolved('opaque', names, 'opaque-expected-resolved.png', 0)
    compare_resolved('opaque-against-masked', names, 'first-expected-resolved.png', 1)

    # Submission order: reversing the renderables swaps their instances and draw order. The near cube keeps its own
    # threshold, and the depth test keeps the same visible surfaces, so only the identities are exchanged.
    reversed_world = json.loads(json.dumps(saved))
    reversed_world['entities'][:2] = reversed_world['entities'][1::-1]
    reversed_grid, names = run(reversed_world, 'reversed')
    exchanged = [[(0, 2, 1)[label] for label in row] for row in baseline_grid]
    if reversed_grid != exchanged:
        raise RuntimeError('Reversing the submission order must only exchange the predicted identities')
    compare_resolved('reversed', names, 'reversed-expected-resolved.png', 0)

    # The other depth order: the masked surface is now the far one and draws after the opaque near cube.
    far_masked = json.loads(json.dumps(saved))
    near, rear = (entity['components']['renderable']['coverage'] for entity in far_masked['entities'][:2])
    near['mode'] = 'opaque'
    rear.update(mode='masked', values={'Threshold': FAR_MASKED_THRESHOLD})
    far_grid, names = run(far_masked, 'far-masked')
    if far_grid in (baseline_grid, opaque_grid):
        raise RuntimeError('The far-masked phase must change the predicted labels')
    compare_resolved('far-masked', names, 'far-masked-expected-resolved.png', 0)

    # Negative control: a producer whose coverage is mismatched with the authored one. Its labels and resolve follow
    # the shifted boundary, the forward control keeps the authored one, and the comparison reports the difference.
    install_graph(mismatched_graph, package, evidence, 'mismatched-graph')
    shifted = shift_coverage(saved, COVERAGE_MISMATCH_METRES)
    mismatched_grid, names = run(saved, 'mismatched', producer=shifted)
    if count_changes(baseline_grid, mismatched_grid) != MASKED_THRESHOLD_CHANGED_PIXELS:
        raise RuntimeError(f'The mismatched producer should change {MASKED_THRESHOLD_CHANGED_PIXELS} labels')
    compare_resolved('mismatched', names, 'mismatched-expected-resolved.png', 0)
    compare_resolved('mismatched-against-masked', names, 'first-expected-resolved.png', 1)
    compare_resolved('mismatched', names, 'first-expected-resolved.png', 0, 'forward')
    for name in names:
        with Image.open(evidence / f'{name}-resolved.png') as split, \
                Image.open(evidence / f'{name}-forward.png') as forward:
            differing = sum(a != b for a, b in zip(split.convert('RGB').getdata(), forward.convert('RGB').getdata()))
        if differing != MASKED_THRESHOLD_CHANGED_PIXELS:
            raise RuntimeError(f'{name}: the split and forward exports should differ in '
                               f'{MASKED_THRESHOLD_CHANGED_PIXELS} pixels, not {differing}')
    install_graph(masked_graph, package, evidence, 'graph')


def verify(editor, executable, graph, evidence, driver, label_graph, masked_graph):
    evidence.mkdir(parents=True, exist_ok=True)
    environment = {'PATH': '/usr/bin:/bin', 'QT_QPA_PLATFORM': 'offscreen',
                   'VK_DRIVER_FILES': str(driver), 'LANG': 'C.UTF-8'}
    if 'GALLIVM_PERF' in os.environ:
        environment['GALLIVM_PERF'] = os.environ['GALLIVM_PERF']
    version = subprocess.check_output(['dpkg-query', '-W', '-f=${Version}', 'mesa-vulkan-drivers'], text=True)
    write_expectation(evidence / 'expected.png', 'red')
    with tempfile.TemporaryDirectory() as workspace:
        package = Path(workspace) / 'moved' / 'app'
        authoring = package / 'authoring'
        authoring.mkdir(parents=True)
        # The installed executable and its packaged libraries travel together.
        shutil.copytree(executable.parent, package, dirs_exist_ok=True)
        linked = subprocess.check_output(['ldd', './' + executable.name], cwd=package, env=environment, text=True)
        (evidence / 'sdk-libraries.txt').write_text(linked)
        for line in linked.splitlines():
            if 'not found' in line:
                raise RuntimeError(f'Missing packaged SDK dependency: {line}')
            if ' => /' in line:
                library = Path(line.split(' => ', 1)[1].split(' (', 1)[0]).resolve()
                if not any(library.is_relative_to(root) for root in (package, Path('/usr/lib'), Path('/lib'))):
                    raise RuntimeError(f'SDK runtime dependency outside package/system libraries: {library}')
        shutil.copyfile(graph, package / 'graph.lurgrt')
        names = Path(str(graph) + '.resources.json')
        shutil.copyfile(names, package / 'graph.lurgrt.resources.json')
        shutil.copyfile(names, evidence / 'graph.resources.json')
        for asset in ('cube.mesh.json', 'world.schema.json', 'render.preview.json', 'ludus.png'):
            shutil.copyfile(ROOT / 'examples/live-edit-game/authoring' / asset, authoring / asset)
        world_path = package / 'cube.world.json'
        shutil.copyfile(FIXTURE / world_path.name, world_path)
        metadata = {'driver_package': 'mesa-vulkan-drivers', 'driver_version': version,
                    'driver_manifest': json.loads(driver.read_text()), 'export': 'Main/output',
                    'camera': 'preview.camera', 'extent': EXTENT, 'configuration': 'Default',
                    'runtime_sha256': hashlib.sha256(graph.read_bytes()).hexdigest(),
                    'world_sha256': hashlib.sha256(world_path.read_bytes()).hexdigest(),
                    'max_rmse': 0, 'encoding': 'normalized 8-bit display RGB'}
        (evidence / 'fixture.json').write_text(json.dumps(metadata, indent=2) + '\n')
        routes = {'editor': [editor, '[.sdk-raster-baseline]'], 'sdk': ['./' + executable.name]}
        positives = []
        for attempt in ('first', 'repeat'):
            for host, command in routes.items():
                name = f'{host}-{attempt}'
                capture(command, package, evidence, name, environment)
                positives.append(f'{name}.png')
        compare(evidence, 'baseline', positives, 0)

        # Change the material in the saved World. Both processes reopen the file.
        world = json.loads(world_path.read_bytes())
        cube = next(entity for entity in world['entities'] if entity['id'] == 'starter.cube')
        cube['components']['renderable'].update(r=0, g=1)
        world_path.write_text(json.dumps(world, indent=2) + '\n')
        shutil.copyfile(world_path, evidence / 'green.world.json')
        for host, command in routes.items():
            capture(command, package, evidence, f'{host}-green', environment)
        compare(evidence, 'deliberate-failure', ['editor-green.png', 'sdk-green.png'], 1)
        report = json.loads((evidence / 'deliberate-failure.json').read_bytes())
        # A crash or an arbitrary wrong image is not the negative control.
        expected_rmse = math.sqrt(2 * 16 * 16 / (3 * 96 * 64))
        for comparison in report['comparisons']:
            if comparison['regression']['passed'] or not math.isclose(comparison['metrics']['rmse'], expected_rmse):
                raise RuntimeError('The deliberate color change did not produce its predicted error')
        green = Image.new('RGB', EXTENT)
        green.paste((0, 255, 0), CUBE)
        for host in routes:
            with Image.open(evidence / f'{host}-green.png') as result:
                if result.convert('RGB').tobytes() != green.tobytes():
                    raise RuntimeError(f'{host}: the changed pixels must be the green cube')
        verify_labels(routes, package, evidence, environment, label_graph)
        verify_masked(routes, package, evidence, environment, masked_graph)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ('editor', 'executable', 'graph', 'evidence', 'driver', 'label-graph', 'masked-graph'):
        parser.add_argument('--' + option, type=Path, required=True)
    verify(**{name: path.resolve() for name, path in vars(parser.parse_args()).items()})

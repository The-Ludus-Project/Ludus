"""Build an isolated macOS SDK app and compare its Metal presentations with World preview."""
import argparse
import copy
import hashlib
import json
import re
from pathlib import Path
import shutil
import subprocess

from PIL import Image, ImageChops

FIXTURE = Path(__file__).resolve().parent
ROOT = FIXTURE.parents[2]
GRID = (320, 240)
# Backing extent -> expected content rectangle (left, top, width, height).
VIEWS = {(640, 480): (0, 0, 640, 480), (1280, 960): (0, 0, 1280, 960),
         (854, 602): (107, 61, 640, 480), (256, 200): (0, 4, 256, 192)}
# Projected centers and exact RGB8 colors. The front lantern occludes part of the upper block.
BLOCKS = [('west', 80, 160, (40, 64, 180)), ('east', 240, 160, (210, 110, 30)),
          ('gate', 160, 160, (128, 56, 90)), ('tower', 160, 80, (32, 144, 192)),
          ('lantern', 180, 64, (250, 130, 70))]


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n')


def stage_graph(project, mode):
    graph = project / mode
    shutil.copytree(FIXTURE.parent / 'rg2/offscreen', graph)
    source = graph / 'main.lurender.json'
    document = json.loads(source.read_text())
    for node in document['configurations'][0]['nodes']:
        if node['kind'] == 'Target':
            node['extent'] = GRID
    write_json(source, document)
    template = graph / 'main.lushader.json.in'
    manifest = json.loads(template.read_text().replace('@RG2_TEST_PROFILES@', '["metal"]'))
    manifest['settings'] = [{'id': 'EnablePixelPalette', 'label': 'Four levels and ordered dither',
                             'type': 'Bool', 'value': mode == 'palette'}]
    write_json(graph / 'main.lushader.json', manifest)
    shutil.copyfile(FIXTURE / 'pixel_grid.slang', graph / 'main_shaders/color.slang')


def build(app_root, sdk, qt):
    if app_root.exists():
        raise RuntimeError(f'Choose a new --output directory for a clean SDK build. {app_root} already exists.')
    project = app_root / 'project'
    project.mkdir(parents=True)
    for name in ('CMakeLists.txt', 'capture.cpp', 'capture.h', 'pixel_grid.mm'):
        shutil.copyfile(FIXTURE / name, project / name)
    for mode in ('bypass', 'palette'):
        stage_graph(project, mode)
    host = ROOT / 'out/host-tools'
    tools = host / 'venv/bin'
    shaders = ROOT / 'out/shader-tools'
    build_dir = app_root / 'build'
    flags = f'-stdlib=libc++ -nostdinc++ -isystem "{host}/libcxx-include"'
    subprocess.run([tools / 'cmake', '-S', project, '-B', build_dir, '-G', 'Ninja',
                    f'-DCMAKE_MAKE_PROGRAM={tools}/ninja', f'-DCMAKE_PREFIX_PATH={sdk}',
                    f'-DQt6_DIR={qt}/lib/cmake/Qt6', '-DCMAKE_BUILD_TYPE=RelWithDebInfo',
                    '-DCMAKE_OSX_DEPLOYMENT_TARGET=14.4', f'-DCMAKE_OSX_SYSROOT={host}/macos-sdk',
                    '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON', '-DRASTER_CAPTURE_PIXEL_GRID=ON',
                    f'-DCMAKE_CXX_COMPILER={host}/bin/clang++', f'-DCMAKE_CXX_FLAGS={flags}',
                    f'-DCMAKE_OBJCXX_COMPILER={host}/bin/clang++', f'-DCMAKE_OBJCXX_FLAGS={flags}',
                    f'-DLUDUS_SLANG_COMPILER={shaders}/slang/bin/slangc',
                    f'-DLUDUS_SPIRV_CROSS={shaders}/spirv-cross/bin/spirv-cross'], check=True)
    subprocess.run([tools / 'cmake', '--build', build_dir], check=True)
    package = app_root / 'package'
    subprocess.run([tools / 'cmake', '--install', build_dir, '--prefix', package], check=True)
    app = package / 'raster_capture.app'
    resources = app / 'Contents/Resources'
    authoring = resources / 'authoring'
    authoring.mkdir()
    for name in ('cube.mesh.json', 'world.schema.json', 'render.preview.json', 'ludus.png'):
        shutil.copyfile(ROOT / 'examples/live-edit-game/authoring' / name, authoring / name)
    for offset in range(3):
        write_json(resources / f'tower-{offset}.world.json', make_world(offset))
    # Deploy only the Qt runtime. QImage uses its built-in PNG codec and Platform owns the Cocoa window.
    subprocess.run([qt / 'bin/macdeployqt', app, '-no-plugins', '-no-codesign', '-no-strip',
                    f'-libpath={app}/Contents/MacOS', f'-libpath={app}/Contents/Frameworks'], check=True)
    subprocess.run(['codesign', '--force', '--deep', '--sign', '-', app], check=True)
    subprocess.run(['codesign', '--verify', '--deep', '--strict', app], check=True)
    return app.rename(app_root / app.name)


def make_world(offset):
    """The orthographic camera sees eight by six metres. Each cube is two metres across."""
    world = json.loads((FIXTURE / 'cube.world.json').read_text())
    cube, camera = world['entities']
    camera['components']['camera']['span'] = 6
    camera['components']['transform'].update(x=offset / 40, y=0)
    world['entities'] = []
    for name, x, y, rgb in BLOCKS:
        block = copy.deepcopy(cube)
        block.update(id=f'block.{name}', name=name)
        components = block['components']
        components['transform'].update(x=(x - 160) / 40, y=(120 - y) / 40, z=2.5 if name == 'lantern' else 0)
        components['renderable'].update(zip('rgb', (code / 255 for code in rgb)))
        world['entities'].append(block)
    world['entities'].append(camera)
    return world


def expected_grid(mode, offset):
    """Reference in byte arithmetic. Increment a level when the remainder reaches the phase threshold."""
    image = Image.new('RGB', GRID)
    for _, x, y, rgb in BLOCKS:
        for row in range(y - 40, y + 40):
            for column in range(x - 40 - offset, x + 40 - offset):
                threshold = ((1, 5), (7, 3))[row % 2][column % 2]
                image.putpixel((column, row), rgb if mode == 'bypass' else tuple(
                    85 * (code // 85 + (8 * (code % 85) >= threshold * 85)) for code in rgb))
    return image


def compare(path, expected):
    with Image.open(path) as capture:
        actual = capture.convert('RGB')
    if actual.size != expected.size:
        raise RuntimeError(f'{path}: got {actual.size}, expected {expected.size}')
    if actual.tobytes() != expected.tobytes():
        difference = ImageChops.difference(actual, expected)
        bounds = difference.getbbox()
        difference.save(path.with_suffix('.diff.png'))
        raise RuntimeError(f'{path}: unexpected pixels inside {bounds}. Inspect the saved difference.')


def stage_case(directory, resources, mode, offset):
    shutil.copytree(resources / 'authoring', directory / 'authoring')
    shutil.copyfile(resources / f'tower-{offset}.world.json', directory / 'tower.world.json')
    for suffix in ('.lurgrt', '.lurgrt.resources.json'):
        shutil.copyfile(resources / (mode + suffix), directory / ('graph' + suffix))


def capture(directory, executable, editor):
    for host, command in [('preview', [editor, '[.sdk-pixel-grid]']),
                          ('sdk', [executable, 'tower.world.json', 'graph.lurgrt', 'Main/output', 'sdk.png'])]:
        log = directory / f'{host}.log'
        environment = {'PATH': '/usr/bin:/bin', 'LANG': 'en_US.UTF-8'}
        if host == 'sdk':
            environment['DYLD_PRINT_LIBRARIES'] = '1'
        with log.open('w') as output:
            result = subprocess.run(command, cwd=directory, env=environment,
                                    stdout=output, stderr=subprocess.STDOUT, timeout=150)
        if result.returncode:
            raise RuntimeError(f'{host} failed, see {log}\n{log.read_text()[-3000:]}')
        if host == 'sdk':
            # dyld also prints deferred load notices. Inspect only records with a UUID and absolute path.
            libraries = re.findall(r'^dyld\[\d+\]: <[^>]+> (/.+)$', log.read_text(), re.MULTILINE)
            allowed = ('/System/', '/usr/lib/', str(executable.parents[2]) + '/')
            if not libraries or any(not library.startswith(allowed) for library in libraries):
                raise RuntimeError(f'Inspect SDK runtime dependencies in {log}')


def verify(directory, mode, offset):
    grid = expected_grid(mode, offset)
    grid.save(directory / 'expected.png')
    compare(directory / 'preview.png', grid)
    compare(directory / 'sdk.png', grid)
    for extent, (left, top, width, height) in VIEWS.items():
        image = Image.new('RGB', extent, 'magenta')
        image.paste(grid.resize((width, height), Image.Resampling.NEAREST), (left, top))
        compare(directory / f'{extent[0]}x{extent[1]}.png', image)


def qualify(editor, sdk, qt, output):
    app = build(output, sdk, qt)
    executable = app / 'Contents/MacOS/raster_capture'
    resources = app / 'Contents/Resources'
    report = {'sdk': json.loads((sdk / 'share/Ludus/LudusSdkManifest.json').read_text())['source_revision'],
              'grid': GRID, 'cases': {}}
    for mode in ('bypass', 'palette'):
        for pose, offset in [('still', 0), ('repeat', 0), ('pan1', 1), ('pan2', 2)]:
            directory = output / f'{mode}-{pose}'
            stage_case(directory, resources, mode, offset)
            capture(directory, executable, editor)
            verify(directory, mode, offset)
            report['cases'][directory.name] = {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                                               for path in directory.iterdir() if path.is_file() and
                                               path.suffix in ('.lurgrt', '.png', '.json')}
            print(f'{directory.name}: both hosts and {len(VIEWS)} drawable comparisons passed')
    write_json(output / 'results.json', report)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ('editor', 'sdk', 'qt', 'output'):
        parser.add_argument('--' + option, type=Path, required=True)
    qualify(**{key: path.resolve() for key, path in vars(parser.parse_args()).items()})

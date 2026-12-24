"""Qualify both shader rates outside the checkout, using the installed host tools."""
import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile

PROJECT = Path(__file__).resolve().parent
ROOT = PROJECT.parents[2]
TARGET = 'ludus_sdk_composite_recipe'
MODULE = Path('lib/cmake/Ludus/shaders/math.slang')
sys.path.insert(0, str(ROOT / 'cmake/shaders'))
from generate_shared_shaders import lower


@contextmanager
def read_only(directory):
    # Only modify permissions on the fixture's private copy. Restore writable
    # directories for TemporaryDirectory cleanup even after a failed assertion.
    paths = [directory, *directory.rglob('*')]
    try:
        for path in paths:
            if not path.is_symlink():
                path.chmod(path.stat().st_mode & ~0o222)
        yield
    finally:
        for path in paths:
            if not path.is_symlink() and path.is_dir():
                path.chmod(path.stat().st_mode | stat.S_IWUSR)


def checked(command):
    print('+', *command, flush=True)
    subprocess.run(command, check=True)


def edit_once(path, before, after):
    """Fail at the edit site if a source change invalidates the fixture."""
    original = path.read_text(encoding='utf-8')
    count = original.count(before)
    if count != 1:
        raise RuntimeError(f'{path.name}: expected one occurrence of {before!r}, found {count}. '
                           'Update the shared-stage fixture edit to match the current helper.')
    path.write_text(original.replace(before, after), encoding='utf-8')
    return original


def draw(build, module, edited, *, is_source=False):
    command = [build / TARGET]
    if edited:
        command.append('--edited-helper')
    output = subprocess.check_output(command, text=True)
    print(output, end='')
    if 'composite recipe passed' not in output:
        raise RuntimeError('the shared stages require a GPU readback')
    hashes = re.findall(r'SHARED_STAGES,([0-9a-f]+)', output)
    if len(hashes) != 2 or hashes[0] != hashes[1]:
        raise RuntimeError('the two shader languages produced different images')
    shaders = build / 'ludus-shaders' / TARGET
    layouts = []
    for language in ('lusl', 'slang'):
        directory = shaders / ('shared_' + language)
        interfaces = json.loads((directory / 'manifest.json').read_text())['interfaces']
        layouts.append({name: (stage['entries'], stage.get('inputs')) for name, stage in interfaces.items()})
        for stage in ('vertex', 'fragment'):
            dependencies = (directory / (stage + '.d')).read_text().replace('\\ ', ' ')
            if str(module.resolve()) not in dependencies or (
                    not is_source and
                    str(ROOT / 'modules') in dependencies):
                raise RuntimeError(f'{language} {stage} did not resolve {module}: {dependencies}')
    if layouts[0] != layouts[1]:
        raise RuntimeError(f'stage reflection differs: {layouts}')
    return hashes[0], layouts[0]


def qualify(args, work):
    installed = args.sdk.resolve()
    files = {path.relative_to(installed) for path in installed.rglob('*') if path.is_file()}
    if MODULE not in files or MODULE.with_name('foundation_math.luslh') not in files:
        raise RuntimeError('the installed FoundationMath public surface is incomplete')
    if any(path.name == 'math.luslh' for path in files):
        raise RuntimeError('retired math.luslh in SDK install')
    source = work / 'game'
    source.mkdir()
    for name in ('CMakeLists.txt', 'composite_recipe.cpp', 'game_product.luslh',
                 'shared_stages.lusl', 'shared_stages.slang'):
        shutil.copyfile(PROJECT / name, source / name)
    shutil.copyfile(PROJECT.parent / 'composite_recipe_fixture.h', work / 'composite_recipe_fixture.h')
    sdk = work / 'sdk'
    shutil.copytree(installed, sdk, symlinks=True)

    def configure(build, sdk, *options):
        checked([args.cmake, '-S', source, '-B', build, '-G', 'Ninja',
                 f'-DCMAKE_PREFIX_PATH={sdk};{args.conan}', *args.options, *options])

    def compile_game(build):
        return [args.cmake, '--build', build, '--clean-first']

    build = work / 'build'
    with read_only(sdk):
        configure(build, sdk)
        checked(compile_game(build))
        original, layout = draw(build, sdk / MODULE, False)
        helper = source / 'game_product.luslh'
        authored = edit_once(helper, '#define GAME_HIGH_BIAS 0', '#define GAME_HIGH_BIAS 1')
        checked(compile_game(build))
        changed, edited_layout = draw(build, sdk / MODULE, True)
        if original == changed or layout != edited_layout:
            raise RuntimeError('the game helper edit must change only the covered pixels')
        helper.rename(source / 'missing')
        failure = subprocess.run(compile_game(build), text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if failure.returncode == 0 or 'game_product.luslh' not in failure.stdout or 'LUSL0203' not in failure.stdout:
            raise RuntimeError('expected a missing game helper diagnostic: ' + failure.stdout)
        helper.write_text(authored)

    # Independently exercise a compatible edit at the source owner. Generate in
    # scratch and publish that one changed module to a fresh, relocated SDK.
    library = work / 'library'
    library.mkdir()
    for name in ('math.lusl', 'math_interop.slang', 'foundation_math.luslh', 'complex.slang', 'double_float.slang'):
        shutil.copyfile(ROOT / 'modules/foundation/math/shaders' / name, library / name)
    compiler = sdk / 'bin/luslc'
    if lower(compiler, library, 'math') != (sdk / MODULE).read_text():
        raise RuntimeError('the SDK did not ship the source build of math.lusl')
    owner = library / 'math.lusl'
    edit_once(owner, '    high = partial >> 16;', '    high = (partial >> 16) + 1;')
    updated = lower(compiler, library, 'math')
    # Link the change directly from the scratch source tree first. The second
    # build gets no source include path and must find the installed copy.
    module = library / MODULE.name
    module.write_text(updated)
    build = work / 'source-build'
    with read_only(sdk):
        configure(build, sdk, f'-DSHARED_SOURCE_ROOT={ROOT}', f'-DSHARED_MATH_DIRECTORY={library}',
                  f'-DLUDUS_LUSLC={compiler}')
        checked(compile_game(build))
        if draw(build, module, True, is_source=True) != (changed, layout):
            raise RuntimeError('the source build did not pick up the edited owner')

    sdk = work / 'updated-sdk'
    shutil.copytree(installed, sdk, symlinks=True)
    shutil.copyfile(module, sdk / MODULE)
    build = work / 'updated-build'
    with read_only(sdk):
        configure(build, sdk)
        checked(compile_game(build))
        if draw(build, sdk / MODULE, True) != (changed, layout):
            raise RuntimeError('the SDK edit must reach both stages with the same layout and image')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk', required=True, type=Path)
    parser.add_argument('--cmake', required=True)
    parser.add_argument('--conan', required=True)
    arguments, arguments.options = parser.parse_known_args()
    with tempfile.TemporaryDirectory(prefix='Ludus shared stages ') as temporary:
        qualify(arguments, Path(temporary).resolve())

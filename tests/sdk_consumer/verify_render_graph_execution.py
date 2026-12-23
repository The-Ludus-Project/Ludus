#!/usr/bin/env python3
"""Qualify RG2/RG3 installed CLI and relocated CMake helper without engine sources.

The installed CLI and relocated helper must emit identical headers and identical
`.lurgrt` runtime generations, and both must match the source-tree tool that cooks
the generation decoded by the native GPU activation test.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

SOURCE_TOOLS = Path(__file__).resolve().parents[2] / 'scripts/python'
# Mirrors render_graph_format/runtime_package.h: ten uint32 header fields, then the identities.
PACKAGE_MAGIC = 0x4752554C
FORMAT_HEADER = (Path(__file__).resolve().parents[2]
                 / 'modules/content/render_graph_format/include/ludus/content/render_graph_format/runtime_package.h')
HEADER_FIELDS = 10
IDENTITY_BYTES = 32


def read_package_version():
    """The depth fixture stores a program ID per stage, beyond the default runtime layout."""
    constants = dict(re.findall(r'inline constexpr foundation::uint32 (\w+) = (\w+);', FORMAT_HEADER.read_text()))
    return int(constants['PROGRAM_NAME_PACKAGE_VERSION'])


def verify_runtime_header(data, runtime):
    """Check the named depth program against the independent C++ format definition."""
    magic, version, *_, stages = struct.unpack_from('<' + 'I' * HEADER_FIELDS, data)
    expected = (PACKAGE_MAGIC, read_package_version(), runtime['stages'])
    if (magic, version, stages) != expected:
        raise RuntimeError(f'InstalledGraph header (magic, version, stages) is {(magic, version, stages)}, '
                           f'expected {expected}. Check the depth fixture and SDK format against runtime_package.h.')


def require_shader_helpers(sdk):
    """Keep required inventory admission active under Python optimization."""
    for name in ('photon_layout.h', 'light_transformer_layout.h', 'light_transformer_encoder_layout.h',
                 'point_search.slang', 'point_search_layout.h', 'renderer_light_transformer_query.slang',
                 'renderer_light_transformer_encoder.lusl', 'renderer_light_transformer_encoded_queries.lusl',
                 'renderer_light_transformer_decoder.luslh', 'light_transformer_layout.luslh',
                 'light_transformer_encoder_layout.luslh'):
        path = sdk / 'lib/cmake/Ludus/shaders' / name
        if not path.is_file():
            raise RuntimeError(f'Missing installed shader helper: {path}; reinstall the SDK with shader recipes')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('cli', 'sdk', 'slang', 'cxx', 'cmake', 'output'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--profiles', nargs='+', default=['metal', 'wgsl'])
    parser.add_argument('--validator')
    parser.add_argument('--spirv-cross')
    args = parser.parse_args()
    output = Path(args.output).resolve()
    if output.exists():
        raise RuntimeError('Acceptance output must be a new directory')
    output.mkdir(parents=True)
    sdk = Path(args.sdk).resolve()
    require_shader_helpers(sdk)
    relocated = output / 'relocated'
    shutil.copytree(sdk / 'lib/cmake/Ludus', relocated / 'cmake')
    shutil.copytree(sdk / 'include', relocated / 'include')
    cli = str(Path(args.cli).resolve())
    def run_cli(*arguments):
        result = subprocess.run([cli, '--json', 'render-graph', *map(str, arguments)], cwd=output,
                                check=False, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if result.returncode != 0:
            raise RuntimeError(f"RG2 CLI failed ({result.returncode}): {result.stdout}\n{result.stderr}")
        return json.loads(result.stdout)
    source = output / 'sources'
    run_cli('new', source / 'graphs', '--output', 'depth')
    graph = source / 'graphs/main.lurender.json'
    value = json.loads(graph.read_text())
    for node in value['configurations'][0]['nodes']:
        if node['kind'] == 'Subgraph':
            node['asset'] = 'graphs/' + node['asset']
    graph.write_text(json.dumps(value))
    manifest = run_cli('new-build', graph, '--root', source, '--renderer-static', '--profiles', *args.profiles)['created']
    helper = relocated / 'cmake/shaders'
    flags = ['--helper', helper, '--compiler', Path(args.slang).resolve(), '--root', source]
    if args.validator:
        flags += ['--validator', Path(args.validator).resolve()]
    if args.spirv_cross:
        flags += ['--spirv-cross', Path(args.spirv_cross).resolve()]
    package = run_cli('build', manifest, output / 'package', *flags)['build']
    run_cli('emit-runtime', package['package'], output / 'cli.h', '--name', 'InstalledGraph')
    runtime = run_cli('cook-runtime', package['package'], output / 'cli.lurgrt')['runtime']
    # The installed CLI ships the RG3 authoring services, not only build/execution.
    difference = run_cli('schema-diff', package['package'], package['package'])['schema_diff']
    assert difference['cpu_interface'] == 'Compatible', difference
    # Force a nonvoid DepthOnly function through the real compiler: never silently discard its result.
    depth = source / 'graphs/main_shaders/depth.slang'
    original = depth.read_text()
    depth.write_text('float4 DepthMain(RasterVarying value) { return float4(1, 1, 1, 1); }\n')
    prior = (output / 'package/current.json').read_bytes()
    failed = subprocess.run([cli, '--json', 'render-graph', 'build', manifest, str(output / 'package'), *map(str, flags)],
                            cwd=output, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert failed.returncode != 0 and (output / 'package/current.json').read_bytes() == prior
    assert json.loads(failed.stdout)['error']['code'] == 'RenderGraphBuildShader'
    depth.write_text(original)
    consumer = output / 'consumer'
    consumer.mkdir()
    (consumer / 'main.cpp').write_text(
        '#include "InstalledGraph.h"\n'
        'static_assert(ludus::render_graph_packages::InstalledGraph::PASSES[0].Program == ludus::content::render_graph_format::Technique::DepthOnly);\n'
        'int main()\n{\n'
        '    const ludus::graphics::renderer::RenderGraphPlan plan = ludus::render_graph_packages::InstalledGraph::MakePlan();\n'
        '    return plan.Description.CameraCount == 1 && plan.Passes.GetSize() == 1 ? 0 : 1;\n}\n')
    cmake = ['cmake_minimum_required(VERSION 3.29)', 'project(RG2Consumer LANGUAGES CXX)',
             'set(CMAKE_CXX_STANDARD 23)', 'set(CMAKE_CXX_STANDARD_REQUIRED ON)', 'set(CMAKE_CXX_EXTENSIONS OFF)',
             f'include("{relocated.as_posix()}/cmake/LudusRenderGraph.cmake")', 'add_executable(consumer main.cpp)',
             f'target_include_directories(consumer PRIVATE "{relocated.as_posix()}/include")',
             'target_compile_options(consumer PRIVATE -fno-exceptions -Wall -Wextra -Werror)',
             f'ludus_compile_render_graph(TARGET consumer NAME InstalledGraph MANIFEST "{Path(manifest).as_posix()}" ROOT "{source.as_posix()}" RUNTIME_PACKAGE)']
    (consumer / 'CMakeLists.txt').write_text('\n'.join(cmake) + '\n')
    command = [args.cmake, '-S', str(consumer), '-B', str(output / 'build'),
               '-DCMAKE_CXX_COMPILER=' + str(Path(args.cxx).resolve()),
               '-DLUDUS_SLANG_COMPILER=' + str(Path(args.slang).resolve())]
    if args.validator:
        command.append('-DLUDUS_SPIRV_VALIDATOR=' + str(Path(args.validator).resolve()))
    if args.spirv_cross:
        command.append('-DLUDUS_SPIRV_CROSS=' + str(Path(args.spirv_cross).resolve()))
    subprocess.run(command, check=True, cwd=output)
    subprocess.run([args.cmake, '--build', str(output / 'build'), '--parallel', '2'], check=True, cwd=output)
    subprocess.run([str(output / 'build/consumer')], check=True, timeout=30)
    header = next((output / 'build').rglob('InstalledGraph.h'))
    assert header.read_bytes() == (output / 'cli.h').read_bytes(), 'installed CLI/CMake plans differ'
    verify_runtime_package(output, header, runtime, package['package'])
    if 'spirv' in args.profiles and args.validator and args.spirv_cross:
        verify_native_record_targets(args, sdk, helper, output)
    verify_bound_graph_cook(cli, output, flags[:4] + flags[6:], args.profiles)
    print('RG2 installed CLI/CMake, relocation, numeric header and nonvoid depth rejection passed.')
    print('RG3 installed CLI, relocated CMake RUNTIME_PACKAGE and source tool cook identical .lurgrt bytes.')
    print('WB4 installed CLI cooks identical clean and incremental bound graph tables that verify after relocation.')


def verify_bound_graph_cook(cli, output, flags, profiles):
    """Cook World graph bindings with the installed CLI and relocated helper, each output tree its own cache."""
    def run(*arguments, data=None, expect_success=True):
        result = subprocess.run([cli, '--json', 'render-graph', *map(str, arguments)], cwd=output, input=data,
                                check=False, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if (result.returncode == 0) != expect_success:
            raise RuntimeError(f'WB4 CLI {arguments[0]} returned {result.returncode}: {result.stdout!r}\n'
                               f'{result.stderr!r}')
        return json.loads(result.stdout)

    def require(condition, message):
        if not condition:
            raise RuntimeError('WB4 bound graph cook: ' + message)
    project = output / 'bound-project'
    for name in ('Main', 'Menu'):
        run('new', project / 'graphs' / name, '--output', 'depth')
        run('new-build', project / 'graphs' / name / 'main.lurender.json', '--renderer-static', '--profiles', *profiles)
    color = project / 'graphs/Menu/main_shaders/color.slang'
    color.write_text(color.read_text().replace('return', '// Menu draws differently.\n    return', 1))
    (project / 'assets').mkdir()
    for name in ('title', 'gallery'):
        (project / f'assets/{name}.world.json').write_text('{"version": 1, "entities": []}\n')
    policy = {'version': 1,
              'graphs': {'main': 'graphs/Main/main.lurender.json', 'menu': 'graphs/Menu/main.lurender.json'},
              'shared': {'allowed': ['main'], 'default': {'graph': 'main', 'configuration': 'Default'}},
              'targets': [{'world': 'assets/title.world.json', 'allowed': ['menu', 'engine:raster'],
                           'default': {'graph': 'menu', 'configuration': 'Default'}}]}
    run('save-bindings', '--project', project, data=json.dumps(policy).encode())
    cook = ['cook-bindings', '--project', project, '--profile', profiles[0], *flags]
    first = run(*cook[:1], output / 'bound-incremental', *cook[1:])['bound_graphs']
    again = run(*cook[:1], output / 'bound-incremental', *cook[1:])['bound_graphs']
    clean = run(*cook[:1], output / 'bound-clean', *cook[1:])['bound_graphs']
    require(first['identity'] == again['identity'] == clean['identity'], 'clean and incremental tables differ')
    require(again['graph_cache_misses'] == 0 and again['invalidated'] == [], 'an unchanged cook rebuilt or invalidated')
    require((Path(first['package']) / 'bindings.json').read_bytes() == (Path(clean['package']) / 'bindings.json')
            .read_bytes(), 'clean and incremental table bytes differ')
    require(first['graphs'] == ['engine:raster', 'main', 'menu'] and first['artifacts'] == 2, f'unexpected {first}')
    single = run(*cook[:1], output / 'bound-single', *cook[1:], '--world', 'assets/gallery.world.json')['bound_graphs']
    require(single['graphs'] == ['main'] and single['artifacts'] == 1, f'single target carries other roots: {single}')
    choice = run(*cook[:1], output / 'bound-choice', *cook[1:], '--world', 'assets/title.world.json', '--graph',
                 'menu')['bound_graphs']
    require(choice['scope'] == 'choice' and choice['graphs'] == ['menu'], f'unexpected single choice {choice}')
    moved = output / 'bound-moved'
    shutil.move(first['package'], moved)
    shutil.rmtree(output / 'bound-incremental')
    selected = run('verify-bindings', moved, '--world', 'assets/title.world.json')['bound_graphs']['selection']
    require(selected['graph'] == 'menu' and selected['runtime'] is not None, f'unexpected selection {selected}')
    denied = run('verify-bindings', moved, '--world', 'assets/gallery.world.json', '--graph', 'menu',
                 expect_success=False)['error']['code']
    require(denied == 'RenderGraphBindingCookDenied', f'Menu in Gallery returned {denied}')
    policy['targets'][0]['allowed'].append('main')
    run('save-bindings', '--project', project, data=json.dumps(policy).encode())
    changed = run(*cook[:1], output / 'bound-clean', *cook[1:])['bound_graphs']
    require(changed['invalidated'] == [{'kind': 'world', 'path': 'assets/title.world.json', 'change': 'changed'}]
            and changed['graph_cache_misses'] == 0 and changed['previous'] == clean['identity'],
            f'a binding change invalidated {changed["invalidated"]}')


def verify_native_record_targets(args, sdk, helper, output):
    """Check the portable record fixture with the installed LUSL and shader tools."""
    luslc = sdk / 'bin' / ('luslc.exe' if os.name == 'nt' else 'luslc')
    environment = dict(os.environ, PYTHONPATH=str(SOURCE_TOOLS), PYTHONDONTWRITEBYTECODE='1',
                       LUDUS_LUSLC=str(luslc), LUDUS_RG1_HELPER=str(helper),
                       LUDUS_RG1_SLANG=str(Path(args.slang).resolve()),
                       LUDUS_RG1_CROSS=str(Path(args.spirv_cross).resolve()),
                       LUDUS_RG1_VALIDATOR=str(Path(args.validator).resolve()))
    fixture = 'test_render_graph_compute.NativeSceneComputeTests'
    tests = [fixture + '.test_ordered_compute_shares_one_native_edge_table_on_vulkan']
    if 'wgsl' in args.profiles:
        tests.append(fixture + '.test_ordered_compute_shares_one_native_edge_table_on_webgpu')
    subprocess.run([sys.executable, '-m', 'unittest', *tests], check=True, cwd=output, env=environment)


def verify_runtime_package(output, header, runtime, package):
    """Require one `.lurgrt` image from every tool path, consistent with the emitted header."""
    cli = (output / 'cli.lurgrt').read_bytes()
    generated = sorted((output / 'build').rglob('InstalledGraph.lurgrt'))
    assert len(generated) == 1, generated
    assert generated[0].read_bytes() == cli, 'installed CLI and relocated CMake runtime generations differ'
    source = output / 'source.lurgrt'
    environment = dict(os.environ, PYTHONPATH=str(SOURCE_TOOLS), PYTHONDONTWRITEBYTECODE='1')
    subprocess.run([sys.executable, '-m', 'ludus_tools', '--json', 'render-graph', 'cook-runtime', str(package), str(source)],
                   check=True, cwd=output, env=environment, stdout=subprocess.DEVNULL)
    assert source.read_bytes() == cli, 'installed and source-tree runtime generations differ'
    verify_runtime_header(cli, runtime)
    identity = cli[HEADER_FIELDS * 4:HEADER_FIELDS * 4 + IDENTITY_BYTES]
    generation = cli[HEADER_FIELDS * 4 + IDENTITY_BYTES:HEADER_FIELDS * 4 + 2 * IDENTITY_BYTES]
    assert identity.hex() == runtime['interface_identity'] and generation.hex() == runtime['generation'], runtime
    # The host header compiled against this generation names the same CPU interface identity.
    text = header.read_text()
    block = text[text.index('INTERFACE_IDENTITY'):]
    block = block[:block.index('};')]
    assert bytes(int(value, 16) for value in re.findall(r'0x[0-9a-f]+', block)) == identity, 'header/package identity differ'


if __name__ == '__main__':
    main()

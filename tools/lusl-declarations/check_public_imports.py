"""Check the public LUSL imports independently. Never write SDK headers."""
import argparse
import json
from pathlib import Path
import sys

DIRECTORY = Path(__file__).resolve().parent
ROOT = DIRECTORY.parents[1]
sys.path.insert(0, str(ROOT / 'cmake/shaders'))
from generate_luslh import TemplateError, reflect, spell

# Match the flat namespace of the graph shader helper and installed SDK.
SEARCH = (
    'foundation/math/shaders', 'foundation/math/include/ludus/foundation/math/detail',
    'foundation/geometry/shaders', 'foundation/geometry/include/ludus/foundation/geometry/detail',
    'graphics/renderer/shaders', 'graphics/renderer/include/ludus/graphics/renderer',
    'graphics/renderer/include/ludus/graphics/renderer/detail', 'graphics/rhi/shaders',
    'content/scene_format/include/ludus/content/scene_format',
    'content/render_graph_format/include/ludus/content/render_graph_format',
    'content/render_graph_format/include/ludus/content/render_graph_format/detail',
)


def check(tool):
    roots = [ROOT / 'modules' / name for name in SEARCH]
    contracts = json.loads((DIRECTORY / 'public_imports.json').read_text(encoding='utf-8'))
    for path, contract in contracts.items():
        header = ' '.join((ROOT / path).read_text(encoding='utf-8').split())
        prelude = ''.join(line + '\n' for line in contract.get('prelude', []))
        for module, names in contract['exports'].items():
            declarations = reflect(tool, roots, module, prelude)
            for name in names:
                if name not in declarations:
                    raise TemplateError(f'{path}: {module} no longer exports {name}')
                for record in declarations[name]:
                    declaration = ' '.join(' '.join(spell(record)).split())
                    # Slang calls are positional. Keep the published LUSL named argument
                    # even though strict implementations prefix mutable parameters.
                    if module == 'scene_shader.slang' and declaration not in header:
                        declaration = declaration.replace('inout RayQueryContext inoutQueries',
                                                          'inout RayQueryContext queries')
                    if declaration not in header:
                        raise TemplateError(f'{path}: public import differs from {module}: {declaration}')
        for module, macros in contract.get('macros', {}).items():
            probe = ''.join(f'static const uint Probe_{name} = {macro};\n' for name, macro in macros.items())
            declarations = reflect(tool, roots, module, prelude, probe)
            for name, macro in macros.items():
                value = declarations['Probe_' + name][0]['value']
                if f'static const uint32 {name} = {value};' not in header:
                    raise TemplateError(f'{path}: {name} differs from {module} {macro} ({value})')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tool', required=True, type=Path)
    try:
        check(parser.parse_args().tool.resolve())
    except TemplateError as error:
        sys.exit(str(error))

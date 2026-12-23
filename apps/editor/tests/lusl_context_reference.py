"""Print the LUSL headers the build generates for shader manifests, as JSON, for comparison with the
Editor's in-process contexts (apps/editor/tests/render_graph_shader_assistance_tests.cpp).

usage: lusl_context_reference.py PYTHON_ROOT MANIFEST...
"""
import json
import sys


def main():
    sys.path.insert(0, sys.argv[1])
    from ludus_tools import render_graph_build as build
    from ludus_tools import render_graph_language as language

    def index(value, name):
        return {entry['id']: entry for entry in value.get(name, [])}

    def text(header):
        return '' if header is None else header.decode('utf-8')

    result = {}
    for manifest in sys.argv[2:]:
        with open(manifest, encoding='utf-8') as stream:
            value = json.load(stream)
        programs = index(value, 'programs')
        result[manifest] = {
            'settings': text(language.settings_header(value.get('settings', []))),
            'schemas': {program['source']: text(language.schema_header(
                program['source'], programs, index(value, 'schemas'), build, techniques=index(value, 'techniques')))
                for program in programs.values() if program['source'].endswith(language.LANGUAGE_SUFFIX)},
            'defines': {identity: language.configuration_arguments(language.configuration_values(program, build))
                        for identity, program in programs.items()},
        }
    json.dump(result, sys.stdout)


if __name__ == '__main__':
    main()

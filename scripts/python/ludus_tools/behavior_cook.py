"""Portable paired-compiler cook for opt-in Ludus::Behavior projects.

Thanks to Julien Hamaide, 'Automatic Lua Binding System', Game Programming
Gems 7, section 7.1, pp.503–516: generate inspectable bindings from an explicit
manifest. This original implementation generates SDK-only native wrappers and
strict Luau declarations; VM dispatch stays in the private generic adapter.
Only trusted project source and paired tools are accepted. No downloads or
engine-checkout imports occur. See docs/architecture/behavior-s4.md.
"""
from __future__ import annotations
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

MAX_DOCUMENT = 65536
IDENTIFIER = re.compile(r'[A-Za-z][A-Za-z0-9_]{0,62}')
ASSET = re.compile(r'[0-9a-f]{16}')
KINDS = {'uint32': ('Uint32', 'uint32', 'number'), 'bool': ('Boolean', 'bool', 'boolean'),
         'EntityRef': ('Entity', 'EntityRef', 'EntityRef'), 'AssetRef': ('Asset', 'AssetRef', 'AssetRef'),
         'WorldEntityRef': ('WorldEntity', 'EntityRef', 'WorldEntityRef')}
# Named references: scripts write these values as string literals that the cook collects and checks.
REFERENCES = ('AssetRef', 'WorldEntityRef')
# SceneCook owns the artifact kinds (IsArtifactKind in scene_assets.cpp) and the encoded catalog limit (limits.h).
ASSET_KINDS = ('lighting', 'license', 'material', 'mesh', 'scene', 'texture')
MAX_CATALOG_BYTES = 64 * 1024 * 1024
# ludus/content/content.h owns the resource ID length; World entity IDs share it.
MAX_REFERENCE_BYTES = 128
# Per-package capacities of ludus/runtime/behavior/references.h.
MAX_ASSET_REFERENCES = 64
MAX_WORLD_ENTITY_REFERENCES = 64
MAX_DIAGNOSTICS = 64
REFERENCE_ID = re.compile(r'[A-Za-z0-9](?:[A-Za-z0-9._/-]*[A-Za-z0-9])?')


def require(condition, message):
    if not condition: raise ValueError(message)


def closed(value, keys):
    require(type(value) is dict and set(value) == set(keys), 'unknown or missing fields')


def unique(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, 'duplicate JSON key')
        result[key] = value
    return result


def read_json(path):
    require(path.stat().st_size <= MAX_DOCUMENT, 'document exceeds 64 KiB')
    return json.loads(path.read_text(), object_pairs_hook=unique,
                      parse_constant=lambda _: (_ for _ in ()).throw(ValueError('nonfinite JSON')))


def integer(value, low=1, high=4294967295):
    require(type(value) is int and low <= value <= high, 'integer out of range')


def asset_alias(kind):
    """Luau type of an asset reference; a kind restriction gets its own type, such as MeshAssetRef."""
    return ('' if kind is None else kind.capitalize()) + 'AssetRef'


def luau_type(item):
    return asset_alias(item.get('kind')) if item['type'] == 'AssetRef' else KINDS[item['type']][2]


def is_reference_id(value):
    return type(value) is str and len(value) <= MAX_REFERENCE_BYTES and REFERENCE_ID.fullmatch(value) is not None


def name(value):
    require(type(value) is str and IDENTIFIER.fullmatch(value) and '__' not in value, 'invalid or reserved identifier')
    require(not re.fullmatch(r'Arguments[0-9]+',value), 'reserved generated identifier')
    require(value not in {'end', 'function', 'return', 'local', 'if', 'then', 'else', 'for', 'while', 'do',
                         'repeat', 'until', 'true', 'false', 'nil', 'and', 'or', 'not', 'break', 'continue',
                         'class', 'struct', 'namespace', 'template', 'auto', 'bool', 'int', 'void', 'default',
                         'State', 'Config', 'Event', 'Api', 'Contract', 'Record', 'Kind', 'Value',
                         'alignas', 'alignof', 'asm', 'bitand', 'bitor', 'catch', 'char', 'char8_t', 'char16_t',
                         'char32_t', 'compl', 'concept', 'const', 'consteval', 'constexpr', 'constinit', 'const_cast',
                         'co_await', 'co_return', 'co_yield', 'decltype', 'delete', 'double', 'dynamic_cast', 'enum',
                         'explicit', 'export', 'extern', 'float', 'friend', 'goto', 'inline', 'long', 'mutable', 'new',
                         'noexcept', 'not_eq', 'nullptr', 'operator', 'or_eq', 'private', 'protected', 'public',
                         'register', 'reinterpret_cast', 'requires', 'short', 'signed', 'sizeof', 'static',
                         'static_assert', 'static_cast', 'switch', 'this', 'thread_local', 'throw', 'try', 'typedef',
                         'typeid', 'typename', 'union', 'unsigned', 'using', 'virtual', 'volatile', 'wchar_t', 'xor',
                         'xor_eq', 'in', 'elseif', 'and_eq', 'uint32', 'EntityRef', *REFERENCES,
                         *(asset_alias(kind) for kind in ASSET_KINDS), 'ReferenceBindings', 'MakeDefaultConfig', 'transaction', 'arguments',
                         'record', 'value', 'Field', 'FieldSpec', 'Operation', 'Transaction', 'Outcome', 'Services', 'Status', 'Command', 'CommandStatus', 'CommandResult', 'Diagnostic', 'LuauProvider', 'NativeHandler', 'MakeConfig', 'MakeState', 'MakeEvent', 'TryReadConfig', 'TryReadState', 'TryReadEvent', 'SCHEMA', 'Operations', 'ConfigFields', 'StateFields', 'EventFields', 'PACKAGE'}, 'reserved identifier')


def fields(values, role):
    """Validate one record's fields; role is config, state, event or arguments."""
    require(type(values) is list and len(values) <= 16, 'field capacity')
    ids, names = set(), set()
    for value in values:
        require(type(value) is dict, 'field required')
        kind = value.get('type')
        require(type(kind) is str and kind in KINDS, 'unsupported field kind')
        integer(value.get('id')); name(value.get('name'))
        require(value['id'] not in ids and value['name'] not in names, 'duplicate field identity/name')
        ids.add(value['id']); names.add(value['name'])
        if kind == 'uint32':
            closed(value, ('id', 'name', 'type', 'min', 'max', 'default'))
            integer(value['min'], 0); integer(value['max'], value['min'])
            integer(value['default'], value['min'], value['max'])
        elif kind == 'bool':
            closed(value, ('id', 'name', 'type', 'default'))
            require(type(value['default']) is bool, 'boolean default required')
        elif kind in REFERENCES:
            require(role in ('config', 'arguments'), kind + ' fields are limited to config/operation arguments')
            keys = ['id', 'name', 'type']
            if kind == 'AssetRef' and 'kind' in value:
                require(value['kind'] in ASSET_KINDS, 'asset kind must be one of ' + ', '.join(ASSET_KINDS))
                keys.append('kind')
            if role == 'config':
                keys.append('default')
                require(is_reference_id(value.get('default')), 'reference default must be an asset or World entity ID')
            closed(value, keys)
        else:
            closed(value, ('id', 'name', 'type'))
            require(role in ('event', 'arguments'), 'entity fields are limited to events/operation arguments')


def contract(path):
    value = read_json(path)
    closed(value, ('version', 'namespace', 'config', 'state', 'event', 'operations'))
    integer(value['version'], 1, 1)
    require(type(value['namespace']) is str and len(value['namespace']) <= 128, 'namespace required')
    for part in value['namespace'].split('::'): name(part)
    for role in ('config', 'state', 'event'): fields(value[role], role)
    require(value['state'], 'declared state required')
    require(type(value['operations']) is list and len(value['operations']) <= 16, 'operation capacity')
    ids, names = set(), set()
    for op in value['operations']:
        closed(op, ('id', 'name', 'phase', 'capability', 'arguments'))
        integer(op['id']); name(op['name']); integer(op['phase'], 1, 255)
        integer(op['capability'], 1, (1 << 64) - 1)
        require(op['id'] not in ids and op['name'] not in names, 'duplicate operation identity/name')
        ids.add(op['id']); names.add(op['name'])
        fields(op['arguments'], 'arguments')
        require(len(op['arguments']) <= 4, 'argument capacity')
    return value


def sha(data): return hashlib.sha256(data).hexdigest()


def canonical(value): return json.dumps(value, sort_keys=True, separators=(',', ':')).encode()


def reference_fields(schema):
    """Every contract field and argument whose value is a named reference."""
    items = schema['config'] + [argument for op in schema['operations'] for argument in op['arguments']]
    return [item for item in items if item['type'] in REFERENCES]


def reference_aliases(schema):
    """Luau reference types that the contract uses, in a stable order. Empty for a contract without them."""
    return sorted({luau_type(item) for item in reference_fields(schema)})


def reference_defaults(schema, kind):
    """Distinct config defaults in declaration order. They lead the package table, so the contract fixes their index."""
    return list(dict.fromkeys(item['default'] for item in schema['config'] if item['type'] == kind))


def specs(schema, items):
    output = []
    for item in items:
        kind = item['type']
        if kind in REFERENCES:
            index = reference_defaults(schema, kind).index(item['default']) + 1 if 'default' in item else 0
            restriction = f',"{item["kind"]}"' if 'kind' in item else ''
            output.append('{'+f'{item["id"]},"{item["name"]}",Kind::{KINDS[kind][0]},0,0,{index}{restriction}'+'}')
            continue
        low, high, default = (item['min'], item['max'], item['default']) if kind == 'uint32' else (0, int(kind == 'bool'), int(item.get('default', 0)))
        output.append('{'+f'{item["id"]},"{item["name"]}",Kind::{KINDS[kind][0]},{low},{high},{default}'+'}')
    return ',\n'.join(output)


DEBUG_API = "{Print: (string) -> (), Watch: (string, string, number | boolean | string, string?) -> (), Clear: (string) -> ()}"


def value_literal(kind, expression):
    """C++ aggregate for a behavior Value of the given kind."""
    if kind in ('Entity', 'WorldEntity'):
        return '{Kind::' + kind + ',0,' + expression + '}'
    return '{Kind::' + kind + ',' + (expression + '.Index' if kind == 'Asset' else f'static_cast<uint32>({expression})') + ',{}}'


CHECKED_BY = ('the cook checks it against the content catalog.', 'the game checks it when the World loads.')


def describe_alias(alias, article=True):
    """Reader-facing name of a reference type, for diagnostics."""
    if alias == 'WorldEntityRef':
        return ('a ' if article else '') + 'World entity ID'
    kind = alias.removesuffix('AssetRef').lower()
    text = (kind + ' ' if kind else '') + 'asset ID'
    return (('an ' if text[0] in 'aeiou' else 'a ') if article else '') + text


def capitalize(text):
    return text[0].upper() + text[1:]


def generate(value):
    digest = sha(canonical(value))
    header = '// Generated project contract. Thanks to Julien Hamaide, Automatic Lua Binding System,\n// Game Programming Gems 7, section 7.1, pp.503-516; explicit schemas and ordinary wrappers.\n#pragma once\n#include <ludus/runtime/behavior/behavior.h>\nnamespace '+value['namespace']+' {\nusing namespace ludus::runtime::behavior;\n'
    definitions = '--!strict\ntype EntityRef = { __opaque: "EntityRef" }\ntype CommandResult = {Status: "Accepted" | "InvalidValue" | "InvalidEntity" | "InvalidPhase" | "MissingCapability" | "CapacityExceeded", Token: number}\n'
    for alias in reference_aliases(value):
        definitions += f'-- {capitalize(describe_alias(alias, article=False))}. Write it as a string literal; {CHECKED_BY[alias == "WorldEntityRef"]}\ntype {alias} = string\n'
    bound = [item for item in value['config'] if item['type'] == 'WorldEntityRef']
    if bound:
        header = header.replace('#include <ludus/runtime/behavior/behavior.h>\n', '#include <ludus/runtime/behavior/behavior.h>\n#include <ludus/runtime/behavior/references.h>\n')
    for role in ('config', 'state', 'event'):
        items = value[role]
        title = role.capitalize()
        header += f'/// Project-generated typed {role} values.\nstruct {title} {{\n'
        definitions += 'type '+title+' = {\n'
        for item in items:
            cxx = KINDS[item['type']][1]
            default = '{}' if cxx == 'EntityRef' else str(item.get('default', 0)).lower()
            if item['type'] == 'AssetRef':
                default = '{' + str(reference_defaults(value, 'AssetRef').index(item['default']) + 1) + '}'
            header += f'    {cxx} {item["name"]} = {default};\n'
            definitions += f'    {item["name"]}: {luau_type(item)},\n'
        header += '};\n'
        definitions += '}\n'
        header += f'/// Copies typed {role} values into the declared record.\ninline Record Make{title}(const {title}& value) noexcept {{ (void)value; Record record; record.Count={len(items)};\n'
        for i, item in enumerate(items):
            kind = KINDS[item['type']][0]
            data = value_literal(kind, 'value.'+item['name'])
            header += f'    record.Items[{i}]={{'+str(item['id'])+','+data+'};\n'
        header += '    return record; }\n'
        header += f'/// Reads an exact typed {role} record; preserves output on failure.\ninline bool TryRead{title}(const Record& record, {title}& output) noexcept {{\n'
        header += f'    if(record.Count!={len(items)}) return false;\n    {title} candidate;\n'
        for item in items:
            kind=KINDS[item['type']][0]; member=item['name']; slot='field_'+member
            header += f'    const Value* {slot}=nullptr;\n    for(uint32 i=0;i<record.Count;++i) if(record.Items[i].Id=={item["id"]}) {{ if({slot}) return false; {slot}=&record.Items[i].Data; }}\n'
            header += f'    if(!{slot} || {slot}->Type!=Kind::{kind}) return false;\n'
            if kind in ('Entity', 'WorldEntity'):
                header += f'    if({slot}->Scalar!=0) return false;\n    candidate.{member}={slot}->Entity;\n'
            else:
                low,high={'Uint32': lambda: (item['min'],item['max']), 'Boolean': lambda: (0,1),
                          'Asset': lambda: (1,MAX_ASSET_REFERENCES)}[kind]()
                header += f'    if({slot}->Scalar<{low}U || {slot}->Scalar>{high}U || {slot}->Entity.World || {slot}->Entity.Session || {slot}->Entity.Execution || {slot}->Entity.Slot || {slot}->Entity.Generation) return false;\n'
                header += f'    candidate.{member}='+ {'Boolean': f'{slot}->Scalar!=0', 'Asset': '{'+slot+'->Scalar}'}.get(kind, f'{slot}->Scalar')+';\n'
        header += '    output=candidate; return true; }\n'

        header += f'inline constexpr FieldSpec {title}Fields[] = {{\n'+specs(value, items)+'\n};\n' if items else ''
    if bound:
        header += '/// Declared configuration with its World entities resolved by the loaded World.\ninline Config MakeDefaultConfig(const ReferenceBindings& references) noexcept {\n    Config value;\n'
        for item in bound:
            header += f'    value.{item["name"]}=references.GetWorldEntity({reference_defaults(value, "WorldEntityRef").index(item["default"]) + 1});\n'
        header += '    return value; }\n'
    definitions += 'type Api = {\n'
    for index, op in enumerate(value['operations']):
        header += f'inline constexpr FieldSpec Arguments{index}[] = {{\n'+specs(value, op['arguments'])+'\n};\n' if op['arguments'] else ''
        signature = ','.join(KINDS[a['type']][1]+' '+a['name'] for a in op['arguments'])
        header += f'/// Stages operation {op["id"]}; shared phase/capability/reference checks apply.\ninline CommandResult {op["name"]}(Transaction& transaction'+(','+signature if signature else '')+') noexcept {\n'
        if op['arguments']:
            data=[]
            for a in op['arguments']:
                kind=KINDS[a['type']][0]
                data.append(value_literal(kind, a['name']))
            header += '    const Value arguments[]={'+','.join(data)+'};\n'
        header += f'    return transaction.Request({op["id"]},'+('arguments' if op['arguments'] else '{}')+'); }\n'
        definitions += f'    {op["name"]}: ('+','.join(luau_type(a) for a in op['arguments'])+') -> CommandResult,\n'
    definitions += '}\n'
    if value['operations']:
        header += 'inline constexpr Operation Operations[] = {\n'
        for i, op in enumerate(value['operations']):
            header += '{'+f'{op["id"]},"{op["name"]}",{op["phase"]},{op["capability"]}ULL,'+(f'Arguments{i}' if op['arguments'] else '{}')+'},\n'
        header += '};\n'
    line_offset = definitions.count('\n') - 1
    header += '/// Immutable generated contract; its storage has static lifetime.\ninline const Contract SCHEMA = {'+'"'+digest+'",'+','.join(role.capitalize()+'Fields' if value[role] else '{}' for role in ('config','state','event'))+','+('Operations' if value['operations'] else '{}')+','+str(line_offset)+'};\n}\n'
    return digest, header, definitions


# The binding reference belongs to the hosted sample contract. A similarly
# spelled operation in a different schema does not inherit the example.
DOOR_SAMPLE_CONTRACT = "f42652ae8e5906a246644fd004238578eb206c00cb16c1cc90be1330a460263b"
DOOR_EXAMPLE = "architecture/behavior-s4.md#runtime-ownership-and-effects"


def editor_definitions(contract_path, profile_path=None):
    """Use the cook's schema and declarations, exported into the LSP environment."""
    digest, _, definitions = generate(contract(contract_path))
    example = DOOR_EXAMPLE if digest == DOOR_SAMPLE_CONTRACT else ""
    profile = read_profile(profile_path)["profile"] if profile_path is not None else ""
    if profile:
        definitions += f"-- Target profile: {profile}\n"
    if example:
        definitions = definitions.replace("    RequestDoorOpen:", f"    --- Open Binding example for the offline SDK reference. {example}\n    RequestDoorOpen:")
    return {
        "contract": digest,
        "definitions": re.sub(r"^type ", "export type ", definitions, flags=re.MULTILINE) + f"declare Debug: {DEBUG_API}\n",
        "example": example,
        "profile": profile,
    }


# Reuse the S2 literal-import lexer: comments/strings never manufacture imports.
def tokens(text):
    """Lex comments/strings so import-looking text cannot manufacture dependencies."""
    result, index = [], 0
    while index < len(text):
        start = index
        if text[index].isspace():
            index += 1
            continue
        comment = text.startswith("--", index)
        if comment:
            index += 2
        long = re.match(r"\[(=*)\[", text[index:])
        if long:
            end = text.find("]" + long[1] + "]", index + len(long[0]))
            require(end >= 0, "unterminated long string/comment")
            index = end + len(long[1]) + 2
            if not comment: result.append(("string", text[start:index], start, index))
            continue
        if comment:
            end = text.find("\n", index)
            index = len(text) if end < 0 else end + 1
            continue
        if text[index] in "\"'":
            quote = text[index]
            index += 1
            while index < len(text) and text[index] != quote:
                index += 2 if text[index] == "\\" else 1
            require(index < len(text), "unterminated string")
            index += 1
            result.append(("string", text[start:index], start, index))
            continue
        require(text[index] != "`", "backtick interpolation is unsupported by the literal-import profile")
        word = re.match(r"[A-Za-z_][A-Za-z0-9_]*", text[index:])
        if word:
            index += len(word[0])
            result.append(("word", word[0], start, index))
        else:
            index += 1
            result.append(("symbol", text[start:index], start, index))
    return result


def literal_text(lexeme):
    """Contents of a string lexeme. Escape sequences stay unexpanded, so they never spell an identity."""
    opening = re.match(r"\[(=*)\[", lexeme)
    if not opening:
        return lexeme[1:-1]
    # Thanks to Roblox/Luau contributors, Ast/src/Lexer.cpp,
    # Lexer::fixupMultilineString: align delimiters and first-line/EOL
    # handling with the reviewed compiler, without copying its code.
    # https://github.com/luau-lang/luau/blob/1eca9fda3e4753a1592000f6cfdf659aaa778b7d/Ast/src/Lexer.cpp#L1282
    return lexeme[len(opening[0]):-(len(opening[1])+2)].replace("\r\n", "\n").removeprefix("\n")


def imports(text):
    scanned = tokens(text)
    result = []
    for index, token in enumerate(scanned):
        if token[:2] != ("word", "require"): continue
        require(index + 1 < len(scanned) and
                (index == 0 or scanned[index-1][1] not in (".", ":")),
                "require must use one literal asset identity")
        if scanned[index+1][0] == "string":
            literal = scanned[index+1]
        else:
            require(index + 3 < len(scanned) and scanned[index+1][1] == "(" and
                    scanned[index+2][0] == "string" and scanned[index+3][1] == ")",
                    "require must use one literal asset identity")
            literal = scanned[index+2]
        identity = literal_text(literal[1])
        require(re.fullmatch(r"[0-9a-f]{16}", identity) and int(identity, 16), "invalid import identity")
        result.append((identity, literal[2], literal[3]))
    return result


def graph_module():
    if __package__:
        from . import behavior_graph
    else:
        import behavior_graph
    return behavior_graph


def check_graph_contract(schema):
    # The first useful visual vocabulary stays deliberately bounded. Generated
    # bindings still resolve declared state by the project's stable field IDs.
    state = {f['name']: f['type'] for f in schema['state']}
    event = {f['name']: f['type'] for f in schema['event']}
    operation = next((op for op in schema['operations'] if op['id'] == 200), None)
    require(state.get('Interactions') == 'uint32' and state.get('OpenRequested') == 'bool' and
            event.get('Amount') == 'uint32' and event.get('Target') == 'EntityRef' and
            operation is not None and operation['name'] == 'RequestDoorOpen' and
            [f['type'] for f in operation['arguments']] == ['EntityRef', 'uint32'],
            'sequence vocabulary requires Interactions/OpenRequested, Target/Amount and operation 200 RequestDoorOpen')


class AuthoredError(ValueError):
    """Rejected authored source, with the diagnostics that locate each cause."""

    def __init__(self, diagnostics):
        super().__init__("\n".join(f'{item["file"]}:{item["line"]}:{item["column"]}: {item["message"]}'
                                   for item in diagnostics))
        self.diagnostics = diagnostics


def authored_diagnostic(path, text, digest, position, message):
    return {"file": path, "source": digest, "line": text.count("\n", 0, position) + 1,
            "column": position - text.rfind("\n", 0, position), "message": message}


def write_editor_diagnostic(diagnostic):
    print("LUDUS_BEHAVIOR_DIAGNOSTIC " + json.dumps(diagnostic), file=sys.stderr)


def package(path):
    value = read_json(path)
    closed(value, ('version', 'programs')); integer(value['version'], 1, 1)
    require(type(value['programs']) is list and 1 <= len(value['programs']) <= 8, 'program capacity')
    by_id = {}
    root = path.parent.resolve()
    for program in value['programs']:
        graph = 'graph' in program
        closed(program, ('asset', 'revision', 'graph' if graph else 'source', 'entrypoint', 'imports'))
        require(type(program['asset']) is str and ASSET.fullmatch(program['asset']) and int(program['asset'],16), 'asset identity')
        require(program['asset'] not in by_id, 'duplicate asset')
        integer(program['revision'], 1, (1 << 64) - 1)
        require(type(program['entrypoint']) is bool, 'entrypoint flag')
        require(type(program['imports']) is list and len(program['imports']) <= 8 and all(type(i) is str and ASSET.fullmatch(i) for i in program['imports']) and len(set(program['imports'])) == len(program['imports']), 'import capacity/identity')
        authored = program['graph' if graph else 'source']
        require(type(authored) is str and not Path(authored).is_absolute(), 'project-relative source path required')
        source = (root / authored).resolve()
        require(source.is_relative_to(root) and source.suffix == ('.json' if graph else '.luau') and source.is_file(), 'source escapes project or is missing')
        require(source.stat().st_size <= 131072, 'source capacity')
        text = source.read_text()
        maps = []
        authored_hash = sha(text.encode())
        if graph:
            require(program['entrypoint'] and not program['imports'], 'sequence must be an import-free entrypoint')
            document = graph_module().parse(text)
            authored_hash = graph_module().executable(document)
            text, maps = graph_module().lower(document, 'Event')
        require(text.startswith('--!strict\n'), 'strict source required')
        literal_imports = imports(text)
        for asset, start, _ in literal_imports:
            if asset not in program['imports']:
                raise AuthoredError([authored_diagnostic(
                    authored, text, authored_hash, start,
                    f'Import {asset} is undeclared. Add its module to the package and imports, '
                    'or replace the identity with a declared module.')])
        actual = {asset for asset, _, _ in literal_imports}
        require(actual == set(program['imports']), 'declared import closure differs from literal source imports')
        program = dict(program, text=text, maps=maps, authored=authored_hash)
        by_id[program['asset']] = program
    require(any(p['entrypoint'] for p in by_id.values()), 'entrypoint required')
    result, visiting, visited = [], set(), set()
    def visit(asset):
        require(type(asset) is str and asset in by_id, 'missing import')
        require(asset not in visiting, 'import cycle')
        if asset in visited: return
        visiting.add(asset)
        for dep in sorted(by_id[asset]['imports']):
            require(dep in by_id and not by_id[dep]['entrypoint'], 'imports require a module')
            visit(dep)
        visiting.remove(asset); visited.add(asset); result.append(by_id[asset])
    for asset in sorted(by_id): visit(asset)
    return result


def read_catalog(path):
    """Map each resource ID of a project content catalog (assets/catalog.json) to its kind."""
    require(path.is_file(), f'Missing content catalog {path}. Import or cook the project assets first.')
    with path.open('rb') as stream:
        data = stream.read(MAX_CATALOG_BYTES + 1)
    require(len(data) <= MAX_CATALOG_BYTES, 'content catalog exceeds 64 MiB')
    catalog = json.loads(data, object_pairs_hook=unique)
    require(type(catalog) is dict and catalog.get('version') == 1 and type(catalog.get('resources')) is dict,
            f'Invalid content catalog {path}. Cook the project assets again.')
    kinds = {}
    for identity, record in catalog['resources'].items():
        require(type(record) is dict and record.get('kind') in ASSET_KINDS, f'Invalid content catalog record {identity}')
        kinds[identity] = record['kind']
    return kinds


def script_strings(programs):
    return {literal_text(token[1]) for program in programs for token in tokens(program['text']) if token[0] == 'string'}


def named_assets(schema, programs, catalog):
    """Catalog entries that the sources or contract could name, or None when the contract has no asset types.

    Only these reach the cook key: importing an unrelated asset keeps a completed cook.
    """
    if not any(alias != 'WorldEntityRef' for alias in reference_aliases(schema)):
        return None
    candidates = script_strings(programs).union(reference_defaults(schema, 'AssetRef'))
    return {identity: catalog[identity] for identity in sorted(candidates) if identity in (catalog or {})}


def cook_key(schema, programs, profile, assets=None):
    named = {} if assets is None else {'assets': assets}
    return sha(canonical({**named, 'schema': schema, 'programs': programs, 'profile': profile,
                         'generator': sha(Path(__file__).read_bytes()), 'graph_generator': sha(Path(graph_module().__file__).read_bytes()), 'options': 'interpreter-o1-g2'}))



# The paired analyzer's default diagnostic formatter reports one-based lines
# and byte columns against the temporary analysis view.
ANALYZER_LOCATION = re.compile(r'(?:^|[/\\])([0-9a-f]{16})\.luau\((\d+),(\d+)\):\s*(.+)')


def analyzer_records(stderr):
    """Yield one location match and its whole message; the analyzer wraps long types onto further lines."""
    match, message = None, []
    for line in stderr.decode(errors="replace").splitlines():
        found = ANALYZER_LOCATION.search(line)
        if found is None:
            message.append(line.strip())
            continue
        if match is not None:
            yield match, " ".join(message)
        match, message = found, [found[4]]
    if match is not None:
        yield match, " ".join(message)


def map_analyzer_errors(stderr, programs, prefix_lines):
    by_asset = {program["asset"]: program for program in programs}
    for match, message in analyzer_records(stderr):
        if match[1] not in by_asset:
            continue
        program = by_asset[match[1]]
        line = int(match[2]) - prefix_lines + 1
        text_lines = program["text"].split("\n")
        if line <= 1 or line > len(text_lines):
            continue
        diagnostic = {"file": program.get("graph", program.get("source")),
                      "source": program["authored"], "line": line, "column": 0,
                      "message": message[:2048]}
        if "graph" in program:
            spans = [span for span in program["maps"] if span["line"] <= line]
            if spans:
                diagnostic["node"] = spans[-1]["node"]
            yield diagnostic
            continue
        # Analysis adds ./ to literal module identities. Map the shifted byte
        # columns back to authored text before converting to Unicode scalars.
        views = text_lines[line - 1]
        source_start = sum(len(part) + 1 for part in text_lines[:line - 1])
        shifts = [start - source_start for _, start, _ in imports(program["text"])
                  if source_start <= start < source_start + len(views)]
        byte_column = int(match[3]) - 1
        for start in reversed(shifts):
            threshold = len(views[:start + 1].encode())
            if byte_column >= threshold:
                byte_column = max(threshold, byte_column - 2)
        diagnostic["column"] = len(views.encode()[:byte_column].decode(errors="ignore")) + 1
        yield diagnostic


# A singleton that no script can spell by accident stands in for each reference type. Strict analysis then
# reports every literal that reaches a reference, through locals, tables and returns as well as direct arguments.
SENTINEL = re.compile(r'"<ludus:([A-Za-z]+)>"')
MISMATCH = re.compile(r"Expected this to be:?\s+'(.*?)',?\s+but got\s+'(.*)'")
LITERAL = re.compile(r'"((?:[^"\\]|\\.)*)"')


def retype(definitions, types):
    """Replace the published string aliases by checked types without moving a line."""
    for alias, checked in types.items():
        published = f'type {alias} = string\n'
        require(definitions.count(published) == 1, 'reference alias is missing from the definitions')
        definitions = definitions.replace(published, f'type {alias} = {checked}\n')
    return definitions


def analyze(programs, definitions, directory, analyzer):
    """Run strict analysis on every program and return each result with its authored prefix length."""
    # Only the analyzer needs a stand-in for the host global. Keep compiled line numbers
    # unchanged and never shadow the read-only VM table in the actual program.
    prefix = definitions + f"local Debug: {DEBUG_API} = nil :: any\nlocal _hostDebug = Debug\n"
    directory.mkdir()
    for program in programs:
        view = program['text']
        for asset, start, end in reversed(imports(view)):
            view = view[:start]+'"./'+asset+'"'+view[end:]
        # Exact text on every host: newline translation would change long-string literals.
        (directory/(program['asset']+'.luau')).write_text(prefix+view.removeprefix('--!strict\n'), newline='')
    # Run beside the analysis copies: relative './asset' requires resolve there, also
    # when the output lies on another Windows drive than the working directory.
    results = [subprocess.run([str(analyzer.resolve()), '--mode=strict', program['asset']+'.luau'],
                              capture_output=True, timeout=30, cwd=directory) for program in programs]
    for source in directory.iterdir(): source.unlink()
    directory.rmdir()
    return results, prefix.count('\n')


def reject_reference_casts(programs, aliases):
    """The analyzer accepts a cast from any string, which would hide the name from the check."""
    diagnostics = []
    for program in programs:
        scanned = tokens(program['text'])
        for first, second, third in zip(scanned, scanned[1:], scanned[2:]):
            if first[1] == ':' and second[1] == ':' and first[3] == second[2] and third[1] in aliases:
                diagnostics.append(authored_diagnostic(
                    program.get('graph', program.get('source')), program['text'], program['authored'], first[2],
                    f'A cast to {third[1]} hides the name from the cook. Remove the cast and write '
                    f'{describe_alias(third[1])} as a string literal.'))
    if diagnostics: raise AuthoredError(diagnostics)


def asset_problem(identity, alias, assets, catalog):
    """Explain why an asset name is not usable as `alias`, or return None."""
    kind = assets.get(identity)
    expected = alias.removesuffix('AssetRef').lower()
    if kind is not None and expected in ('', kind):
        return None
    if kind is not None:
        return f'Asset "{identity}" is a {kind}, but this reference needs {describe_alias(alias)}. Choose a {expected}.'
    if catalog is None:
        return (f'{capitalize(describe_alias(alias, article=False))} "{identity}" cannot be checked without a content catalog. '
                'Pass --catalog assets/catalog.json, or CATALOG to ludus_cook_behaviors.')
    known = [candidate for candidate in catalog if expected in ('', catalog[candidate])]
    close = difflib.get_close_matches(identity, known, n=1, cutoff=0.8)
    repair = f'Did you mean "{close[0]}"?' if close else \
        'Import the asset, or use an ID from the content catalog (assets/catalog.json).'
    return f'Unknown {describe_alias(alias, article=False).removesuffix(" ID")} "{identity}". {repair}'


def resolve_references(schema, programs, definitions, assets, catalog, analyze_with):
    """Collect every named reference with its first location, check assets, and return the narrowed Luau types."""
    aliases = reference_aliases(schema)
    result = {'assets': [], 'entities': []}
    if not aliases:
        return result, {}, {}
    reject_reference_casts(programs, aliases)
    if any(alias != 'WorldEntityRef' for alias in aliases):
        for item in schema['config']:
            problem = asset_problem(item['default'], luau_type(item), assets, catalog) if item['type'] == 'AssetRef' else None
            require(problem is None, f'Contract config {item["name"]}: {problem}')
    probes, prefix_lines = analyze_with(retype(definitions, {alias: f'"<ludus:{alias}>"' for alias in aliases}))
    written = script_strings(programs)
    source_assets = {program.get('graph', program.get('source')): program['asset'] for program in programs}
    literals, untyped, diagnostics, seen = {alias: [] for alias in aliases}, {}, [], set()
    for probe in probes:
        for diagnostic in map_analyzer_errors(probe.stderr + probe.stdout, programs, prefix_lines):
            location = (diagnostic['file'], diagnostic['line'], diagnostic['column'])
            mismatch = MISMATCH.search(diagnostic['message'])
            alias = SENTINEL.fullmatch(mismatch[1]) if mismatch else None
            if alias is None or location in seen:
                continue
            seen.add(location)
            literal = LITERAL.fullmatch(mismatch[2])
            if literal is None:
                untyped[location] = f'Expected {describe_alias(alias[1])} written as a string literal, but got {mismatch[2]}.'
                continue
            if SENTINEL.fullmatch(mismatch[2]):
                continue
            identity = literal[1]
            if not is_reference_id(identity) or identity not in written:
                problem = f'"{identity}" is not {describe_alias(alias[1])}. Use letters, digits, ".", "_", "-" and "/", ' \
                          'and write the ID without escape sequences.'
            else:
                problem = None if alias[1] == 'WorldEntityRef' else asset_problem(identity, alias[1], assets, catalog)
            if problem is not None:
                diagnostics.append(dict(diagnostic, message=problem))
            else:
                literals[alias[1]].append((identity, location))
    if diagnostics: raise AuthoredError(diagnostics)
    entities = {identity: {'id': identity, 'asset': '0'*16, 'source': 'config.'+next(
        item['name'] for item in schema['config'] if item.get('default') == identity and item['type'] == 'WorldEntityRef'),
        'line': 0, 'column': 0} for identity in reference_defaults(schema, 'WorldEntityRef')}
    for identity, (source, line, column) in literals.get('WorldEntityRef', []):
        entities.setdefault(identity, {'id': identity, 'asset': source_assets[source], 'source': source,
                                       'line': line, 'column': column})
    result['entities'] = list(entities.values())
    names = dict.fromkeys(reference_defaults(schema, 'AssetRef'))
    names.update(dict.fromkeys(identity for alias in aliases if alias != 'WorldEntityRef' for identity, _ in literals[alias]))
    result['assets'] = [{'id': identity, 'kind': assets[identity]} for identity in names]
    require(len(result['assets']) <= MAX_ASSET_REFERENCES and len(result['entities']) <= MAX_WORLD_ENTITY_REFERENCES,
            f'A package names at most {MAX_ASSET_REFERENCES} assets and {MAX_WORLD_ENTITY_REFERENCES} World entities. '
            f'This one names {len(result["assets"])} and {len(result["entities"])}; split the package.')
    # The narrowed types admit exactly the collected names, so the final analysis proves that nothing else
    # reaches a reference. An asset type without a kind also accepts every kind-restricted name.
    types = {}
    for alias in aliases:
        kind = alias.removesuffix('AssetRef').lower()
        known = [item['id'] for item in result['entities']] if alias == 'WorldEntityRef' else \
            [item['id'] for item in result['assets'] if kind in ('', item['kind'])]
        types[alias] = ' | '.join(f'"{identity}"' for identity in known) or 'never'
    return result, types, untyped


def reference_table(references):
    """Encode the package's trailing little-endian reference table, or no bytes when it names nothing."""
    if not references['assets'] and not references['entities']:
        return b''
    table = bytearray(struct.pack('<II', len(references['assets']), len(references['entities'])))
    for item in references['assets']:
        identity, kind = item['id'].encode(), item['kind'].encode()
        table += struct.pack('<II', len(identity), len(kind)) + identity + kind
    for item in references['entities']:
        identity, source = item['id'].encode(), item['source'].encode()
        table += struct.pack('<QIIII', int(item['asset'], 16), item['line'], item['column'], len(identity), len(source))
        table += identity + source
    return bytes(table)


def read_profile(profile_path):
    profile = read_json(profile_path)
    closed(profile, ('version', 'profile', 'compiler', 'analyzer'))
    integer(profile['version'], 1, 1)
    for key in ('profile', 'compiler', 'analyzer'):
        require(type(profile[key]) is str and re.fullmatch('[0-9a-f]{64}', profile[key]),
                'invalid paired tool profile')
    return profile


def cook(contract_path, package_path, output, profile_path, compiler, analyzer, catalog_path=None):
    schema = contract(contract_path)
    programs = package(package_path)
    if any('graph' in p for p in programs): check_graph_contract(schema)
    profile = read_profile(profile_path)
    require(sha(compiler.read_bytes()) == profile['compiler'] and sha(analyzer.read_bytes()) == profile['analyzer'], 'stale or modified paired host tools')
    digest, header, definitions = generate(schema)
    catalog = read_catalog(catalog_path) if catalog_path is not None else None
    assets = named_assets(schema, programs, catalog)
    key = cook_key(schema, programs, profile, assets)
    output.mkdir(parents=True, exist_ok=True)
    destination = output / key
    if destination.exists():
        evidence = read_json(destination/'evidence.json')
        require(evidence['key']==key and evidence['outputs']=={p.name:sha(p.read_bytes()) for p in destination.iterdir() if p.name!='evidence.json'}, 'modified completed cook')
    else:
        with tempfile.TemporaryDirectory(dir=output) as temporary:
            directory = Path(temporary)
            body = bytearray()
            results = []
            sources = directory / 'sources'; sources.mkdir()
            analyze_with = lambda checked: analyze(programs, checked, directory / 'analysis', analyzer)
            references, types, untyped = resolve_references(schema, programs, definitions, assets, catalog, analyze_with)
            analyses, prefix_lines = analyze_with(retype(definitions, types))
            for program, analyzed in zip(programs, analyses):
                source = sources / (program['asset']+'.luau')
                source.write_text(definitions + program['text'].removeprefix('--!strict\n'), newline='')
                if analyzed.returncode != 0:
                    for index, diagnostic in enumerate(map_analyzer_errors(analyzed.stderr + analyzed.stdout, programs,
                                                                           prefix_lines)):
                        if index >= MAX_DIAGNOSTICS:
                            break
                        location = (diagnostic['file'], diagnostic['line'], diagnostic['column'])
                        write_editor_diagnostic(dict(diagnostic, message=untyped.get(location, diagnostic['message'])))
                    analyzed.check_returncode()
                code = subprocess.run([str(compiler), '--binary','-O1','-g2',str(source)], check=True, capture_output=True, timeout=30).stdout
                require(code and code[0]!=0 and len(code)<=262144, 'paired compilation failed')
                dependency_ids = [int(i,16) for i in program['imports']]
                body.extend(struct.pack('<QQII8Q',int(program['asset'],16),program['revision'],len(code),len(dependency_ids)|(0x100 if program['entrypoint'] else 0),*(dependency_ids+[0]*(8-len(dependency_ids)))))
                body.extend(code)
                results.append({'asset':program['asset'],'source':sha(program['text'].encode()),'authored':program['authored'],'bytecode':sha(code),'bytes':len(code),'first_line':definitions.count('\n')+1,'path':program.get('graph',program.get('source')),'maps':[dict(span,compiled_line=span['line']+definitions.count('\n')-1) for span in program['maps']]})
                if 'graph' in program:
                    # Publish the exact numbered source passed to the compiler, without its temporary path.
                    generated = f"generated-{program['asset']}.luau"
                    (directory / generated).write_bytes(source.read_bytes())
                    results[-1]['generated'] = generated
            # The header's last word is the size of the reference table after the programs; zero without one.
            table = reference_table(references)
            data = b'LUDS4PK\0'+struct.pack('<II',1,120+len(body)+len(table))+bytes.fromhex(profile['profile']+digest+key)+struct.pack('<II',len(programs),len(table))+body+table
            require(len(data)<=2*1024*1024,'package capacity')
            # Intermediate compiler paths are deliberately excluded from publication.
            for source in sources.iterdir(): source.unlink()
            sources.rmdir()
            (directory/'contract.h').write_text(header)
            (directory/'contract.d.luau').write_text(definitions)
            (directory/'behavior.lupack').write_bytes(data)
            embedded='#pragma once\n#include <ludus/foundation/base/types.h>\nnamespace '+schema['namespace']+' {\ninline constexpr ludus::foundation::uint8 PACKAGE[] = {\n'
            embedded+='\n'.join('    '+','.join(str(b) for b in data[i:i+16])+',' for i in range(0,len(data),16))+'\n};\ninline constexpr char PACKAGE_KEY[] = \"'+key+'\";\n}\n'
            (directory/'package.h').write_text(embedded)
            maps_header='#pragma once\n#include <ludus/foundation/base/types.h>\nnamespace '+schema['namespace']+' {\nstruct SourceSpan { ludus::foundation::uint64 Asset; ludus::foundation::int32 Line; const char* Node; };\ninline constexpr SourceSpan SOURCE_SPANS[] = {\n'
            for program in results:
                for span in program['maps']:
                    maps_header+='    {0x'+program['asset']+'ULL,'+str(span['compiled_line'])+',"'+span['node']+'"},\n'
            maps_header+='    {0,0,""},\n};\n}\n'
            (directory/'debug_maps.h').write_text(maps_header)
            evidence={'version':1,'key':key,'contract':digest,'profile':profile,'programs':results,'references':references,
                      'outputs':{p.name:sha(p.read_bytes()) for p in directory.iterdir()}}
            (directory/'evidence.json').write_text(json.dumps(evidence,sort_keys=True)+'\n')
            directory.rename(destination)
    # Build consumers include forwarding headers only after the cook target completes.
    for filename in ('contract.h','package.h','debug_maps.h'):
        with tempfile.NamedTemporaryFile(mode='w', dir=output, delete=False) as file:
            forward=Path(file.name)
            try:
                file.write('#pragma once\n#include \"'+key+'/'+filename+'\"\n')
                file.close(); forward.replace(output/filename)
            finally: forward.unlink(missing_ok=True)
    # Runtime readers acquire a completed immutable directory through this atomic pointer.
    with tempfile.NamedTemporaryFile(mode='w', dir=output, delete=False) as file:
        pointer=Path(file.name)
        try:
            file.write(json.dumps({'version':1,'key':key,'directory':key})+'\n')
            file.flush(); os.fsync(file.fileno()); file.close(); pointer.replace(output/'current.json')
        finally: pointer.unlink(missing_ok=True)
    return destination


def main(argv=None):
    arguments = sys.argv[1:] if argv is None else argv
    if arguments and arguments[0] == "--editor-definitions":
        parser = argparse.ArgumentParser(description="Generate Luau definitions for Editor analysis")
        parser.add_argument("--editor-definitions", metavar="CONTRACT", type=Path, required=True)
        parser.add_argument("--profile", type=Path)
        context = parser.parse_args(arguments)
        print(json.dumps(editor_definitions(context.editor_definitions, context.profile)))
        return
    parser=argparse.ArgumentParser(description=__doc__)
    for flag in ('contract','package','output','profile','compiler','analyzer'): parser.add_argument('--'+flag,type=Path,required=True)
    parser.add_argument('--catalog',type=Path,help='content catalog that asset references are checked against')
    args=parser.parse_args(arguments)
    result=cook(args.contract,args.package,args.output,args.profile,args.compiler,args.analyzer,args.catalog)
    print(result)
    return result


if __name__=='__main__':
    try: main()
    except (OSError,ValueError,KeyError,TypeError,RecursionError,subprocess.SubprocessError) as error:
        if isinstance(error, AuthoredError):
            for diagnostic in error.diagnostics[:MAX_DIAGNOSTICS]: write_editor_diagnostic(diagnostic)
        detail=error.stderr.decode(errors='replace')[-8192:] if isinstance(error,subprocess.CalledProcessError) and error.stderr else ''
        print('Behavior cook failed: '+str(error)+'\n'+detail,file=sys.stderr)
        raise SystemExit(1)

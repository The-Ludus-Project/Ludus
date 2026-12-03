#!/usr/bin/env python3
"""Compile, execute and retain one LUSL shader with debug information off, on, then off."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / 'scripts/python'), str(ROOT / 'cmake/shaders')]
from compile_shader import dxil_container, require_pinned_dxc
from ludus_tools import graphics_capture as capture
from ludus_tools.errors import ToolingError

SOURCE = Path(__file__).with_name('qualified.lusl')
ENTRY = 'ShaderDebugMain'
TARGETS = {'spirv': (0, '.spv'), 'metal': (2, '.metal'), 'dxil': (4, '.dxil')}
OPTIONS = (('off', False), ('on', True), ('off-again', False))
MAX_MESSAGE_BYTES = 16 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def find_trace_manifest(trace_directory):
    manifests = sorted(trace_directory.glob('*.manifest.json'))
    found = ', '.join(path.name for path in manifests) or 'none'
    require(len(manifests) == 1,
            f'Expected one *.manifest.json in {trace_directory}, found {len(manifests)} ({found}). '
            'Use a trace directory from a single completed capture.')
    return manifests[0]


def read_execution(directory):
    path = directory / 'execution.u32le'
    require(path.is_file() and not path.is_symlink(),
            'The producer did not publish execution.u32le. Inspect execution.log; launcher success does not prove child success.')
    data = path.read_bytes()
    require(len(data) == struct.calcsize('<2I'), 'The producer readback receipt must contain exactly two little-endian words.')
    outputs = list(struct.unpack('<2I', data))
    require(outputs == [5, 13], f'The producer readback differs from the known outputs: {outputs}.')
    return outputs


def worker_variants(worker, source, target, lock):
    requests = []
    for identity, (_, debug) in enumerate(OPTIONS, 1):
        message = capture.encode({'version': 1, 'identity': identity, 'source': SOURCE.name, 'entry': ENTRY,
                    'stage': 2, 'target': TARGETS[target][0], 'files': {SOURCE.name: source}, 'debug_information': debug})
        requests.append(struct.pack('<I', len(message)) + message)
    process = subprocess.run([str(worker), '--stdio'], input=b''.join(requests), capture_output=True,
                             timeout=120, check=True)
    position = 0
    results = []
    for identity in range(1, len(OPTIONS) + 1):
        require(position + 4 <= len(process.stdout), 'Shader worker omitted a reply')
        size, = struct.unpack_from('<I', process.stdout, position)
        position += 4
        require(0 < size <= MAX_MESSAGE_BYTES and position + size <= len(process.stdout), 'Invalid worker reply size')
        result = json.loads(process.stdout[position:position + size])
        position += size
        require(result.get('version') == 1 and result.get('identity') == identity and result.get('status') == 0,
                f'Worker rejected variant {identity}: {result.get("diagnostics")}')
        require(result['compiler'] == lock['slang']['version'], 'Worker Slang version differs from the pinned SDK')
        results.append(result)
    require(position == len(process.stdout), 'Unexpected trailing worker reply')
    return results


def dxil_parts(data):
    # Thanks to Microsoft, DirectXShaderCompiler, SourceLevelDebuggingHLSL, "Debug
    # Information Parts". ILDB contains the augmented module. ILDN only names debug information.
    # https://github.com/microsoft/DirectXShaderCompiler/blob/main/docs/SourceLevelDebuggingHLSL.rst
    count, = struct.unpack_from('<I', data, 28)
    require(count <= (len(data) - 32) // 4, 'DXIL part table is truncated')
    parts = {}
    table_end = 32 + count * 4
    previous_end = table_end
    offsets = struct.unpack_from(f'<{count}I', data, 32)
    for start in sorted(offsets):
        require(previous_end <= start <= len(data) - 8, 'Overlapping or truncated DXIL part')
        kind, size = struct.unpack_from('<4sI', data, start)
        end = start + 8 + size
        require(end <= len(data) and kind not in parts, 'Invalid or duplicate DXIL part')
        parts[kind] = data[start + 8:end]
        previous_end = end
    return parts


def dxil_has_instruction_location(listing, line):
    metadata = dict(re.findall(r'^!(\d+) = (.+)$', listing, re.M))

    def names_authored_file(identity, visited):
        if identity in visited:
            return False
        visited.add(identity)
        record = metadata.get(identity, '')
        if record.startswith('!DIFile('):
            return SOURCE.name in record
        return any(names_authored_file(parent, visited) for parent in re.findall(r'\b(?:file|scope): !(\d+)', record))

    instructions = set()
    for text in listing.splitlines():
        instruction = text.strip()
        if instruction and not instruction.startswith(('!', ';')) and '@llvm.dbg.' not in instruction:
            match = re.search(r'!dbg !(\d+)\b', instruction)
            if match:
                instructions.add(match[1])
    for identity in instructions:
        location = re.match(rf'!DILocation\(line: {line}\b.*?scope: !(\d+)', metadata.get(identity, ''))
        if location and names_authored_file(location[1], set()):
            return True
    return False


def qualify_listing(target, artifact, directory, result, dxc, spirv_dis):
    bytes_ = artifact.read_bytes()
    expected_debug = result['debugInformation']
    if target == 'dxil':
        parts = dxil_parts(dxil_container(artifact))
        result['containerParts'] = [tag.decode('ascii') for tag in parts]
        result['hasEmbeddedDebugInformation'] = bool(parts.get(b'ILDB'))
        require(b'DXIL' in parts, 'No executable DXIL part')
        require(result['hasEmbeddedDebugInformation'] == expected_debug,
                'Expected embedded DXIL debug information only for the debug build')
        if b'ILDB' in parts:
            (directory / 'shader.ildb').write_bytes(parts[b'ILDB'])
        listing = subprocess.run([str(dxc), '-dumpbin', str(artifact)], capture_output=True,
                                 text=True, timeout=60, check=True).stdout
    elif target == 'spirv':
        listing = subprocess.run([str(spirv_dis), str(artifact)], capture_output=True, text=True,
                                 timeout=60, check=True).stdout
    else:
        listing = bytes_.decode('utf-8')
    (directory / 'listing.txt').write_text(listing, encoding='utf-8')
    sample_line = next(line for line, text in enumerate(SOURCE.read_text().splitlines(), 1)
                       if 'result = ScaleInput(liveInput - 1)' in text)
    result['authoredBranchLine'] = sample_line
    result['hasAuthoredFileInListing'] = SOURCE.name in listing
    if target == 'dxil':
        result['hasStatementLocationInListing'] = dxil_has_instruction_location(listing, sample_line)
        result['hasExplicitBranchInListing'] = bool(re.search(r'^\s*br i1\b', listing, re.M))
        if expected_debug:
            require(result['hasAuthoredFileInListing'] and result['hasStatementLocationInListing'],
                    'DXIL listing does not resolve the authored file and statement line')
    elif target == 'spirv':
        result['hasExplicitBranchInListing'] = 'OpBranchConditional' in listing
        result['helperPresentInListing'] = 'OpFunctionCall' in listing
    else:
        result['hasExplicitBranchInListing'] = bool(re.search(r'\bif\s*\(', listing))
        result['helperPresentInListing'] = 'ScaleInput' in listing
        result['hasStatementLocationInListing'] = bool(re.search(rf'^#line {sample_line}\b', listing, re.M))
    result['authoredSourceTextInListing'] = 'G5 source marker for the taking invocation' in listing
    result['viewer'] = dict(sourceDisplay='unverified', sourceStepping='unverified', locals='unverified',
                            branchAttribution='unverified', inlineCallSites='unverified')
    if result['hasExplicitBranchInListing']:
        result['optimizedBranchEvidence'] = 'unqualified: emitted listing retains an explicit branch'
    if result.get('helperPresentInListing'):
        result['inlineEvidence'] = 'unqualified: emitted listing retains the helper'


def pack_trace(directory, variant, artifact):
    trace_directory = directory / 'trace'
    manifest = find_trace_manifest(trace_directory)
    receipt = directory / 'producer.json'
    names = [(artifact.name, 'artifact'), (SOURCE.name, 'source'), ('listing.txt', 'diagnostic'),
             ('result.json', 'diagnostic'), ('execution.u32le', 'output'), ('execution.log', 'diagnostic')]
    receipt.write_bytes(capture.encode({'format': capture.RECEIPT_FORMAT, 'version': 1,
        'capture': capture.capture_binding(manifest), 'producer': {'role': 'Standalone', 'revision': variant['worker']},
        'files': [dict(path=name, kind=kind, sha256=capture.digest((directory / name).read_bytes())) for name, kind in names],
        'shaders': [dict(program=ENTRY, stage='compute', entry=ENTRY, artifact=artifact.name, source=SOURCE.name, debug=None)]}))
    capture.pack(manifest, directory / 'detached', receipt_path=receipt)
    capture.verify(directory / 'detached')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('executable', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--target', choices=TARGETS, required=True)
    parser.add_argument('--dxc-dump', type=Path, help='DXC executable beside its pinned dxcompiler.dll and dxil.dll')
    parser.add_argument('--spirv-dis', type=Path)
    parser.add_argument('--metal-capture', action='store_true')
    parser.add_argument('--renderdoc-capture', action='store_true', help='arm a capture in a RenderDoc launch environment')
    parser.add_argument('--launcher', action='append', default=[], help='native launch arguments, given in order')
    args = parser.parse_args()
    lock = capture.load_document(ROOT / 'config/shader_toolchain.json')[1]
    if args.target == 'dxil':
        require(sys.platform == 'win32' and args.dxc_dump is not None, 'DXIL qualification requires Windows x64 and --dxc-dump')
        require_pinned_dxc(args.dxc_dump.resolve().parent, lock)
    require(not args.metal_capture or (args.target == 'metal' and sys.platform == 'darwin'), '--metal-capture requires macOS')
    require(not args.renderdoc_capture or args.target == 'spirv', '--renderdoc-capture requires the Vulkan target')
    require(args.target != 'spirv' or args.spirv_dis is not None, 'Supply the installed SPIR-V disassembler with --spirv-dis')
    root = args.output.resolve()
    root.mkdir()
    source = SOURCE.read_text(encoding='utf-8')
    replies = worker_variants(args.worker.resolve(), source, args.target, lock)
    results = []
    with tempfile.TemporaryDirectory(prefix='ludus-shader-debug-sdk-') as directory:
        executable = Path(directory) / args.executable.name
        shutil.copy2(args.executable.resolve(), executable)
        for (name, debug), reply in zip(OPTIONS, replies):
            run = root / name
            run.mkdir()
            (run / SOURCE.name).write_text(source, encoding='utf-8')
            artifact = run / ('shader' + TARGETS[args.target][1])
            artifact.write_bytes(bytes.fromhex(reply['artifact']))
            result = dict(optimization='Slang default', debugInformation=debug, artifactSha256=capture.digest(artifact.read_bytes()),
                          bytes=artifact.stat().st_size, slang=reply['compiler'], worker=reply['implementation'],
                          dxc=lock['dxc']['version'] if args.target == 'dxil' else None)
            argv = [*args.launcher, str(executable), str(run), artifact.name, args.target]
            environment = os.environ.copy()
            if args.metal_capture:
                environment['MTL_CAPTURE_ENABLED'] = '1'
            if args.metal_capture or args.renderdoc_capture:
                (run / 'trace').mkdir()
                argv.append(str(run / 'trace'))
            process = subprocess.run(argv, cwd=executable.parent, env=environment, timeout=120, capture_output=True, check=False)
            (run / 'execution.log').write_bytes(process.stdout + b'\n' + process.stderr)
            require(process.returncode == 0, f'The shader launch failed ({process.returncode}); inspect {run / "execution.log"}.')
            result['inputs'], result['outputs'] = [3, 5], read_execution(run)
            qualify_listing(args.target, artifact, run, result, args.dxc_dump, args.spirv_dis)
            (run / 'result.json').write_bytes(capture.encode(result))
            if args.metal_capture or args.renderdoc_capture:
                pack_trace(run, result, artifact)
            results.append(result)
    require(results[0]['artifactSha256'] == results[2]['artifactSha256'], 'The final debug-off build changed the artifact')
    (root / 'qualification.json').write_bytes(capture.encode({'target': args.target, 'variants': results}))
    print(f'Worker and installed SDK output qualified at {root}')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, RuntimeError, ToolingError, subprocess.SubprocessError) as error:
        sys.exit(str(error))

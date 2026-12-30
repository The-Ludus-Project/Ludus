#!/usr/bin/env python3
"""Attach separate Vulkan GPU-assisted validation evidence to an ordinary RenderDoc capture."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from qualify import ROOT, SOURCE, capture, find_trace_manifest, require, worker_variants
from ludus_tools.errors import ToolingError

LAYER = 'VK_LAYER_KHRONOS_validation'
SCOPE = 'ShaderDebug/TwoInvocations'
WRITE = '    words[invocation.x] = result;'
FAULT = '    if (invocation.x == 0)\n    {\n        words[invocation.x + 2] = result;\n    }\n'
# Thanks to Mark Young, LunarG, Vulkan Debug Utilities (May 2018), pp. 5–7 and 20–21.
# Read the message ID from the layer's text callback instead of installing a messenger in the app.
# https://www.lunarg.com/wp-content/uploads/2018/05/Vulkan-Debug-Utils_05_18_v1.pdf#page=6
VALIDATION_ERROR = re.compile(rb'Validation Error:(?:[ \t]*\[[ \t]*([^\]\s]+)[ \t]*\])?')
# The original storage-buffer rule and the combined uniform/storage descriptor-range rule.
# https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdDispatch.html#VUID-vkCmdDispatch-None-06935
DISPATCH_RANGE_ERRORS = {'VUID-vkCmdDispatch-storageBuffers-06936', 'VUID-vkCmdDispatch-None-06935'}


def validation_error_ids(log):
    return sorted({name.decode('utf-8', errors='replace') or 'unidentified' for name in VALIDATION_ERROR.findall(log)})


def validation_result(control_exit, control_log, misuse_exit, misuse_log):
    control_ids = validation_error_ids(control_log)
    misuse_ids = validation_error_ids(misuse_log)
    if control_exit != 0 or misuse_exit != 0:
        status = 'producer failed'
    elif (control_ids or re.search(rb'out[ -]of[ -]bounds', control_log, re.I)
          or any(name.encode() in control_log for name in DISPATCH_RANGE_ERRORS)):
        status = 'control diagnostic unexpected'
    elif not misuse_ids:
        status = 'expected diagnostic unavailable'
    elif not DISPATCH_RANGE_ERRORS.issuperset(misuse_ids):
        status = 'unexpected validation error'
    else:
        status = 'verified'
    return dict(status=status, controlExit=control_exit, misuseExit=misuse_exit,
                controlErrorIds=control_ids, misuseErrorIds=misuse_ids)


def run_instrumented(executable, root, artifact, environment):
    completed = subprocess.run([str(executable), str(root), artifact, 'spirv'], env=environment,
                               cwd=executable.parent, capture_output=True, timeout=120, check=False)
    return completed.returncode, completed.stdout + b'\n' + completed.stderr


def attach(ordinary, manifest, output, document, logs):
    _, original = capture.load_document(ordinary / 'producer.json')
    require(original['capture'] == capture.capture_binding(manifest), 'The ordinary capture no longer matches its receipt.')
    _, native = capture.load_document(manifest)
    require(native.get('backend') == 'Vulkan' and native.get('tool') == 'RenderDoc', 'Expected an ordinary Vulkan capture.')
    staging = output / 'inputs'
    staging.mkdir()
    for entry in original['files']:
        source = capture.evidence_path(ordinary, entry['path'])
        destination = staging / entry['path']
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    document.update(capture=original['capture'], scope=SCOPE,
                    device={name: native.get(name) for name in ('adapter', 'vendorId', 'deviceId', 'driverVersion', 'toolVersion')})
    logs['validation/report.json'] = capture.encode(document)
    for name, data in logs.items():
        destination = staging / name
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)
        original['files'].append(dict(path=name, kind='diagnostic', sha256=capture.digest(data)))
    receipt = staging / 'producer.json'
    receipt.write_bytes(capture.encode(original))
    capture.pack(manifest, output / 'detached', receipt_path=receipt)
    capture.verify(output / 'detached')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('executable', type=Path)
    parser.add_argument('ordinary', type=Path, help='qualify.py Vulkan debug-off variant with an ordinary native trace')
    parser.add_argument('output', type=Path)
    parser.add_argument('--vulkaninfo', required=True, type=Path)
    parser.add_argument('--disabled', action='store_true', help='record an explicitly disabled validation control')
    args = parser.parse_args()
    require(sys.platform.startswith('linux'), 'A Linux Vulkan host is required.')
    root, ordinary = args.output.resolve(), args.ordinary.resolve()
    manifest = find_trace_manifest(ordinary / 'trace')
    root.mkdir()
    release_bytes = (ordinary / 'shader.spv').read_bytes()
    report = {'status': 'disabled' if args.disabled else 'unavailable', 'controlArtifactSha256': capture.digest(release_bytes),
              'timingProfile': 'separate validation process; no frame timings recorded'}
    environment = os.environ.copy()
    for name in ('LD_PRELOAD', 'VK_INSTANCE_LAYERS', 'VK_LOADER_LAYERS_ENABLE', 'VK_LAYER_SETTINGS_PATH',
                 'VK_LAYER_ENABLES', 'VK_LAYER_PATH', 'VK_ADD_LAYER_PATH'):
        environment.pop(name, None)
    summary = subprocess.run([str(args.vulkaninfo.resolve()), '--summary'], env=environment, capture_output=True,
                             timeout=60, check=False)
    logs = {'validation/vulkaninfo.txt': summary.stdout + b'\n' + summary.stderr}
    if summary.returncode != 0 or LAYER.encode() not in summary.stdout:
        report['layerStatus'] = 'unavailable'
        report['settings'] = {}
        attach(ordinary, manifest, root, report, logs)
        return 0 if args.disabled else 3
    if args.disabled:
        report['layerStatus'] = 'available but disabled'
        report['settings'] = {}
        attach(ordinary, manifest, root, report, logs)
        return 0

    # Thanks to KhronosGroup/Vulkan-ValidationLayers, "Updating from
    # VK_EXT_validation_features". Opt into instrumentation for these child processes only.
    settings = {'VK_INSTANCE_LAYERS': LAYER, 'VK_LAYER_GPUAV_ENABLE': '1',
                'VK_KHRONOS_VALIDATION_DEBUG_ACTION': 'VK_DBG_LAYER_ACTION_LOG_MSG'}
    environment.update(settings)
    report['settings'] = settings
    report['layerStatus'] = 'requested'
    lock = capture.load_document(ROOT / 'config/shader_toolchain.json')[1]
    original_source = (ordinary / SOURCE.name).read_text(encoding='utf-8')
    require(original_source.count(WRITE) == 1, 'Cannot locate the unique authored output statement.')
    mutated = original_source.replace(WRITE, FAULT + WRITE)
    worker = args.worker.resolve()
    release_variant = worker_variants(worker, original_source, 'spirv', lock)[0]
    require(bytes.fromhex(release_variant['artifact']) == release_bytes, 'Worker produced a different valid companion.')
    bad_variant = worker_variants(worker, mutated, 'spirv', lock)[0]
    bad_bytes = bytes.fromhex(bad_variant['artifact'])
    logs.update({'validation/misuse.spv': bad_bytes, 'validation/misuse.lusl': mutated.encode()})
    report['diagnosticArtifactSha256'] = capture.digest(bad_bytes)
    with tempfile.TemporaryDirectory(prefix='ludus-vulkan-validation-') as staging:
        stage = Path(staging)
        executable = stage / args.executable.name
        shutil.copy2(args.executable.resolve(), executable)
        (stage / 'valid.spv').write_bytes(release_bytes)
        (stage / 'misuse.spv').write_bytes(bad_bytes)
        control_exit, control_log = run_instrumented(executable, stage, 'valid.spv', environment)
        fault_exit, fault_log = run_instrumented(executable, stage, 'misuse.spv', environment)
    logs.update({'validation/valid.log': control_log, 'validation/misuse.log': fault_log})
    report.update(validation_result(control_exit, control_log, fault_exit, fault_log))
    attach(ordinary, manifest, root, report, logs)
    return 0 if report['status'] == 'verified' else 1


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ToolingError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))

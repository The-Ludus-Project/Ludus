"""Run the independent Behavior consumer from a relocated mobile SDK on a device.

The mobile counterpart of verify_consumer.py: copy an installed iOS or Android
SDK, cook the consumer's own package with the SDK's host tools, run the consumer
(which loads, invokes and steps the provider's debugger) on the device that
LUDUS_MOBILE_DEVICE selects, then install only the GameRelease payload, check its
runtime closure, archive and extract it, and run the extracted player there too.
Owned temporary paths live under out/. Nothing is downloaded.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts/python'))
from ludus_tools import project_setup as setup  # noqa: E402
from ludus_tools.package_verify import inventory  # noqa: E402
from mobile_sdk import profile_inputs  # noqa: E402

# Android system libraries a native executable may need; everything else must be in the payload.
ANDROID_SYSTEM_LIBRARIES = {'libc.so', 'libm.so', 'libdl.so', 'liblog.so'}
APPLE_SYSTEM_PREFIXES = ('/usr/lib/', '/System/Library/')


def run(command, cwd, environment=None):
    print('+ ' + ' '.join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=cwd, env=environment, check=True)


def find_player(payload, is_ios):
    if is_ios:
        executable = payload / 'bin/behavior_consumer.app/behavior_consumer'
    else:
        executable = payload / 'bin/behavior_consumer'
    if executable.is_file() is False:
        raise AssertionError(f'missing player executable {executable}')
    return executable


def check_closure(executable, is_ios, configured):
    if is_ios:
        linked = subprocess.run(['otool', '-L', str(executable)], capture_output=True, text=True, check=True).stdout
        for line in linked.splitlines()[1:]:
            dependency = line.strip().split()[0]
            if dependency.startswith(APPLE_SYSTEM_PREFIXES) is False:
                raise AssertionError('unshipped Mach-O dependency: ' + dependency)
        return
    readelf = configured['ndk'].parent / 'toolchains/llvm/prebuilt'
    tools = sorted(readelf.glob('*/bin/llvm-readelf'))
    if len(tools) != 1:
        raise AssertionError(f'expected one NDK llvm-readelf under {readelf}')
    report = subprocess.run([str(tools[0]), '--dynamic-table', str(executable)],
                            capture_output=True, text=True, check=True).stdout
    for needed in re.findall(r'\(NEEDED\).*?\[([^\]]*)\]', report):
        if needed not in ANDROID_SYSTEM_LIBRARIES:
            raise AssertionError('unshipped ELF dependency: ' + needed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('profile', help='mobile configure preset the SDK was installed from')
    parser.add_argument('--sdk', type=Path, help='installed SDK prefix (default out/install/<profile>)')
    args = parser.parse_args()
    if os.environ.get('LUDUS_MOBILE_DEVICE', '') == '':
        parser.exit(1, 'Set LUDUS_MOBILE_DEVICE to the device or simulator that runs the consumer.\n')
    installed = (args.sdk or ROOT / 'out/install' / args.profile).resolve()
    if (installed / 'share/Ludus/behavior/profile.json').is_file() is False:
        parser.exit(1, f'{installed} has no Behavior provider. Install the {args.profile} SDK '
                       'configured with -DLUDUS_BUILD_BEHAVIOR=ON.\n')
    is_ios = args.profile.startswith('ios-')
    # The same runner platform the toolchain files give CTest (config/cmake/ios.cmake, android.cmake).
    if is_ios:
        platform = 'ios-simulator' if args.profile.startswith('ios-simulator-') else 'ios'
    else:
        platform = 'android-emulator' if args.profile.startswith('android-emulator-') else 'android'
    configured = setup.tools(ROOT)
    environment = setup.environment(ROOT)
    with tempfile.TemporaryDirectory(dir=ROOT / 'out', prefix='behavior-mobile-') as temporary:
        directory = Path(temporary)
        sdk = directory / 'sdk'
        shutil.copytree(installed, sdk, symlinks=True)
        project = directory / 'project'
        project.mkdir()
        shutil.copytree(Path(__file__).with_name('consumer'), project / 'consumer')
        shutil.copytree(Path(__file__).with_name('fixtures'), project / 'fixtures')
        source = project / 'consumer'
        record = profile_inputs(ROOT, args.profile, sdk, configured)[args.profile]
        definitions = [f'-D{key}={value}' for key, value in record['cacheVariables'].items()]
        build = source / 'out/build'
        run([configured['cmake'], '-S', source, '-B', build, '-G', 'Ninja',
             '-DCMAKE_TOOLCHAIN_FILE=' + record['toolchainFile'], *definitions], source, environment)
        run([configured['cmake'], '--build', build], source, environment)
        run([configured['ctest'], '--test-dir', build, '--output-on-failure', '--no-tests=error'], source, environment)
        # Install only the player component, check its runtime closure, archive it
        # without SDK/compiler/source payload, then run the clean extraction.
        payload = directory / 'player'
        run([configured['cmake'], '--install', build, '--prefix', payload, '--component', 'GameRelease'],
            source, environment)
        check_closure(find_player(payload, is_ios), is_ios, configured)
        for notice in ('LICENSE.txt', 'lua_LICENSE.txt'):
            if (payload / 'licenses/Ludus/Luau' / notice).is_file() is False:
                raise AssertionError('missing player runtime notice ' + notice)
        records = inventory(payload)
        archive = directory / 'player.zip'
        with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as writer:
            for entry in records:
                writer.write(payload / entry['path'], entry['path'])
        extracted = directory / 'extracted'
        extracted.mkdir()
        with zipfile.ZipFile(archive) as reader:
            reader.extractall(extracted)
        for entry in records:
            (extracted / entry['path']).chmod(entry['mode'])
        if inventory(extracted) != records:
            raise AssertionError('player archive changed content')
        run([ROOT / 'scripts/mobile-device-runner', '--platform', platform, find_player(extracted, is_ios)],
            directory, environment)
        # A strict cook failure keeps the published cook and the existing player.
        current = build / 'encounter/current.json'
        before = current.read_bytes()
        script = project / 'fixtures/door.luau'
        script.write_text(script.read_text() + '\nlocal invalid: number = "wrong"\n')
        failed = subprocess.run([str(configured['cmake']), '--build', build], cwd=source, env=environment,
                                capture_output=True)
        if failed.returncode == 0 or current.read_bytes() != before:
            raise AssertionError('failed cook replaced active artifact')
        print(f'S6 relocated {args.profile} SDK, paired cook, device consumer, debugger and extracted player PASS')


if __name__ == '__main__':
    main()

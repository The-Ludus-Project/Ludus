"""Qualify LUSL output initializers from a clean installed SDK using only the shipped compiler.

Compares a small shader using initialized outputs (a NO_TRIANGLE sentinel, a zero-initialized struct
and a scalar) with the equivalent explicit body assignments across early failure, success and
failure after one write. Also checks omitted-destination rejection with source locations and
rebuilds an unchanged legacy fixture.
"""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess

TIMEOUT_SECONDS = 600
SPIRV_HEADER_WORDS = 5
SPIRV_WORD_COUNT_SHIFT = 16
SPIRV_OPCODE_MASK = 0xffff
SPIRV_NAME_INSTRUCTIONS = (5, 6)  # OpName and OpMemberName
TOKEN = re.compile(r'"[^"\n]*"|[A-Za-z_]\w*|\d[\w.]*|\S')

INITIALIZED_SHADER = """static const uint32 NO_TRIANGLE = 0xffffffff;

struct Candidate
{
    uint32 Triangle;
    float32 Weight;
};

bool TrySelectEmissiveTriangle(in uint32 total,
                               in uint32 ticket,
                               in uint32 mode,
                               out uint32 triangle = NO_TRIANGLE,
                               out float32 pmf = 0,
                               out Candidate candidate = 0)
{
    if (total == 0)
    {
        return false;
    }
    if (mode == 1)
    {
        // Write one result before failing to prove no implicit rollback occurs.
        triangle = ticket;
        return false;
    }
    uint32 selected = ticket < total ? ticket : total - 1;
    float32 weight = 1.0 / float32(total);
    triangle = selected;
    pmf = weight;
    Candidate local = { .Triangle = selected, .Weight = weight };
    candidate = local;
    return true;
}

RWStructuredBuffer<uint32> results;

[stage(compute), threads(1, 1, 1)]
void Main(in uint32x3 id : DispatchThreadId)
{
    uint32 triangle;
    float32 pmf;
    Candidate candidate;
    bool isOk = TrySelectEmissiveTriangle(total     = id.x,
                                          ticket    = id.y,
                                          mode      = id.z,
                                          triangle  => triangle,
                                          pmf       => pmf,
                                          candidate => candidate);
    results[0] = isOk == true ? 1 : 0;
    results[1] = triangle;
    results[2] = candidate.Triangle;
}
"""

BODY_ASSIGNED_SHADER = INITIALIZED_SHADER.replace(
    """                               out uint32 triangle = NO_TRIANGLE,
                               out float32 pmf = 0,
                               out Candidate candidate = 0)
{""",
    """                               out uint32 triangle,
                               out float32 pmf,
                               out Candidate candidate)
{
    triangle = NO_TRIANGLE;
    pmf = 0;
    candidate = 0;""",
)

OMITTED_DESTINATION_SHADER = INITIALIZED_SHADER.replace(
    "                                          triangle  => triangle,\n",
    "",
)

LEGACY_SHADER = """static const uint32 NO_TRIANGLE = 0xffffffff;

bool TrySelectLegacy(in uint32 total, in uint32 ticket, out uint32 outTriangle, out float32 outPmf)
{
    outTriangle = NO_TRIANGLE;
    outPmf = 0;
    if (total == 0)
    {
        return false;
    }
    outTriangle = ticket < total ? ticket : total - 1;
    outPmf = 1.0 / float32(total);
    return true;
}

RWStructuredBuffer<uint32> results;

[stage(compute), threads(1, 1, 1)]
void Main(in uint32x3 id : DispatchThreadId)
{
    uint32 triangle;
    float32 pmf;
    bool isOk = TrySelectLegacy(id.x, id.y, out triangle, out pmf);
    results[0] = isOk == true ? 1 : 0;
    results[1] = triangle;
}
"""


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(*command, accepted=(0,)):
    result = subprocess.run([str(part) for part in command], capture_output=True, text=True,
                            timeout=TIMEOUT_SECONDS, check=False)
    require(result.returncode in accepted, f'{command[0]} exited with {result.returncode}:\n{result.stdout}{result.stderr}')
    return result


def read_tokens(generated):
    """Tokens of a generated module, without comments and line directives."""
    generated = re.sub(r'^\s*#line[^\n]*$', '', generated, flags=re.MULTILINE)
    return TOKEN.findall(re.sub(r'//[^\n]*|/\*.*?\*/', ' ', generated, flags=re.DOTALL))


def read_unnamed_spirv(path):
    """The instructions of a SPIR-V module without its debug names."""
    data = path.read_bytes()
    words = struct.unpack(f'<{len(data) // 4}I', data)
    instructions = [words[:SPIRV_HEADER_WORDS]]
    offset = SPIRV_HEADER_WORDS
    while offset < len(words):
        count = words[offset] >> SPIRV_WORD_COUNT_SHIFT
        require(count > 0, f'{path.name}: invalid SPIR-V')
        if words[offset] & SPIRV_OPCODE_MASK not in SPIRV_NAME_INSTRUCTIONS:
            instructions.append(words[offset:offset + count])
        offset += count
    return instructions


def qualify(output, *, sdk, compiler, profiles=('spirv', 'wgsl')):
    """Verify output initializers against body assignments, rejection locations and a legacy fixture."""
    output = Path(output)
    output.mkdir(parents=True)
    luslc = Path(sdk) / 'bin/luslc'
    require(luslc.is_file(), f'missing installed luslc at {luslc}')

    (output / 'initialized.lusl').write_text(INITIALIZED_SHADER, encoding='utf-8')
    (output / 'assigned.lusl').write_text(BODY_ASSIGNED_SHADER, encoding='utf-8')
    (output / 'omitted.lusl').write_text(OMITTED_DESTINATION_SHADER, encoding='utf-8')
    (output / 'legacy.lusl').write_text(LEGACY_SHADER, encoding='utf-8')

    run(luslc, 'lower', '--root', output, 'initialized.lusl', '--output', output / 'initialized.slang')
    run(luslc, 'lower', '--root', output, 'assigned.lusl', '--output', output / 'assigned.slang')
    initialized_tokens = read_tokens((output / 'initialized.slang').read_text(encoding='utf-8'))
    assigned_tokens = read_tokens((output / 'assigned.slang').read_text(encoding='utf-8'))
    require(initialized_tokens == assigned_tokens,
            'initialized outputs and explicit body assignments lowered to different Slang tokens')

    target_profiles = [profile for profile in ('spirv', 'wgsl', 'metal') if profile in profiles]
    require(bool(target_profiles), f'no supported shader profile in {profiles}')
    for profile in target_profiles:
        extension = 'spv' if profile == 'spirv' else profile
        outputs = []
        for name in ('initialized', 'assigned'):
            artifact = output / f'{name}.{extension}'
            reflection = output / f'{name}.{profile}.json'
            run(compiler, output / f'{name}.slang', '-entry', 'Main', '-stage', 'compute',
                '-target', profile, '-reflection-json', reflection, '-o', artifact)
            content = (read_unnamed_spirv(artifact) if profile == 'spirv'
                       else read_tokens(artifact.read_text(encoding='utf-8')))
            outputs.append((content, json.loads(reflection.read_text(encoding='utf-8'))))
        require(outputs[0][0] == outputs[1][0],
                f'{profile}: initialized outputs and explicit body assignments differ')
        require(outputs[0][1] == outputs[1][1],
                f'{profile}: reflection differs between initialized outputs and body assignments')

    # Check omitted-destination rejection with source location and actionable repair.
    rejected = run(luslc, 'check', '--root', output, 'omitted.lusl', accepted=(1,))
    call_line = next(index for index, line in enumerate(OMITTED_DESTINATION_SHADER.splitlines(), 1)
                     if 'TrySelectEmissiveTriangle(total' in line)
    call_column = OMITTED_DESTINATION_SHADER.splitlines()[call_line - 1].index('TrySelectEmissiveTriangle') + 1
    require(f'omitted.lusl:{call_line}:{call_column}: error LUSL0514 missing-argument:' in rejected.stderr,
            f'unexpected diagnostic location:\n{rejected.stderr}')
    require("needs a destination for parameter 'triangle'" in rejected.stderr and
            'initialized on entry, still required' in rejected.stderr and
            "add 'triangle => value'" in rejected.stderr,
            f'omitted destination diagnostic is not actionable:\n{rejected.stderr}')

    # Verify unchanged legacy fixture still lowers and compiles cleanly.
    run(luslc, 'lower', '--root', output, '--argument-bindings', 'compatible',
        'legacy.lusl', '--output', output / 'legacy.slang')
    first_profile = target_profiles[0]
    extension = 'spv' if first_profile == 'spirv' else first_profile
    run(compiler, output / 'legacy.slang', '-entry', 'Main', '-stage', 'compute',
        '-target', first_profile, '-o', output / f'legacy.{extension}')
    print('Installed output initializers: matching artifacts/reflection, rejection location and legacy rebuild passed.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('sdk', 'slang', 'output'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--profiles', nargs='+', default=['spirv', 'wgsl'])
    arguments = parser.parse_args()
    qualify(arguments.output, sdk=Path(arguments.sdk).resolve(), compiler=Path(arguments.slang).resolve(),
            profiles=arguments.profiles)


if __name__ == '__main__':
    main()

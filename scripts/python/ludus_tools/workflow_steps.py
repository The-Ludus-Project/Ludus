"""GitHub Actions steps shared by generated project workflows.

The release workflow (``release_setup``) and the build/test workflow
(``ci_setup``) provision the same pinned toolchain, host tools and Release SDK.
Each function returns literal YAML lines indented for a job's ``steps`` list or
a step's ``run`` block, so both workflows change together when a pin changes.
"""
from __future__ import annotations

from pathlib import Path

from .target_platforms import PLATFORMS
from .errors import CONFLICT, INVALID_PROJECT, ToolingError
from .toolchain import LLVM_APT_KEY_FINGERPRINT, PINNED_LLVM_MAJOR, pinned_llvm_tool

# The pinned Ludus host tools commit recorded by generated workflows.
TOOLS_REVISION_RELPATH = "config/ludus-tools-revision.txt"

CHECKOUT_ACTION = "actions/checkout@93cb6efe18208431cddfb8368fd83d5badbf9bfd # v5.0.1 (Node 24)"

CHECKOUT_STEP = f'''      - uses: {CHECKOUT_ACTION}
        with:
          persist-credentials: false
'''

# ``target_platforms`` owns the native platform vocabulary and its order.
NATIVE_PLATFORMS = PLATFORMS

# Hosted runners cannot provision the pinned toolchain for these platforms.
# Homebrew ships no Intel macOS bottles for llvm, lld or python@3.12, and LLVM
# publishes no macOS x64 release binaries, so macos-15-intel would build LLVM
# from source for longer than a job may run.
_UNAVAILABLE_HOSTED_PLATFORMS = {
    "macos-x64": "macos-x64 workflows are unavailable: Homebrew ships no Intel macOS bottles for the pinned "
                 "LLVM and LLVM publishes no macOS x64 release binaries; choose linux-x64 or macos-arm64",
}
# The native platforms that generated workflows can build on hosted runners.
HOSTED_PLATFORMS = tuple(platform for platform in NATIVE_PLATFORMS if platform not in _UNAVAILABLE_HOSTED_PLATFORMS)

_LINUX_TOOLCHAIN = '''          # Ubuntu 24.04 does not package the pinned LLVM; trust only apt.llvm.org's published key.
          curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key -o "$RUNNER_TEMP/apt.llvm.org.asc"
          fingerprint="$(gpg --show-keys --with-colons "$RUNNER_TEMP/apt.llvm.org.asc" | awk -F: '/^fpr:/ { print $10; exit }')"
          [[ "$fingerprint" == LLVM_APT_KEY_TOKEN ]]
          sudo install -D -m 0644 "$RUNNER_TEMP/apt.llvm.org.asc" /etc/apt/keyrings/ludus-apt.llvm.org.asc
          printf 'Types: deb\\nURIs: https://apt.llvm.org/noble/\\nSuites: llvm-toolchain-noble-LLVM_MAJOR_TOKEN\\nComponents: main\\nSigned-By: /etc/apt/keyrings/ludus-apt.llvm.org.asc\\n' \\
            | sudo tee /etc/apt/sources.list.d/ludus-apt.llvm.org.sources > /dev/null
          sudo apt-get update -qq
          sudo apt-get install -y -qq python3-venv clang-LLVM_MAJOR_TOKEN lld-LLVM_MAJOR_TOKEN binutils libwayland-dev wayland-protocols
          python3 -m venv VENV_TOKEN
'''

_MACOS_TOOLCHAIN = '''          # An SDK accepts only the exact compiler version it was built with, and
          # runner images can carry stale formula metadata; install the current bottle.
          brew update --quiet
          brew install python@3.12 llvm@LLVM_MAJOR_TOKEN
          python_bin="$(brew --prefix python@3.12)/bin/python3.12"
          llvm_prefix="$(brew --prefix llvm@LLVM_MAJOR_TOKEN)"
          "$python_bin" -m venv VENV_TOKEN
          echo "$llvm_prefix/bin" >> "$GITHUB_PATH"
          echo 'MACOSX_DEPLOYMENT_TARGET=14.0' >> "$GITHUB_ENV"
          echo "CXXFLAGS=-stdlib=libc++ -nostdinc++ -isystem $llvm_prefix/include/c++/v1" >> "$GITHUB_ENV"
'''

_HOST_TOOLS = '''          ref=$(cat TOOLS_REVISION_TOKEN)
          [[ "$ref" =~ ^[0-9a-f]{40}$ ]]
          VENV_TOKEN/bin/pip install cmake==3.29.6 ninja==1.11.1.3
          VENV_TOKEN/bin/pip install "ludus-tools @ git+https://github.com/The-Ludus-Project/Ludus.git@$ref#subdirectory=scripts/python"
          echo VENV_TOKEN/bin >> "$GITHUB_PATH"
'''

_SDK_STEP = r"""      - name: STEP_NAME_TOKEN
CONDITION_TOKEN        env:
          SDK_URL: ${{ URL_EXPRESSION_TOKEN }}
          SDK_SHA256: ${{ SHA_EXPRESSION_TOKEN }}
JOB_TOKEN_LINE        run: |
          python3 - <<'PYTHON'
          import hashlib, json, os, re, subprocess, urllib.request
          url, expected = os.environ['SDK_URL'], os.environ['SDK_SHA256']
          if not url.startswith('https://') or not re.fullmatch('[a-f0-9]{64}', expected):
              raise SystemExit('INVALID_SDK_TOKEN')
          digest, total = hashlib.sha256(), 0
          path = os.environ['RUNNER_TEMP'] + '/ludus-release-sdk.tar'
          # A private repository serves its release assets only to authenticated requests, and the
          # download redirects to signed storage that rejects a forwarded token: let gh fetch this
          # repository's assets with the job token. Other HTTPS URLs are downloaded directly.
          release = re.fullmatch('https://github.com/' + re.escape(os.environ['GITHUB_REPOSITORY']) + '/releases/download/([^/]+)/([^/]+)', url)
          if release:
              directory = os.environ['RUNNER_TEMP'] + '/ludus-release-sdk-download'
              subprocess.run(['gh', 'release', 'download', release[1], '--repo', os.environ['GITHUB_REPOSITORY'], '--pattern', release[2], '--dir', directory, '--clobber'], check=True)
              os.replace(directory + '/' + release[2], path)
              if os.path.getsize(path) > 4 * 1024 * 1024 * 1024:
                  raise SystemExit('SDK download exceeds limit')
              with open(path, 'rb') as source:
                  while block := source.read(1024 * 1024):
                      digest.update(block)
          else:
              with urllib.request.urlopen(url, timeout=30) as source, open(path, 'wb') as output:
                  if not source.geturl().startswith('https://'):
                      raise SystemExit('SDK redirect outside HTTPS')
                  while block := source.read(1024 * 1024):
                      total += len(block)
                      if total > 4 * 1024 * 1024 * 1024:
                          raise SystemExit('SDK download exceeds limit')
                      digest.update(block)
                      output.write(block)
          if digest.hexdigest() != expected:
              raise SystemExit('SDK archive digest mismatch')
          # Leave stderr on the job log so an install failure shows its diagnostic.
          result = subprocess.run(['ludus', '--json', 'sdk', 'install', '--archive', path, '--digest', expected], text=True, stdout=subprocess.PIPE, check=True)
          prefix = json.loads(result.stdout)['installed']['prefix']
          with open(os.environ['GITHUB_ENV'], 'a') as output:
              output.write('PREFIX_VARIABLE_TOKEN=' + prefix + '\n')
          PYTHON
"""


def has_tools_revision(project_dir: Path, tools_ref: str) -> bool:
    """Return whether the project already pins ``tools_ref``; fail with ``Conflict`` if it pins another commit.

    Release and CI setup share the pin, so whichever runs second reuses it.
    """
    path = project_dir / TOOLS_REVISION_RELPATH
    if path.is_symlink() or path.exists() is False:
        return False
    if path.is_file() is False or path.read_text(encoding="utf-8").strip() != tools_ref:
        raise ToolingError(CONFLICT, f"{TOOLS_REVISION_RELPATH} names a different Ludus commit; pass that "
                                     f"--tools-ref, or move the pin with `ludus project ci pin "
                                     f"{project_dir} --tools-ref {tools_ref}`")
    return True


def require_hosted_toolchain(platform: str) -> None:
    """Fail with ``InvalidProject`` when a generated workflow cannot install the pinned toolchain for ``platform``."""
    reason = _UNAVAILABLE_HOSTED_PLATFORMS.get(platform)
    if reason is not None:
        raise ToolingError(INVALID_PROJECT, reason)


def runner_for(platform: str) -> str:
    """Return the GitHub-hosted runner label for a native platform."""
    # GitHub, GitHub-hosted runners reference: explicit native CPU labels.
    # https://docs.github.com/en/actions/reference/runners/github-hosted-runners
    # macOS 14 images are deprecated (actions/runner-images#13518); SDKs keep a 14.0 deployment floor.
    # https://github.com/actions/runner-images/issues/13518
    return {"linux-x64": "ubuntu-24.04", "macos-arm64": "macos-15", "macos-x64": "macos-15-intel"}[platform]


def pinned_compiler() -> str:
    """Return the versioned C++ compiler that ``build_prerequisites`` installs on Linux."""
    return pinned_llvm_tool("clang++")


def _pin(text: str, venv: str) -> str:
    return (text.replace("LLVM_MAJOR_TOKEN", str(PINNED_LLVM_MAJOR))
            .replace("LLVM_APT_KEY_TOKEN", LLVM_APT_KEY_FINGERPRINT)
            .replace("TOOLS_REVISION_TOKEN", TOOLS_REVISION_RELPATH)
            .replace("VENV_TOKEN", venv))


def build_prerequisites(platform: str, venv: str) -> str:
    """Return ``run`` lines installing the pinned compiler and host tools into ``venv``."""
    toolchain = _MACOS_TOOLCHAIN if platform.startswith("macos-") else _LINUX_TOOLCHAIN
    return _pin(toolchain + _HOST_TOOLS, venv)


def host_tools(venv: str) -> str:
    """Return ``run`` lines installing only the pinned host tools (no compiler) into ``venv``."""
    return _pin("          python3 -m venv VENV_TOKEN\n" + _HOST_TOOLS, venv)


def release_sdk_step(name: str, invalid_message: str, *, url_variable: str = "LUDUS_RELEASE_SDK_URL",
                     sha_variable: str = "LUDUS_RELEASE_SDK_SHA256",
                     prefix_variable: str = "LUDUS_RELEASE_SDK_PREFIX", condition: str = "",
                     url_expression: str = "", sha_expression: str = "", pass_job_token: bool = True) -> str:
    """Return a step that installs the digest-pinned Release SDK named by repository variables.

    The step exports ``prefix_variable`` and fails the job with
    ``invalid_message`` unless ``url_variable`` holds an HTTPS URL and
    ``sha_variable`` a SHA-256 digest. ``url_expression`` and ``sha_expression``
    replace the ``vars.`` lookups with other workflow expressions, such as an
    earlier step's outputs. Without ``pass_job_token`` the step gets no
    ``github.token``, for URLs that are never this repository's own assets.
    A release asset of the workflow's own repository is fetched with ``gh
    release download`` and the job's read-only ``github.token``, so private
    repositories work; any other URL is downloaded directly without credentials.
    """
    return (_SDK_STEP.replace("STEP_NAME_TOKEN", name).replace("INVALID_SDK_TOKEN", invalid_message)
            .replace("URL_EXPRESSION_TOKEN", url_expression or "vars." + url_variable)
            .replace("SHA_EXPRESSION_TOKEN", sha_expression or "vars." + sha_variable)
            .replace("PREFIX_VARIABLE_TOKEN", prefix_variable)
            .replace("JOB_TOKEN_LINE", "          GH_TOKEN: ${{ github.token }}\n" if pass_job_token else "")
            .replace("CONDITION_TOKEN", f"        if: {condition}\n" if condition else ""))

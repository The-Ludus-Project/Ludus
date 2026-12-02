"""Install the optional Luau editor tools from the repository's archive pins."""
import hashlib
from pathlib import Path
import platform
import shutil
import tempfile
import urllib.request
import zipfile


def setup_script_editor(root, pins):
    machine = {"x86_64": "amd64", "aarch64": "arm64"}.get(platform.machine().lower(),
                                                           platform.machine().lower())
    system = platform.system().lower()
    host = f"{system}_{machine}"
    for name, pin in pins.items():
        archive = pin["archives"].get(host)
        if archive is None:
            raise ValueError(f"{name} has no pinned package for {host}")
        filename = name + (".exe" if system == "windows" else "")
        directory = Path(root) / "out" / "script-editor" / pin["version"]
        directory.mkdir(parents=True, exist_ok=True)
        destination = directory / filename
        receipt = directory / (filename + ".sha256")
        if destination.is_file() and receipt.is_file():
            if receipt.read_text() == f"{archive['sha256']} {file_hash(destination)}\n":
                continue
        with tempfile.TemporaryDirectory(dir=directory) as temporary:
            download = Path(temporary) / "release.zip"
            with urllib.request.urlopen(archive["url"], timeout=60) as response, download.open("wb") as output:
                shutil.copyfileobj(response, output)
            if file_hash(download) != archive["sha256"]:
                raise ValueError(f"{name} archive did not match its pinned SHA-256")
            executable = Path(temporary) / filename
            with zipfile.ZipFile(download) as bundle, bundle.open(filename) as member, executable.open("wb") as output:
                shutil.copyfileobj(member, output)
            executable.chmod(0o755)
            checksum = Path(temporary) / "receipt"
            checksum.write_text(f"{archive['sha256']} {file_hash(executable)}\n")
            executable.replace(destination)
            checksum.replace(receipt)


def file_hash(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()

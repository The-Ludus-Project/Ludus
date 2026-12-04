"""Build the pinned Intel Doxygen release with its upstream scanner correction."""

import os
import shutil
import subprocess
import tarfile


def patch_comment_scanner(path):
    # Doxygen 1.18.0 can index before a command without an options block.
    # https://github.com/doxygen/doxygen/commit/26e908779f448574c6b8918aff21a40565a89a57
    source = path.read_text()
    guard = "(idx > 1) && (yytext[idx-1] == 'f')"
    if source.count(guard) != 2:
        raise ValueError("Unexpected Doxygen source for the comment scanner backport")
    source = source.replace(guard, "(idx != DString::npos) && " + guard)
    for delimiter in ("'}'", '"}"'):
        lookup = f"size_t idxEnd = fullMatch.find({delimiter},idx+1);"
        if source.count(lookup) != 1:
            raise ValueError("Unexpected Doxygen source for the comment option lookup")
        source = source.replace(
            lookup,
            f"size_t idxEnd = DString::npos;\n"
            f"                                          if (idx != DString::npos) idxEnd = fullMatch.find({delimiter},idx+1);",
        )
    path.write_text(source)


def build_intel_backport(staging, doxygen_archive, bison_archive, minimum_macos):
    tools = {name: shutil.which(name) for name in ("cmake", "ninja", "make", "flex", "m4")}
    missing = ", ".join(name for name, path in tools.items() if path is None)
    if missing:
        raise ValueError(f"Intel Doxygen source bootstrap requires {missing} on PATH")
    if not hasattr(tarfile, "data_filter"):
        raise ValueError("Intel Doxygen source bootstrap requires Python 3.12 or later")
    jobs = str(min(6, os.cpu_count() or 1))
    for archive in (doxygen_archive, bison_archive):
        with tarfile.open(archive) as package:
            package.extractall(staging, filter="data")

    doxygen_source, = staging.glob("doxygen-*")
    bison_source, = staging.glob("bison-*")
    patch_comment_scanner(doxygen_source / "src/commentscan.l")
    subprocess.run(
        [str(bison_source / "configure"), "--disable-nls", "CC=/usr/bin/clang", "CFLAGS=-O0"],
        cwd=bison_source, check=True,
    )
    # Generate Bison's portability headers before building the parser generator. It can run in place.
    subprocess.run([tools["make"], "-j", jobs], cwd=bison_source, check=True)
    build_environment = os.environ | {"BISON_PKGDATADIR": str(bison_source / "data")}

    build = staging / "build"
    subprocess.run(
        [
            tools["cmake"], "-S", str(doxygen_source), "-B", str(build), "-G", "Ninja",
            f"-DCMAKE_MAKE_PROGRAM={tools['ninja']}",
            f"-DBISON_EXECUTABLE={bison_source / 'src/bison'}",
            f"-DFLEX_EXECUTABLE={tools['flex']}",
            f"-DCMAKE_OSX_DEPLOYMENT_TARGET={minimum_macos}",
            "-DCMAKE_OSX_ARCHITECTURES=x86_64", "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
            "-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF",
            "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O0 -DNDEBUG",
            "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O0 -DNDEBUG",
        ],
        env=build_environment, check=True,
    )
    subprocess.run(
        [tools["cmake"], "--build", str(build), "--parallel", jobs, "--target", "doxygen"],
        env=build_environment, check=True,
    )
    return build / "bin/doxygen"

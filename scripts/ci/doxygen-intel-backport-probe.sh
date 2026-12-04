#!/bin/sh
set -eu
path="$PWD/out"
cmake=$(command -v cmake)
ninja=$(command -v ninja)
jobs=$(sysctl -n hw.logicalcpu)
curl --fail --location --silent --show-error --output "$path/bison-3.8.2.tar.xz" https://ftp.gnu.org/gnu/bison/bison-3.8.2.tar.xz
curl --fail --location --silent --show-error --output "$path/doxygen-1.18.0.src.tar.gz" https://github.com/doxygen/doxygen/releases/download/Release_1_18_0/doxygen-1.18.0.src.tar.gz
mkdir -p "$path/doxygen-src"
printf '%s  %s\n' a1deed70a6785bbec95a2b2a9e419dc7f7b223a9d74a8644ae611c8e2dcdd354 "$path/doxygen-1.18.0.src.tar.gz" | shasum -a 256 -c
tar -xzf "$path/doxygen-1.18.0.src.tar.gz" --strip-components 1 -C "$path/doxygen-src"
python3 - <<'PY'
import hashlib
from pathlib import Path
path = Path("out/bison-3.8.2.tar.xz")
assert hashlib.sha256(path.read_bytes()).hexdigest() == "9bba0214ccf7f1079c5d59210045227bcf619519840ebfa80cd3849cff5a5bf2"
source = Path("out/doxygen-src/src/commentscan.l")
lexer = source.read_text()
old = "(idx > 1) && (yytext[idx-1] == 'f')"
assert lexer.count(old) == 2
lexer = lexer.replace(old, "(idx != DString::npos) && (idx > 1) && (yytext[idx-1] == 'f')")
for delimiter in ("'}'", '"}"'):
    old = f"size_t idxEnd = fullMatch.find({delimiter},idx+1);"
    assert lexer.count(old) == 1
    lexer = lexer.replace(old, f"size_t idxEnd = DString::npos;\n"
                              f"                                          if (idx != DString::npos) idxEnd = fullMatch.find({delimiter},idx+1);")
source.write_text(lexer)
PY
mkdir -p "$path/bison-src"
tar -xJf "$path/bison-3.8.2.tar.xz" --strip-components 1 -C "$path/bison-src"
cd "$path/bison-src"
./configure --prefix="$path/bison-install" --disable-nls CFLAGS=-O0
make -j"$jobs"
make install
"$cmake" -S "$path/doxygen-src" -B "$path/doxygen-build" -G Ninja   -DCMAKE_MAKE_PROGRAM="$ninja" -DBISON_EXECUTABLE="$path/bison-install/bin/bison"   -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DCMAKE_OSX_ARCHITECTURES=x86_64   -DCMAKE_BUILD_TYPE=Release '-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG'
"$cmake" --build "$path/doxygen-build" --parallel "$jobs" --target doxygen
"$path/doxygen-build/bin/doxygen" --version

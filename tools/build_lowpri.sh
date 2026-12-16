#!/bin/sh
# 優先度を下げて C++ をビルドする（並列ビルド中もほかのアプリが使えるように）。
#   sh tools/build_lowpri.sh [ターゲット ...]   既定は全部。Windows（Git Bash）では VS 2022、それ以外は Release
set -e
cd "$(dirname "$0")/.."
if [ -r /proc/$$/winpid ]; then  # Git Bash の $$ は Windows の PID ではない
  powershell -NoProfile -Command "(Get-Process -Id $(cat /proc/$$/winpid)).PriorityClass = '${PRIORITY:-BelowNormal}'" >/dev/null
  [ -f build/CMakeCache.txt ] || cmake -S cpp -B build -G "Visual Studio 17 2022" -A x64 >/dev/null
  T=""; for t in "$@"; do T="$T --target $t"; done
  cmake --build build --config Release $T -- -m:4 -v:m
else
  [ -f build/CMakeCache.txt ] || cmake -S cpp -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
  T=""; for t in "$@"; do T="$T --target $t"; done
  nice -n 10 cmake --build build $T -j4
fi

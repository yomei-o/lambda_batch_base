#!/bin/sh
# pano3d_wasm（pano2rig / ply2scene / ビューア）を決まったコミットで取ってくる。git には入れない（.gitignore）。
# MP4 の読み込みは batch/lpr と同じ mediakit（lpr_analyzer_cpp に同梱）を使うので、そちらも取ってくる。
#
#   sh batch/pano3d/fetch.sh
set -e
cd "$(dirname "$0")"
REPO=https://github.com/yomei-o/pano3d_wasm.git
COMMIT=b7180c0799dc8a90fadc37d5088a0a3b60390888
if [ ! -d pano3d_wasm/.git ]; then
  git clone -q $REPO pano3d_wasm
fi
git -C pano3d_wasm fetch -q origin
git -C pano3d_wasm checkout -q $COMMIT
sh ../lpr/fetch.sh >/dev/null
echo "pano3d_wasm $COMMIT"

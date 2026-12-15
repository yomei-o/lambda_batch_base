#!/bin/sh
# lpr_analyzer_cpp（解析・mediakit/FFmpeg・yolo_lpr の推論）を決まったコミットで取ってきて、
# BSD のモデルを models/ に並べる。どちらも git には入れない（.gitignore）。
#
#   sh batch/lpr/fetch.sh
set -e
cd "$(dirname "$0")"
REPO=https://github.com/yomei-o/lpr_analyzer_cpp.git
COMMIT=e57cbd2ae4f43f814e01e348d3f7b688b24666de
if [ ! -d lpr_analyzer_cpp/.git ]; then
  git clone -q $REPO lpr_analyzer_cpp
fi
git -C lpr_analyzer_cpp fetch -q origin
git -C lpr_analyzer_cpp checkout -q -f $COMMIT
# 推論を外（ONNX Runtime + CUDA）に差し替える口を足す（lpr_video を -DLPR_ORT_DIR でビルドしたときに使う。
# 付けても自前の推論の動きは変わらない）
git -C lpr_analyzer_cpp apply "$(pwd)/lpr_ort_hook.patch" "$(pwd)/lpr_segment.patch"

# lpr_analyzer_cpp のブラウザ版の「自前学習（BSD）」と同じ組み合わせ。
# docs/models/plate_det_v8n_*.onnx（AGPL-3.0）は使わない
A=lpr_analyzer_cpp/docs
mkdir -p models
cp $A/models_bsd/plate_det_scratch_640.onnx models/plate_det_640.onnx
cp $A/models_bsd/plate_det_scratch_320.onnx models/plate_det_320.onnx
cp $A/models_bsd/plate_ocr_syn1.onnx        models/plate_ocr.onnx
cp $A/models/plate_corner.onnx              models/plate_corner.onnx
cp $A/models/labels.txt                     models/labels.txt
echo "lpr_analyzer_cpp $COMMIT, models in $(pwd)/models"

#!/bin/sh
# 360°（または VR180）の mp4 → ブラウザで歩き回れる 3D マップ（pano3d_wasm のビューア用）。
# Batch の GPU ジョブ（COLMAP の CUDA 版のコンテナ）で動かす。手順は pano3d_wasm の scripts/*.ps1 と同じ。
#
#   pano3d.sh <input.mp4> <work> <out> [fps] [vr180 0|1] [dense 0|1] [stride] [max_size] [max_width]
#
# 道具（pano_frames / pano2rig / ply2scene）は $PANO3D_DIR、colmap は PATH から。
# 出力: <out>/scene.p3d, scene.p3d.json, pano/<frame>.jpg（html/pano3d/ のビューアが読む）、
#       colmap/{database.db, sparse/}（あとから写真を足す pano3d_photos.sh が使う）
set -e
IN=$1; WORK=$2; OUT=$3
FPS=${4:-3}; VR180=${5:-0}; DENSE=${6:-1}; STRIDE=${7:-4}; MAXSIZE=${8:-640}; MAXW=${9:-2048}
T=${PANO3D_DIR:?PANO3D_DIR is not set}
export QT_QPA_PLATFORM=offscreen

step() {
  name=$1; shift
  echo "== $name"
  t0=$(date +%s)
  "$@"
  echo "== $name done in $(( $(date +%s) - t0 )) s"
}

mkdir -p "$WORK/frames" "$OUT/pano"
DB="$WORK/database.db"
rm -f "$DB"

step "extract frames" "$T/pano_frames" "$IN" "$WORK/frames" --fps "$FPS" --max-width "$MAXW"
if [ "$VR180" = 1 ]; then V="--vr180"; else V=""; fi
step "pano2rig" "$T/pano2rig" "$WORK/frames" "$WORK" --views 8 --size 800x600 --hfov 90 $V

step "feature_extractor" colmap feature_extractor --database_path "$DB" --image_path "$WORK/images" \
  --ImageReader.single_camera_per_folder 1 --FeatureExtraction.use_gpu 1
step "rig_configurator" colmap rig_configurator --database_path "$DB" --rig_config_path "$WORK/rig_config.json"
step "sequential_matcher" colmap sequential_matcher --database_path "$DB" --SequentialMatching.overlap 10 \
  --FeatureMatching.use_gpu 1
mkdir -p "$WORK/sparse"
step "global_mapper" colmap global_mapper --database_path "$DB" --image_path "$WORK/images" \
  --output_path "$WORK/sparse" --GlobalMapper.refine_sensor_from_rig 0 \
  --GlobalMapper.ba_refine_focal_length 0 --GlobalMapper.ba_refine_extra_params 0
SPARSE="$WORK/sparse/0"
[ -d "$SPARSE" ] || { echo "SfM failed: no model"; exit 1; }

mkdir -p "$WORK/sparse_txt"
step "model_converter" colmap model_converter --input_path "$SPARSE" --output_path "$WORK/sparse_txt" --output_type TXT

if [ "$DENSE" = 1 ]; then
  # Stride 枚目ごとのフレームだけで MVS（隣り合う 360° のフレームはほとんど重なるので、範囲はあまり減らない）
  (cd "$WORK/images" && find . -type f -name '*.jpg' | sed 's|^\./||' | while read -r p; do
     n=$(basename "$p" .jpg | sed 's/^0*//'); [ -z "$n" ] && n=0
     [ $(( (n - 1) % STRIDE )) -ne 0 ] && echo "$p"
   done) > "$WORK/dense_drop.txt"
  mkdir -p "$WORK/sparse_dense"
  step "image_deleter" colmap image_deleter --input_path "$SPARSE" --output_path "$WORK/sparse_dense" \
    --image_names_path "$WORK/dense_drop.txt"
  rm -rf "$WORK/dense"
  step "image_undistorter" colmap image_undistorter --image_path "$WORK/images" --input_path "$WORK/sparse_dense" \
    --output_path "$WORK/dense" --output_type COLMAP --max_image_size "$MAXSIZE" --num_patch_match_src_images 8
  step "patch_match_stereo" colmap patch_match_stereo --workspace_path "$WORK/dense" --workspace_format COLMAP \
    --PatchMatchStereo.geom_consistency 1 --PatchMatchStereo.max_image_size "$MAXSIZE" \
    --PatchMatchStereo.num_iterations 3 --PatchMatchStereo.num_samples 10
  step "stereo_fusion" colmap stereo_fusion --workspace_path "$WORK/dense" --workspace_format COLMAP \
    --input_type geometric --output_path "$WORK/dense/fused.ply" --StereoFusion.min_num_pixels 2
  step "ply2scene" "$T/ply2scene" "$WORK/dense/fused.ply" "$WORK/sparse_txt/images.txt" "$OUT/scene.p3d"
else
  # 疎な点だけ（速い。写真モードで歩くには十分）
  step "sparse ply" colmap model_converter --input_path "$SPARSE" --output_path "$WORK/sparse.ply" --output_type PLY
  step "ply2scene" "$T/ply2scene" "$WORK/sparse.ply" "$WORK/sparse_txt/images.txt" "$OUT/scene.p3d" --min-neighbors 0
fi

# 位置が求まったフレームのパノラマだけを出す
n=0
for f in $(sed -n 's/.*"frame": "\([^"]*\)".*/\1/p' "$OUT/scene.p3d.json"); do
  cp "$WORK/frames/$f" "$OUT/pano/$f"
  n=$((n + 1))
done
echo "panoramas: $n"

# あとから写真の撮影位置を求める（pano3d_photos.sh）ために、特徴点のデータベースと位置合わせのモデルを残す
mkdir -p "$OUT/colmap/sparse"
cp "$DB" "$OUT/colmap/database.db"
cp "$SPARSE"/* "$OUT/colmap/sparse/"
du -sh "$OUT" "$OUT/colmap"

#!/bin/sh
# 3D マップ（pano3d.sh の結果）に、別に撮った写真（jpg / png）の撮影位置を足す。pano3d_wasm の
# scripts/register_photos.ps1 と同じ手順: 写真ごとに焦点距離不明のカメラで特徴点 → 地図の全部の視点と対応づけ →
# image_registrator → photo2markers。地図のデータは書き換えない（データベースは作業フォルダに写して使う）。
#
#   pano3d_photos.sh <input> <work> <out> <map_job_id>
#
# input は写真を入れた tar（中の titles.txt に「ファイル名<TAB>表示名」を書ける）か、jpg / png 1 枚。
# 地図は同じ DATA_ROOT の jobs/<map_job_id>/out/（out の 2 つ上が jobs/）。
# 出力: <out>/markers.json（ビューア用。img は query/<名前>）、<out>/query/<名前>、<out>/photos.txt（結果の一覧）
set -e
IN=$1; WORK=$2; OUT=$3; MAP=$4
T=${PANO3D_DIR:?PANO3D_DIR is not set}
export QT_QPA_PLATFORM=offscreen
M="$(dirname "$(dirname "$OUT")")/$MAP/out"

step() {
  name=$1; shift
  echo "== $name"
  t0=$(date +%s)
  "$@"
  echo "== $name done in $(( $(date +%s) - t0 )) s"
}

if [ ! -f "$M/colmap/database.db" ] || [ ! -f "$M/scene.p3d.json" ]; then
  echo "この地図には写真を足すためのデータがありません（写真の追加に対応する前に作った地図です。地図を作り直してください）" >&2
  exit 1
fi

rm -rf "$WORK/in" "$WORK/q"
mkdir -p "$WORK/in" "$WORK/q" "$OUT/query"
if tar -tf "$IN" >/dev/null 2>&1; then
  tar -xf "$IN" -C "$WORK/in"
else
  case "$(od -An -tx1 -N4 "$IN" | tr -d ' \n')" in
    ffd8ff*) cp "$IN" "$WORK/in/photo.jpg" ;;
    89504e47) cp "$IN" "$WORK/in/photo.png" ;;
    *) echo "入力が tar でも jpg / png でもありません" >&2; exit 1 ;;
  esac
fi

# 名前は英数字と _ - だけに（COLMAP と URL のため）。表示名は titles.txt か元の名前
: > "$WORK/titles.tsv"
i=0
find "$WORK/in" -type f | sort | while read -r f; do
  base=$(basename "$f")
  ext=$(echo "${base##*.}" | tr 'A-Z' 'a-z')
  case "$ext" in jpg|jpeg|png) ;; *) continue ;; esac
  [ "$ext" = jpeg ] && ext=jpg
  i=$((i + 1))
  n=$(printf 'p%04d.%s' "$i" "$ext")
  cp "$f" "$WORK/q/$n"
  title=""
  [ -f "$WORK/in/titles.txt" ] && title=$(awk -F '\t' -v b="$base" '$1 == b { print $2; exit }' "$WORK/in/titles.txt")
  [ -n "$title" ] || title=$base
  printf '%s\t%s\n' "$n" "$title" >> "$WORK/titles.tsv"
done
COUNT=$(wc -l < "$WORK/titles.tsv")
[ "$COUNT" -gt 0 ] || { echo "写真（jpg / png）がありません" >&2; exit 1; }
echo "photos: $COUNT"

DB="$WORK/database.db"
cp "$M/colmap/database.db" "$DB"
step "feature_extractor" colmap feature_extractor --database_path "$DB" --image_path "$WORK/q" \
  --ImageReader.camera_model SIMPLE_RADIAL --FeatureExtraction.use_gpu 1
mkdir -p "$WORK/sparse_txt" "$WORK/sparse_reg" "$WORK/sparse_reg_txt"
step "model_converter" colmap model_converter --input_path "$M/colmap/sparse" --output_path "$WORK/sparse_txt" --output_type TXT
# 写真ごとに、位置が決まっている全部の視点と組にする（定点カメラは歩いた道のどこを見ていてもよいので）
awk 'NR > 0 && $1 ~ /^[0-9]+$/ && ($NF ~ /\.jpg$/ || $NF ~ /\.png$/) && NF >= 10 { print $NF }' "$WORK/sparse_txt/images.txt" > "$WORK/views.txt"
cut -f1 "$WORK/titles.tsv" | while read -r q; do sed "s|^|$q |" "$WORK/views.txt"; done > "$WORK/pairs.txt"
echo "pairs: $(wc -l < "$WORK/pairs.txt")"
step "matches_importer" colmap matches_importer --database_path "$DB" --match_list_path "$WORK/pairs.txt" \
  --match_type pairs --FeatureMatching.use_gpu 1
step "image_registrator" colmap image_registrator --database_path "$DB" --input_path "$M/colmap/sparse" \
  --output_path "$WORK/sparse_reg"
step "model_converter" colmap model_converter --input_path "$WORK/sparse_reg" --output_path "$WORK/sparse_reg_txt" --output_type TXT

# photo2markers に「名前=表示名」を並べる
set --
while IFS="$(printf '\t')" read -r n title; do
  set -- "$@" "$n=$title"
done < "$WORK/titles.tsv"
step "photo2markers" "$T/photo2markers" "$WORK/sparse_reg_txt/images.txt" "$M/scene.p3d.json" "$OUT/markers.json" "$@" \
  > "$OUT/photos.txt"
cat "$OUT/photos.txt"
cut -f1 "$WORK/titles.tsv" | while read -r n; do cp "$WORK/q/$n" "$OUT/query/$n"; done
REG=$(grep -c "3D points" "$OUT/photos.txt" || true)
echo "registered: $REG / $COUNT"
[ "$REG" -gt 0 ] || { echo "どの写真も位置が決まりませんでした（地図に写っている場所の写真か確かめてください）" >&2; exit 1; }

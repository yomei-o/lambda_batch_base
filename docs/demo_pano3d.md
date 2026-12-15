# デモ: 360° 動画から 3D マップ（`html/pano3d/`）

360° カメラ（または VR180）で歩きながら撮った mp4 をブラウザから上げると、AWS Batch の **GPU** で 3D マップを作り、
できた地図を **ブラウザだけ**（WebAssembly、GPU 不要）で歩き回って見られるアプリです。
地図づくりと表示は [pano3d_wasm](https://github.com/yomei-o/pano3d_wasm) をそのまま使っています。

* ログイン画面とメイン画面はこのアプリ専用（`/html/pano3d/login.html`）。ローカルアカウントか Safie アカウントで入る
* 会社の中に **プロジェクト** を作り、動画は何本でもまとめて上げる。1 本ずつ別の GPU ジョブになり、並行して作られる
* 進み具合を段階（コマ切り出し → 視点に展開 → 特徴点 → 対応づけ → 位置合わせ → 深度推定 → 点群 → 地図に変換）で表示
* できたら「3D で見る」でビューア（`/html/pano3d/viewer.html?job=<id>`）が開く
* 解析中の「中止」、動画と結果をまとめて消す「削除」、プロジェクトごとの削除

```
ブラウザ（html/pano3d/）
  │ project_create → upload（S3 へ直接）→ job_submit {type: "pano3d", params: {fps, vr180, dense, stride}}
  ▼
Lambda ──▶ AWS Batch の GPU キュー（jobs.json の "batch": "gpu" → BATCH_JOB_QUEUE_GPU）
             │ EC2 g5.xlarge（NVIDIA A10G）、コンテナは公式の colmap/colmap（CUDA）
             │ batch_worker → sh ${PANO3D_DIR}/pano3d.sh {input} {work} {out} ...
             │   pano_frames     mp4 → 正距円筒のコマ（3 枚/秒、同梱の FFmpeg）
             │   pano2rig        1 コマ → 8 方向の透視画像（COLMAP の rig）
             │   colmap          feature_extractor → rig_configurator → sequential_matcher → global_mapper
             │                   → image_undistorter → patch_match_stereo（GPU）→ stereo_fusion
             │   ply2scene       点群 → scene.p3d（ビューア用）
             ▼
   S3 Files（/mnt/data）の jobs/<id>/out/{scene.p3d, scene.p3d.json, pano/*.jpg}
  ◀── viewer.html が job_file_url（presigned GET）で読んで、WebAssembly で描く
```

## かかる時間と大きさ（実測）

AWS の `g5.xlarge`（A10G、4 vCPU）、[AIST のサンプル](https://github.com/stella-cv/stella_vslam) の
エントランスホール（54 秒、1920×960、RICOH THETA S）:

| 段階 | 時間 |
|---|---|
| コマ切り出し（162 コマ）・8 方向に展開・特徴点 | 約 70 秒 |
| 対応づけ（sequential_matcher） | 196 秒 |
| 位置合わせ（global_mapper） | 197 秒。162 か所すべて位置が決まった |
| 深度推定（patch_match_stereo、GPU） | 1679 秒（28 分） |
| 点群 → 地図 | 約 20 秒。192 万点 → 111 万点 |
| 合計 | 36 分（ほかに GPU マシンの起動に数分） |

結果は `scene.p3d` が 17 MB、撮影位置の写真（`pano/`）が 162 枚で、合わせて約 80 MB。
「細かい点群も作る」を切る（`dense=0`）と深度推定を飛ばします。同じ動画で **10 分 46 秒**（実測。対応づけ 312 秒、
位置合わせ 232 秒。ほかに GPU マシンの起動に約 6 分）で、3D モードの点群は位置合わせの粗いものになります
（写真で歩くモードはそのまま使えます）。

あとから写真を足すために、地図のジョブは `out/colmap/`（特徴点のデータベースと位置合わせのモデル）も残します。
AIST のサンプルで約 590 MB です。写真の位置合わせ（下の「写真の撮影位置」）は 5 枚で 40 秒でした（特徴点 5 秒、
地図の 1296 視点との対応づけ 6480 組で 18 秒、位置合わせ 2 秒。GPU マシンが起動済みのとき）。

## 必要なもの

* Linux（x86_64、または aarch64 からのクロス）で `cmake`、`g++` 9 以上、`git`（Windows なら WSL の Ubuntu で）
* AWS: README の「AWS に置くとき」の土台に加えて、**GPU インスタンスの上限**（Service Quotas の
  「Running On-Demand G and VT instances」の vCPU。g5.xlarge 1 台で 4）
* 手元で地図まで作るなら、NVIDIA の GPU と COLMAP（CUDA 版）の入った Linux

## 1. 道具を作る

```sh
sh batch/pano3d/fetch.sh
```

[pano3d_wasm] を決まったコミットで `batch/pano3d/pano3d_wasm/` に取ってきて、コマの切り出しに使う FFmpeg
（mediakit）のために `batch/lpr/fetch.sh` も呼びます。どちらも git には入りません。

```sh
# Linux（x86_64）でそのまま
cmake -S batch/pano3d -B build-p3d -DCMAKE_BUILD_TYPE=Release && cmake --build build-p3d -j

# aarch64 の Linux から x86_64（Batch 用）へクロスするとき
cmake -S batch/pano3d -B build-p3d-x64 -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake
cmake --build build-p3d-x64 -j
```

できるのは完全に静的リンクした 4 本です（COLMAP の公式イメージの中でもそのまま動く）:

| 道具 | 中身 |
|---|---|
| `pano_frames` | mp4 → `%05d.jpg`（`--fps 3 --max-width 2048`）。このリポの `batch/pano3d/pano_frames.cpp` |
| `pano2rig` | 正距円筒のコマ → 8 方向（各 800×600、水平画角 90°）の透視画像と `rig_config.json`。pano3d_wasm の tools |
| `ply2scene` | COLMAP の点群と位置 → `scene.p3d` / `scene.p3d.json`。pano3d_wasm の tools |

ビューア（`html/pano3d/viewer.html`、`viewer.js`、`viewer.wasm`）はリポジトリに入っているので、作り直す必要はありません。
pano3d_wasm を新しくしたときだけ:

```sh
python batch/pano3d/make_viewer.py batch/pano3d/pano3d_wasm        # viewer.html（job の結果を読むフックを足す）
em++ -O3 -msimd128 -std=c++17 batch/pano3d/pano3d_wasm/viewer/wasm_main.cpp batch/pano3d/pano3d_wasm/viewer/renderer.cpp \
     -s ALLOW_MEMORY_GROWTH=1 -s INITIAL_MEMORY=64MB -s EXPORTED_RUNTIME_METHODS=HEAPU8 -s ENVIRONMENT=web \
     -o html/pano3d/viewer.js                                          # viewer.js と viewer.wasm（Emscripten）
```

## 2. 手元で試す

画面とサーバのやりとり（ログイン、プロジェクト、アップロード、中止・削除）は GPU なしで試せます。
地図づくりまで手元で回すには、NVIDIA の GPU と `colmap`（CUDA 版）が PATH にある Linux で:

```sh
cmake -S cpp -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
mkdir -p p3d && cp build-p3d/pano_frames build-p3d/pano2rig build-p3d/ply2scene build-p3d/photo2markers \
      batch/pano3d/pano3d.sh batch/pano3d/pano3d_photos.sh p3d/
PANO3D_DIR=$PWD/p3d ADMIN_PASSWORD=pw PORT=8000 \
  WORKER_CMD="build/batch_worker --spec spec/jobs.json" build/lambda_server

# 別の端末で、お試し用の会社とユーザ
python client/make_demo_user.py --base http://127.0.0.1:8000 --admin-password pw \
    --company デモ社 --user alice --password alice-pw
```

`http://127.0.0.1:8000/html/pano3d/login.html` を開いて alice で入ります。
このリポジトリで地図づくりまで確かめたのは AWS の GPU だけで、手元の Linux + GPU では試していません
（手順は pano3d_wasm の `scripts/*.ps1` を Windows のビルド機で回したものと同じです）。

`pano3d.sh` は単体でも動きます:

```sh
PANO3D_DIR=$PWD/p3d sh batch/pano3d/pano3d.sh video.mp4 work out   # [fps 3] [vr180 0] [dense 1] [stride 4]
```

## 3. AWS に置く

README の「AWS に置くとき」の土台（VPC、S3 + S3 Files、Lambda）ができている前提で、GPU のために足すものです。
ひな形は `deploy/batch/` にあります（`<...>` を自分の値に）。

### 3-1. 道具を S3 に置く

```sh
B=s3://<バケット>
for t in pano_frames pano2rig ply2scene photo2markers; do
  x86_64-linux-gnu-strip -o $t build-p3d-x64/$t       # strip は任意
  aws s3 cp $t $B/_app/pano3d/$t
done
aws s3 cp batch/pano3d/pano3d.sh        $B/_app/pano3d/pano3d.sh
aws s3 cp batch/pano3d/pano3d_photos.sh $B/_app/pano3d/pano3d_photos.sh
aws s3 cp spec/jobs.json $B/_app/jobs.json          # pano3d の種類が入ったもの
# _app/batch_worker は CPU のジョブと共通（deploy/lambda/package.sh の out/app/batch_worker）
```

### 3-2. GPU のコンピューティング環境とキュー

```sh
aws ec2 create-launch-template --launch-template-name lbb-gpu-lt \
    --launch-template-data file://deploy/batch/launch_template_gpu.json      # ディスク 100 GB（COLMAP のイメージが大きい）
aws batch create-compute-environment --cli-input-json file://deploy/batch/compute_env_gpu.json
aws batch create-job-queue --job-queue-name lbb-gpu-queue --priority 1 \
    --compute-environment-order order=1,computeEnvironment=lbb-gpu
```

* `ec2Configuration` の `imageType` は **`ECS_AL2023_NVIDIA`**（`ECS_AL2_NVIDIA` は「Amazon Linux 2 is end-of-life」で作れない）
* `minvCpus: 0` なので、ジョブが無いときは GPU のマシンは止まっていて料金はかかりません。そのかわり最初のジョブは起動に数分待ちます
* インスタンスロールは ECS の標準の `ecsInstanceRole`（`AmazonEC2ContainerServiceforEC2Role`）
* サブネットとセキュリティグループは Fargate の環境と同じ（プライベートサブネット、NAT 経由で Docker Hub からイメージを取る）

### 3-3. ジョブ定義

```sh
aws batch register-job-definition --cli-input-json file://deploy/batch/jobdef_gpu.json
```

* イメージは公式の `colmap/colmap`。**タグを固定**します（`latest` は中身が変わる）。このリポジトリで確かめたのは
  `colmap/colmap:20261109.9263`（COLMAP 4 系、CUDA 12.9）
* `resourceRequirements` に `GPU: 1`、`platformCapabilities: ["EC2"]`。メモリは g5.xlarge（16 GB）に収まる 14000 MB
* S3 Files のボリュームは Fargate と同じ書き方でそのまま使えます
* コマンドは `_app/pano3d` を `/tmp/pano3d` にコピー → `PANO3D_DIR=/tmp/pano3d` → ワーカー

### 3-4. Lambda

環境変数を 2 つ足します。`jobs.json` で `"batch": "gpu"` の種類だけがこちらに出ます（ほかは今までどおり）。

```
BATCH_JOB_QUEUE_GPU=lbb-gpu-queue
BATCH_JOB_DEFINITION_GPU=lbb-worker-gpu
```

zip を更新すれば `/html/pano3d/` の画面とビューアも入ります。`.wasm` は両方のサーバが `application/wasm` で出します。

### 3-5. 使い始める

1. 管理画面（`/html/admin_login.html`）で会社を作り、使う人をメンバーに足す
2. `https://<関数 URL>/html/pano3d/login.html` でログイン
3. プロジェクトを作って、360° の mp4 をドロップ → 「アップロードして作る」
4. 「完了」になったら「3D で見る」

## 動画とビューア

* 入力は **正距円筒図法（2:1）の H.264 の mp4**。確かめたのは AIST のサンプル（RICOH THETA S、1920×960、歩きながら撮ったもの）。
  カメラの専用形式（デュアル魚眼など）は、カメラのアプリで正距円筒に書き出してから
* VR180 は「VR180（前半分だけ）」を選ぶ（`pano2rig --vr180`）
* 位置が決まらなかったコマがあると、画面の「撮影位置 N か所」が切り出したコマ数より少なくなります
* ビューアの操作（pano3d_wasm と同じ）: ドラッグで見回す、ホイールでズーム、W/S/A/D かクリックで前後左右の
  撮影位置へ、右下のミニマップをクリックで近くの撮影位置へ。写真で歩くモードと点群の 3D モードを切り替えられます

## 写真の撮影位置

地図ができたら、同じ場所で別に撮った写真（jpg / png。定点カメラの画像など）を足すと、ビューアの地図の上に
撮った位置と向きが出ます。右上の一覧から写真を選ぶと、いちばん近い撮影位置へ移って写真の向きを見ます。

* 画面: 完了した地図の詳細の「写真の撮影位置」で写真を選んで「写真を足す」。**何回でも足せます**（1 回ぶんずつ
  別のジョブになり、1 回ぶんずつ消せます）。地図を消すと、その地図に足した写真も消えます
* 中身: 種類 `pano3d_photos`（GPU）。画面は選んだ写真を 1 つの tar（`001.jpg` …と、元の名前を書いた `titles.txt`）
  にしてアップロードし、パラメータ `map` に地図のジョブを渡します。`batch/pano3d/pano3d_photos.sh` が
  pano3d_wasm の `register_photos.ps1` と同じ手順（写真ごとに焦点距離不明のカメラで特徴点 → 地図の全部の視点と
  対応づけ → `image_registrator` → `photo2markers`）で `markers.json` を書きます。jpg / png 1 枚をそのまま入力にもできます
* 地図のデータは書き換えません。地図のジョブが残す `out/colmap/`（特徴点のデータベースと位置合わせのモデル。
  AIST のサンプルで約 590 MB）を作業フォルダに写して使います。**写真の追加に対応する前に作った地図には
  このデータが無いので、地図を作り直してください**
* `map` は「同じ会社の、`pano3d` の、完了したジョブ」でなければサーバが断ります（`jobs.json` の `"job_type"`）。
  ほかの会社の地図を指すことはできません
* ビューアは `?job=<地図>&project=<プロジェクト>` で開き、そのプロジェクトでこの地図に足した写真のジョブの
  `markers.json` を全部まとめて表示します
* 確かめたこと: AIST の動画から、地図に使ったコマの間の時刻を普通の画角（水平 70°）で切り出した 4 枚と、
  関係のないノイズの画像 1 枚で「5 枚中 4 枚」。4 枚とも、切り出した時刻に当たる撮影位置（±2 コマ）に置かれ、
  一覧で選ぶと写真と同じ向きの景色になりました。ノイズは「not registered」
* 位置が決まるのは、地図に写っている場所を、ある程度重なって写した写真だけです。決まらなかった写真は
  「N 枚中 M 枚の位置が決まりました」の差に出ます

## 仕組み（作り替えるときに見るところ）

| ファイル | 役目 |
|---|---|
| `spec/jobs.json` の `pano3d` | 手順（`sh ${PANO3D_DIR}/pano3d.sh ...`）、パラメータ、`"batch": "gpu"`、`"viewer"` |
| `batch/pano3d/pano3d.sh` | 地図づくりの全手順。段階ごとに `== 名前` と `== 名前 done in N s` をログに出す（画面の段階表示がこれを読む） |
| `batch/pano3d/pano_frames.cpp` | mp4 → コマ |
| `spec/jobs.json` の `pano3d_photos`、`batch/pano3d/pano3d_photos.sh` | 写真の撮影位置（上の「写真の撮影位置」） |
| `html/pano3d/index.html` | このアプリの画面（段階の表示、「3D で見る」、写真を足す） |
| `html/pano3d/viewer.html` | pano3d_wasm のビューアに、`?job=<id>` のとき結果を `job_file_url` 経由で読むフックを足したもの（`make_viewer.py` が作る） |
| `html/app/` | 車番認識のデモと共通の部分（ログイン、プロジェクト、複数アップロード、中止・削除） |

サーバの側は、種類ごとにキューを選ぶ（`"batch"`）ところ以外、GPU のための特別なことはしていません。
別の GPU の解析を載せるなら、`jobs.json` に `"batch": "gpu"` の種類を足すだけで同じキューに出ます。

## うまくいかないとき

* **ジョブが RUNNABLE のまま**: GPU インスタンスの上限（Service Quotas）が 0、そのリージョン・AZ に g5 が無い、
  コンピューティング環境の `maxvCpus` が足りない。**g5 の在庫切れ**（Auto Scaling の履歴に `InsufficientInstanceCapacity`）
  もある。実際に 17 分待った。ひな形は在庫切れに備えて g6.xlarge（L4）と g4dn.xlarge（T4）も使えるようにしてある
* **`mkdir: cannot create directory '/mnt/data/jobs/<id>/out': Permission denied`**: S3 に直接 `jobs/<id>/job.json`
  を置いて試したとき。`jobs/<id>/` に所有者のメタデータ（`file-owner: 1000` など）が要る。サーバ経由なら起きない
* **位置合わせで撮影位置が少ない**: コマどうしの重なりが足りないと位置が決まりません。`fps`（切り出す枚数）を上げると
  コマの間隔が詰まります
* **深度推定が長すぎる**: `stride`（深度推定に使うコマの間隔、既定 4）を大きくするか、「細かい点群」を切る
* **「3D で見る」ですぐ開けない**: 結果は書き終えて約 1 分で S3 に出ます。ビューアは自動で待ちます
* **写真を足すと「この地図には写真を足すためのデータがありません」**: 写真の追加に対応する前に作った地図です。作り直してください
* **写真の位置が決まらない**: 地図の範囲の外を写した写真、地図の動画と明るさや季節が大きく違う写真、
  白い壁だけのように特徴の少ない写真は決まりにくいです

## ライセンス

* このリポジトリ: MIT。pano3d_wasm: MIT（stb は public domain / MIT）
* COLMAP: BSD（公式の Docker イメージをそのまま使い、同梱はしていない）
* FFmpeg（mediakit が同梱）: LGPL 2.1。`pano_frames` は静的リンクしているので、配るときは FFmpeg のソースと
  再リンクの手段を用意してください
* AIST のサンプル動画: stella_vslam のチュートリアルで公開されているもの。このリポジトリには入れていません

[pano3d_wasm]: https://github.com/yomei-o/pano3d_wasm

# デモ: ナンバープレート認識（`html/lpr/`）

防犯カメラの動画（mp4）をブラウザから上げると、AWS Batch で解析して、通過した車の時刻とナンバーを
表と CSV にして返すアプリです。lambda_batch_base の上に「重い解析を 1 つ載せる」例として作ってあります。

* ログイン画面とメイン画面はこのアプリ専用（`/html/lpr/login.html`）。ローカルアカウントか Safie アカウントで入る
* 会社の中に **プロジェクト** を作り、動画は何本でもまとめて上げる。1 本ずつ別の Batch ジョブになり、並行して解析される
* 結果は画面の表、1 本ごとの `plates.csv`、プロジェクト全部をまとめた CSV（動画の名前の列付き）
* 解析中の「中止」、動画と結果をまとめて消す「削除」、プロジェクトごとの削除

```
ブラウザ（html/lpr/）
  │ 1. ログイン（/api/user/v0/login か Safie）
  │ 2. project_create / project_list
  │ 3. upload_create → presigned URL へ直接 PUT（S3）→ upload_complete
  │ 4. job_submit {type: "plate", project_id, params: {start, end, interval}}
  ▼
Lambda（C++ か Python。同じ API）──▶ AWS Batch（Fargate の CPU、GPU を用意すれば GPU）
                                        │ batch_worker が spec/jobs.json の plate の手順を実行:
                                        │   ${LPR_DIR}/lpr_video --models ... --out {out} ... {input}
                                        ▼
                            S3 Files（/mnt/data）の jobs/<id>/out/plates.csv など
  ◀── 5. job_status で進み具合、job_file_url（presigned GET）で plates.csv を読んで表に
```

解析の中身は [lpr_analyzer_cpp](https://github.com/yomei-o/lpr_analyzer_cpp) のブラウザ版と同じ
（検出 → 4 隅の補正 → 文字の認識 → 追跡）で、`batch/lpr/lpr_video.cpp` がそれを mp4 に対して回します。
MP4 の読み込みと H.264 のデコードは同梱の FFmpeg（必要な分だけ、mediakit）なので、ffmpeg コマンドは要りません。

## 必要なもの

* Linux（x86_64、または aarch64 からのクロス）で `cmake`、`g++` 9 以上、`git`
  （Windows なら WSL の Ubuntu で）
* 手元で試すだけなら AWS は要りません
* AWS に置くときは、README の「AWS に置くとき」の土台（VPC、S3 + S3 Files、Lambda、Batch の Fargate 環境）

## 1. 解析プログラムを作る

```sh
sh batch/lpr/fetch.sh
```

[lpr_analyzer_cpp] を決まったコミットで `batch/lpr/lpr_analyzer_cpp/` に取ってきて、モデルを
`batch/lpr/models/` に並べます（どちらも git には入りません）。使うモデルは自前学習の **BSD-3-Clause** のもの
（`plate_det_scratch_640/320` → `plate_det_640/320.onnx`、`plate_ocr_syn1` → `plate_ocr.onnx`、`plate_corner.onnx`、
`labels.txt`）。AGPL の検出器（`plate_det_v8n_*`）は使いません。

```sh
# Linux（x86_64）でそのまま
cmake -S batch/lpr -B build-lpr -DCMAKE_BUILD_TYPE=Release && cmake --build build-lpr -j

# aarch64 の Linux から x86_64（Batch 用）へクロスするとき
cmake -S batch/lpr -B build-lpr-x64 -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake
cmake --build build-lpr-x64 -j
```

できるのは完全に静的リンクした `lpr_video` 1 本です（どの Linux イメージでも動く）。単体で試せます:

```sh
build-lpr/lpr_video --models batch/lpr/models --out out --end 300 movie.mp4
#   --start S --end S   解析する範囲（秒。end 0 は最後まで）
#   --coarse 0.5        全体を探す間隔（秒）。車が見つかったところだけ細かく見る
#   --threads N         既定は CPU の数。長い動画は時間で区切ってスレッドに分ける
```

出力（`--out` のフォルダ）:

| ファイル | 中身 |
|---|---|
| `plates.csv` | UTF-8 BOM 付き（Excel でそのまま開ける）。列は `no,time,t_first,t_last,plate,region,class,hiragana,number,num_conf,region_conf,frames,x1,y1,x2,y2` |
| `plates.json` | 同じ内容の JSON |
| `progress.json` | 途中経過（ワーカーがログに「progress N%」として出し、画面の進み具合になる） |

`num_conf` / `region_conf` は数字と地名の確信度（0〜1）。画面では 0.8 未満を橙色にしています。

## 2. 手元で試す

Linux なら、サーバとワーカーも手元で動かせます（S3 と Batch の代わりにローカルのフォルダと手元のワーカー）。

```sh
# サーバとワーカー（README の「手元で動かす」と同じ）
cmake -S cpp -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j

# LPR_DIR に lpr_video と models/ があるフォルダを渡す（ワーカーはサーバの環境変数を受け継ぐ）
mkdir -p lpr && cp build-lpr/lpr_video lpr/ && cp -r batch/lpr/models lpr/
LPR_DIR=$PWD/lpr ADMIN_PASSWORD=pw PORT=8000 \
  WORKER_CMD="build/batch_worker --spec spec/jobs.json" build/lambda_server
```

別の端末で、お試し用の会社とユーザを作ります（アプリは会社に入ったユーザでないと使えません）:

```sh
python client/make_demo_user.py --base http://127.0.0.1:8000 --admin-password pw \
    --company デモ社 --user alice --password alice-pw
```

`http://127.0.0.1:8000/html/lpr/login.html` を開いて alice で入り、プロジェクトを作って mp4 を上げます。
Python のサーバ（`python python/lambda_server.py`）でも同じです。

## 3. AWS に置く

README の「AWS に置くとき」の土台ができている前提で、このデモのために足すのは次だけです。

### 3-1. 解析プログラムを S3 に置く

Batch のコンテナは素の `python:3.12-slim` のままにして、プログラムは S3（S3 Files の `/mnt/data`）の
`_app/` に置き、起動時に `/tmp` にコピーして使います（マウント先のファイルには実行権が無いため）。

```sh
B=s3://<バケット>
# Lambda の zip とワーカー（deploy/lambda/package.sh が out/app/ に batch_worker と jobs.json を作る）
sh deploy/lambda/package.sh <C++ の Linux x86_64 ビルド> <libmysqlclient.so> out
aws s3 cp out/app/batch_worker $B/_app/batch_worker
aws s3 cp spec/jobs.json       $B/_app/jobs.json
# 解析プログラムとモデル
x86_64-linux-gnu-strip -o lpr_video build-lpr-x64/lpr_video   # 任意（小さくなる）
aws s3 cp lpr_video          $B/_app/lpr/lpr_video
aws s3 cp --recursive batch/lpr/models $B/_app/lpr/models/
```

### 3-2. ジョブ定義

`deploy/batch/jobdef_cpu.json` の `<...>` を自分の値にして登録します。コマンドは
`_app/lpr` を `/tmp/lpr` にコピー → `LPR_DIR=/tmp/lpr` → ワーカーを起動、です。

```sh
aws batch register-job-definition --cli-input-json file://deploy/batch/jobdef_cpu.json
```

4 vCPU / 8 GB で、動画の長さのおよそ 0.6 倍の時間で解析します（15 分の範囲で約 9 分）。長い動画は
`--threads`（既定は vCPU の数）で時間を区切って並べるので、vCPU を増やせばそのぶん速くなります。
区切っても結果は 1 本で通したときと同じです。画面全体を見るコマはどの区間も `--start` から数えた同じ時刻にそろえ、
境目をまたぐ車は前の区間が追い終わるまで（最大 30 秒）追い、車は最初に見えた時刻の区間だけが出します
（15 分の動画で区間 1・2・3・4・6・8 個を比べて同じ 4 台。最初に見えた時刻が 0.1 秒ずれることはあります）。

### 3-3. Lambda

Lambda の環境変数の `BATCH_JOB_QUEUE` / `BATCH_JOB_DEFINITION` を、上のジョブ定義と Fargate のキューにします
（`plate` は `"batch": "gpu_lpr"` ですが、`BATCH_JOB_QUEUE_GPU_LPR` を設定しなければ既定のキューに出ます。
GPU にするときは次の 3-4）。zip（`out/lambda_cpp.zip` か
`out/lambda_py.zip`）を更新すれば、`/html/lpr/` の画面も一緒に入ります。

```sh
aws lambda update-function-code --function-name <関数> --zip-file fileb://out/lambda_cpp.zip
```

### 3-4. GPU で速くする（任意）

時間のほとんどは推論です（15 分の動画、4 スレッドで実測: デコード 33 秒、画素の変換 7 秒、**推論 984 秒**）。
`lpr_video` を ONNX Runtime 入りでビルドすると、推論を CUDA で回せます。モデル（onnx）は同じで、結果も同じでした。

| 15 分の動画 | 解析にかかった時間 |
|---|---|
| Fargate 4 vCPU（自前の推論） | 546 秒 |
| AWS g4dn.xlarge（T4、ONNX Runtime + CUDA） | **31 秒**（ほかに GPU マシンの起動に約 5 分。動いているマシンがあれば数十秒） |
| 手元の RTX 3090（同じ） | 22 秒 |

1. ビルド（Linux x86_64 か、そこへのクロス）。ONNX Runtime の CUDA 12 版のリリースを展開して渡します。
   推論を差し替える口は `fetch.sh` が lpr_analyzer_cpp に当てるパッチ（`batch/lpr/lpr_ort_hook.patch`）です

   ```sh
   curl -LO https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-linux-x64-gpu_cuda12-1.32.0.tgz
   tar -xzf onnxruntime-linux-x64-gpu_cuda12-1.32.0.tgz
   cmake -S batch/lpr -B build-lpr-gpu -DCMAKE_BUILD_TYPE=Release -DLPR_ORT_DIR=$PWD/onnxruntime-linux-x64-gpu_cuda12-1.32.0
   cmake --build build-lpr-gpu -j
   ```

2. `lpr_video` の隣の `ort/` に、ONNX Runtime の共有ライブラリと libgomp を置いて S3 の `_app/lpr_gpu/` へ
   （`lpr_video` は `$ORIGIN/ort` から読む。合わせて約 700 MB、ほとんどが CUDA 用の部品）

   ```sh
   O=lpr_gpu; mkdir -p $O/ort $O/models
   cp build-lpr-gpu/lpr_video $O/ && cp batch/lpr/models/* $O/models/
   R=onnxruntime-linux-x64-gpu_cuda12-1.32.0/lib
   cp -L $R/libonnxruntime.so.1 $R/libonnxruntime_providers_shared.so $R/libonnxruntime_providers_cuda.so $O/ort/
   cp -L $(gcc -print-file-name=libgomp.so.1) $O/ort/
   aws s3 sync $O s3://<バケット>/_app/lpr_gpu/
   ```

3. ジョブ定義 `deploy/batch/jobdef_gpu_lpr.json`（イメージは NVIDIA 公式の `nvidia/cuda:12.9.1-cudnn-runtime-ubuntu22.04`。
   CUDA と cuDNN はこのイメージのものを使う）。コンピューティング環境とキューは 3D マップのデモと同じ GPU のもの
   （`docs/demo_pano3d.md`）でかまいません
4. Lambda の環境変数に `BATCH_JOB_QUEUE_GPU_LPR=<GPU のキュー>` と `BATCH_JOB_DEFINITION_GPU_LPR=<上のジョブ定義>`

ログに `inference: onnxruntime 1.32.0, CUDA` と出れば GPU です。CUDA が使えないと
`inference: CUDA is not available (...); using CPU` と出て、ONNX Runtime の CPU で続けます（それでも自前の推論の数倍速い）。
`--engine builtin` で自前の推論に戻せます。短い動画を 1 本だけなら、GPU マシンの起動を待つぶん Fargate のほうが早く終わることもあります。

### 3-5. 使い始める

1. `https://<関数 URL>/html/admin_login.html` に管理者（`ADMIN_USER`）で入り、会社・メンバー設定で会社を作って、
   使う人のメールアドレス（Safie アカウント）をメンバーに足す
2. `https://<関数 URL>/html/lpr/login.html` を開き、「Safie アカウントでログイン」
3. プロジェクトを作って、動画（何本でも）をドロップ → 「アップロードして解析」

Safie でログインするには、OAuth のリダイレクト先 `https://<関数 URL>/api/auth/safie/callback` を
認可サーバに登録しておきます（関数 URL ごとに 1 つ。アプリが増えても同じ 1 つで済みます）。

## 仕組み（作り替えるときに見るところ）

| ファイル | 役目 |
|---|---|
| `spec/jobs.json` の `plate` | 手順（argv）とパラメータ（`start` / `end` / `interval`、正規表現で検査） |
| `batch/lpr/lpr_video.cpp` | mp4 → plates.csv / plates.json / progress.json |
| `batch/lpr/fetch.sh` と `*.patch` | lpr_analyzer_cpp を決まったコミットで取って、パッチを 2 つ当てる（`lpr_ort_hook.patch`: 推論を ONNX Runtime に差し替える口、`lpr_segment.patch`: 区間に分けて解くための `start_at` / `tracking`） |
| `batch/lpr/CMakeLists.txt` | lpr_analyzer_cpp の推論と mediakit（FFmpeg）を静的リンク |
| `html/lpr/login.html`, `html/lpr/index.html` | このアプリの画面。結果の表とまとめ CSV はここ |
| `html/app/lbb_app.js`, `html/app/app.css` | 3D マップのデモと共通の部分（ログイン、プロジェクト、複数アップロード、中止・削除） |

別の解析に作り替えるなら、`jobs.json` に種類を足し、`html/lpr/` をコピーして `type` と結果の表示（`detail`）を
変えるだけで、プロジェクト・アップロード・削除はそのまま使えます。

## うまくいかないとき

* **「会社に登録されていません」**: そのユーザが会社のメンバーになっていない（3-4 の 1）
* **ジョブが `environment variable LPR_DIR is not set` で失敗**: ジョブ定義（手元ならサーバ）の環境変数に `LPR_DIR` が無い
* **結果を開くと「S3 に出るのを待っています」**: S3 Files はマウント先に書いたものが約 1 分で S3 に出ます。画面は自動で待ちます
* **車が 0 台**: 解析範囲（開始・終了）、ナンバーが読める大きさで写っているか
* **地名の確信度が低い**: 学習データの少ない地名は外れやすいです（`region_conf` が橙色のもの）

## ライセンス

* このリポジトリ: MIT
* モデル: 自前学習の BSD-3-Clause（lpr_analyzer_cpp の `models_bsd/`）
* FFmpeg（mediakit が同梱）: LGPL 2.1。`lpr_video` は静的リンクしているので、配るときは FFmpeg のソースと
  再リンクの手段を用意してください

[lpr_analyzer_cpp]: https://github.com/yomei-o/lpr_analyzer_cpp

# lambda_batch_base

AWS Lambda の上に、**数 GB のファイルを S3 へ直接アップロードして AWS Batch で解析する**仕組みを
載せるためのベースです。HTTP サーバは **C++ 版と Python 版の 2 つがあり、API も動きも同じ**です。
どちらでも Lambda で動き、手元でもそのまま動きます。

しくみの解説（ずんだもんと四国めたんの会話、計算を試せる欄つき）: **[docs/zunda.html](https://yomei-o.github.io/lambda_batch_base/zunda.html)**

```
ブラウザ / gradio ──(1) upload_create ──▶ Lambda (C++ か Python) ──▶ S3 CreateMultipartUpload
       │                                     │
       └─(2) presigned URL へ直接 PUT ──────▶ S3   （Lambda を通らない。並列・再送あり）
       └─(3) upload_complete / job_submit ─▶ Lambda ──▶ AWS Batch SubmitJob
                                                          │
             S3 Files で /mnt/data にマウント ◀──────────┘ ワーカー (C++ か Python) が
             （Lambda からも同じ場所が見える）                入力を読み、結果を書く
```

* **ログイン**: ローカルアカウント（user/password）と OAuth2（Safie アカウント）。ブラウザでない
  アプリ（gradio など）向けにチケット方式もある。
* **アップロード**: S3 マルチパートと presigned URL。サーバは URL を出すだけなので、Lambda の
  6 MB / 15 分の制限を受けない。最大 5 TB。
* **解析**: `spec/jobs.json` にコマンド列を書くだけで種類を増やせる（例: probe、ffmpeg の切り出し、
  COLMAP、ナンバープレート認識）。シェルは通さず argv で実行し、パラメータは正規表現で検査する。
* **ストレージ**: Lambda と Batch の両方に **S3 Files**（S3 バケットの NFS マウント）で同じバケットを
  `/mnt/data` としてマウントする前提。ローカルでは普通のフォルダ。
* **デモのアプリ**: ナンバープレート認識（`/html/lpr/`、[作り方](docs/demo_lpr.md)）と
  360° 動画から 3D マップ（`/html/pano3d/`、GPU、[作り方](docs/demo_pano3d.md)）。
  それぞれ別のログイン画面を持ち、プロジェクトごとに動画をまとめて何本でも解析・削除できる。
* **AWS SDK は使わない**: SigV4 署名から自前（`cpp/main/aws_sigv4.h`、`python/aws_sigv4.py`）。
  botocore と署名が一致することをテストで確認している。
* **Lambda Web Adapter**: `cpp/adapter/lambda_web_adapter.cpp`（[lambda_web_adapter_cpp] を直したもの）。
  C++ でも Python（uvicorn）でも、普通の HTTP サーバをそのまま Lambda に載せる。

[lambda_web_adapter_cpp]: https://github.com/yomei-o/lambda_web_adapter_cpp
[gradio_cpp]: https://github.com/yomei-o/gradio_cpp
[lpr_analyzer_cpp]: https://github.com/yomei-o/lpr_analyzer_cpp
[pano3d_wasm]: https://github.com/yomei-o/pano3d_wasm

## フォルダ

| | |
|---|---|
| `cpp/main/` | C++ サーバ（cpp-httplib + sqlpp11）。ヘッダだけで、`lambda_server.cpp` を 1 本コンパイルすれば動く |
| `cpp/adapter/` | lambda-adapter（Lambda Runtime API ⇄ ローカル HTTP） |
| `cpp/models/` | sqlpp11 のテーブル定義（`*.ddl` → `make_header.sh` で `model_*.h`） |
| `cpp/{sqlite,sqlpp11,date,mysql_8_4,openssl,include}` | 同梱した依存（SQLite、sqlpp11、MySQL クライアントのヘッダ、mbedtls を OpenSSL 互換にした TLS） |
| `python/` | Python サーバ（FastAPI + SQLAlchemy） |
| `batch/cpp/`, `batch/python/` | 解析ワーカー（同じ status.json を書く） |
| `spec/jobs.json` | 解析の種類（サーバとワーカーが共有） |
| `client/lbb_client.py`, `client/lbb_client.hpp` | API クライアント（Python は依存なし、C++ はヘッダオンリー） |
| `client/gradio_app.py`, `client/gradio_app.cpp` | Gradio の画面（Python は gradio、C++ は [gradio_cpp]）。同じ画面・同じ API 名 |
| `batch/lpr/` | サンプルの解析: mp4 → ナンバープレートの CSV（[lpr_analyzer_cpp] を使う） |
| `batch/pano3d/` | サンプルの解析（GPU）: 360° の mp4 → 3D マップ（[pano3d_wasm] と COLMAP を使う） |
| `html/` | 両サーバが `/html/` で出す画面（`index.html` はすべての解析を扱う管理用の画面） |
| `html/lpr/`, `html/pano3d/` | デモのアプリ（それぞれ `login.html` と `index.html`。共通部分は `html/app/`） |
| `docs/` | デモの作り方（`demo_lpr.md`、`demo_pano3d.md`） |
| `deploy/batch/` | AWS Batch のひな形（ジョブ定義 CPU / GPU、GPU のコンピューティング環境と起動テンプレート） |
| `tests/` | テスト（下記） |

## 手元で動かす

### C++

Windows（VS 2022）:

```sh
cmake -S cpp -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Linux（Lambda の provided.al2023 向けも同じ）:

```sh
cmake -S cpp -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
```

起動（ポート 8000。OAuth のリダイレクト先を `http://127.0.0.1:8000/api/auth/safie/callback` で登録してある場合）:

```sh
ADMIN_PASSWORD=pw PORT=8000 WORKER_CMD="build/Release/batch_worker --spec spec/jobs.json" build/Release/lambda_server
```

### Python

```sh
pip install -r python/requirements.txt
ADMIN_PASSWORD=pw PORT=8000 WORKER_CMD="python batch/python/batch_worker.py --spec spec/jobs.json" python python/lambda_server.py
```

`http://127.0.0.1:8000/` を開き、`root` / `pw` でログインします。S3 も Batch も設定しなければ、
アップロードは `DATA_ROOT`（既定 `./data`）へ、ジョブは手元のワーカー（`WORKER_CMD`）で動きます。
`WORKER_CMD` は空白で区切るだけなので、空白を含むパスは使えません。

### Gradio の画面

サーバ（手元でも Lambda でも）の API を呼ぶだけの画面です。ログイン（ローカルアカウント / Safie）→
ファイルを送る → 解析を選んで実行 → 結果（CSV は表で）を見る・落とす。ファイルは Gradio を動かしている PC から
S3 へ presigned URL で直接送ります。

```sh
pip install gradio
LBB_BASE=http://127.0.0.1:8000 python client/gradio_app.py               # http://127.0.0.1:7860

cmake -S cpp -B build -DGRADIO_CPP_DIR=<gradio_cpp を置いた場所> && cmake --build build --config Release
LBB_BASE=https://xxxx.lambda-url.ap-northeast-1.on.aws build/Release/gradio_app   # https にも話せる
```

`GRADIO_PORT`（既定 7860）、`GRADIO_HOST`（既定 127.0.0.1）。API 名（`/login`, `/run`, `/jobs`, `/results`）は
両方で同じなので、gradio_client からも同じように呼べます。

### デモのアプリ（ブラウザ）

作り方（ビルド、手元で試す、AWS の GPU の設定まで）はデモごとのページにあります:
**[docs/demo_lpr.md](docs/demo_lpr.md)**（ナンバープレート認識）、**[docs/demo_pano3d.md](docs/demo_pano3d.md)**（360° 動画から 3D マップ）。
AWS Batch の設定のひな形は `deploy/batch/`、お試し用の会社とユーザは `client/make_demo_user.py` で作れます。

`/html/lpr/login.html`（ナンバープレート認識）と `/html/pano3d/login.html`（360° 動画から 3D マップ）。
ログインはどちらもローカルアカウントか Safie アカウントで、ログイン画面とメイン画面がアプリごとに分かれています。

* **プロジェクト**: 会社の中に、アプリごとのプロジェクト（例: 「本社 12 月」）を作り、動画はプロジェクトに入れる。
  一覧に動画の本数・処理中・完了・失敗の数が出る。名前の変更、削除（中の動画と結果も全部消える）ができる
* **何本でも**: 動画を何本でもまとめて選ぶ（ドロップでも）と、1 本ずつ S3 へ送り、送れたものから解析を出す。
  Batch では 1 本ずつ別のジョブなので並行して解析される
* **中止・削除**: 走っている解析は「中止」で止まる。「削除」は止めたうえで結果と行を消し、元の動画も
  ほかのジョブが使っていなければ消す
* ナンバープレート認識は結果を表で見せ、プロジェクトの全部の結果を動画の名前の列を足した 1 つの CSV にできる。
  3D マップは段階（コマ切り出し → … → 地図に変換）を見せ、できたら「3D で見る」でブラウザのビューア
  （`viewer.html`、WebAssembly。GPU 不要）が開く

### サンプルの解析: 360° 動画から 3D マップ（`pano3d`、GPU）

360° カメラ（正距円筒図法、H.264）か VR180 で歩きながら撮った mp4 から、[pano3d_wasm] の 3D マップを作ります。
手順は `batch/pano3d/pano3d.sh`: コマの切り出し（`pano_frames`、同梱の FFmpeg）→ 8 方向の透視画像に展開
（`pano2rig`）→ COLMAP（CUDA）で特徴点・対応づけ・位置合わせ（global_mapper）・深度推定・点群 →
`ply2scene` で `scene.p3d`。結果の `out/scene.p3d*` と `out/pano/` をビューアが `job_file_url` 経由で読みます。
できた地図には、別に撮った写真（jpg / png）の撮影位置をあとから何回でも足せます（種類 `pano3d_photos`、
`batch/pano3d/pano3d_photos.sh`。[説明](docs/demo_pano3d.md#写真の撮影位置)）。

```sh
sh batch/pano3d/fetch.sh                  # pano3d_wasm（決まったコミット）と、FFmpeg を含む lpr_analyzer_cpp
cmake -S batch/pano3d -B build-p3d -DCMAKE_BUILD_TYPE=Release && cmake --build build-p3d -j   # Linux。全部静的リンク
python batch/pano3d/make_viewer.py batch/pano3d/pano3d_wasm   # html/pano3d/viewer.html を作り直す
```

AWS の `g5.xlarge`（A10G、4 vCPU）で AIST のエントランスホール（54 秒、1920×960）: 全体 36 分
（切り出し・展開・特徴点 1 分強、対応づけ 3 分、位置合わせ 3 分で 162 か所すべて、深度推定 28 分、点群 → 地図 111 万点）。
GPU のマシンの起動に別に数分かかります。

`jobs.json` で `"batch": "gpu"` にしてあるので、AWS では `BATCH_JOB_QUEUE_GPU` / `BATCH_JOB_DEFINITION_GPU`
のキューに出ます（下の「AWS に置くとき」）。

### サンプルの解析: ナンバープレート認識（`plate`）

mp4 を渡すと、通過した車の時刻とナンバーを `plates.csv`（Excel でそのまま開ける UTF-8 BOM 付き）と
`plates.json` に出します。中身は [lpr_analyzer_cpp] のブラウザ版と同じ解析（検出・4 隅補正・認識・追跡）で、
MP4 の読み込みと H.264 のデコードも同梱の FFmpeg（必要な分だけ）なので、ffmpeg コマンドは要りません。
長い動画は時間で区切ってスレッドで並べて解きます。あくまで「Batch で何か重いものを動かす」例です。

```sh
sh batch/lpr/fetch.sh                      # lpr_analyzer_cpp（決まったコミット）と BSD のモデルを取ってくる
cmake -S batch/lpr -B build-lpr -DCMAKE_BUILD_TYPE=Release && cmake --build build-lpr -j   # Linux。全部静的リンク
# x86_64 へのクロス: -DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake
build-lpr/lpr_video --models batch/lpr/models --out out --end 300 movie.mp4
```

ワーカーには `LPR_DIR`（`lpr_video` と `models/` を置いたフォルダ）を環境変数で渡します。
モデルは自前学習の BSD-3-Clause のもの（`plate_det_scratch_*`、`plate_ocr_syn1`）。AGPL の検出器は使いません。
FFmpeg は LGPL 2.1 で、静的リンクしているので、配るときは FFmpeg のソースと再リンクの手段を用意してください。

## 環境変数

| 変数 | 意味 |
|---|---|
| `PORT` | 待ち受けポート（既定 8080） |
| `ADMIN_USER` / `ADMIN_PASSWORD` | 最初の super ユーザ（既定 root、パスワード未設定なら乱数をログに出す） |
| `ADMIN_ALLOWED_CIDRS` | ローカルアカウントでログインしてよい送信元（権限にかかわらず。既定 `127.0.0.1/32`）。Safie アカウントのログインには掛けない |
| `APP_SECRET` | 署名付き URL（ローカル保存時）の鍵。Lambda では必ず設定する |
| `SQLITE_PATH` | SQLite のファイル（既定 `test_db.db`） |
| `RDS_PROXY_HOST` `USER_NAME` `PASSWORD` `DB_NAME` `DB_PORT` `DB_TLS` | MySQL（C++ は `-DUSE_MYSQL=ON` でビルド、Python は `RDS_PROXY_HOST` があれば MySQL） |
| `S3_BUCKET` | 設定すると保存先が S3（`STORAGE=s3`） |
| `DATA_ROOT` | ジョブのフォルダ。Lambda / Batch では S3 Files のマウント先（`/mnt/data`） |
| `PART_SIZE_MB` / `UPLOAD_URL_EXPIRES` | パートの大きさ（既定 16）、URL の有効秒数（既定 21600） |
| `BATCH_JOB_QUEUE` / `BATCH_JOB_DEFINITION` | 設定するとジョブを AWS Batch に出す（`JOB_RUNNER=batch`） |
| `WORKER_CMD` | ローカル実行時のワーカー |
| `JOBS_SPEC` | `spec/jobs.json` の場所 |
| `PUBLIC_BASE_URL` | 自分の URL（無ければ Host / X-Forwarded-* から） |

### OAuth（Safie アカウント）

| 変数 | 意味 |
|---|---|
| `SAFIE_CLIENT_ID` / `SAFIE_CLIENT_SECRET` | 登録したクライアント。**ソースに書かず環境変数で** |
| `REDIRECT_URI` | 登録したリダイレクト先（無ければ `<自分の URL>/api/auth/safie/callback`） |
| `SAFIE_AUTHORIZE_URL` / `SAFIE_TOKEN_URL` / `SAFIE_USER_INFO_URL` | 認可サーバ（テストでは偽物に向ける） |
| `OAUTH_SCOPE` / `OAUTH_DEFAULT_COMPANY` | スコープ（既定 `safie-api`）、初回ログインで作るユーザの company |

ログイン画面に入るとき:

* ブラウザ: `/api/auth/safie-auth?return=/html/xxx.html` → 戻ると `sessionStorage.access_token`。
  どのページにも `html/oauth_login.js` で「Safieアカウントでログイン」ボタンを付けられる
  （`api_user.html`、`api_object.html`、`index.html` に付けてある）
* ブラウザ以外: 乱数のチケットを作って `/api/auth/safie-auth?ticket=<チケット>` をブラウザで開いてもらい、
  `POST /api/auth/v0/ticket {"ticket": ...}` を待つ（`Client.oauth_start()` / `oauth_wait()`）

## API（`POST /api/batch/v0/*`、`Authorization: Bearer <access_token>`）

| | 入力 | 出力 |
|---|---|---|
| `config` | | storage, runner, part_size, types |
| `upload_create` | filename, size | upload_id, part_size, part_count |
| `upload_urls` | upload_id, parts（番号の配列、1 回 1000 まで） | urls {番号: URL} |
| `upload_complete` | upload_id, parts [{part, etag}] | upload |
| `upload_abort` / `upload_delete` | upload_id | |
| `upload_list` | skip, limit | uploads |
| `job_list` | skip, limit, [project_id] | jobs（入力の filename 付き） |
| `job_submit` | upload_id, type, params, [project_id] | job_id |
| `job_status` | job_id | job, worker（status.json）, log（末尾 16 KB） |
| `job_cancel` | job_id | |
| `job_delete` | job_id | 走っていれば止め、結果と行を消す。入力はほかのジョブが使っていなければ消す |
| `project_create` | kind（`[a-z0-9_]{1,32}`、アプリの名前）, name（1〜100 文字） | project_id |
| `project_list` | kind, [type]（数えるジョブの種類） | projects [{project_id, name, user, jobs, running, succeeded, failed, ...}] |
| `project_rename` | project_id, name | |
| `project_delete` | project_id | deleted_jobs（中のジョブも job_delete と同じに消す） |
| `job_files` | job_id | files [{path, size}] |
| `job_file_url` | job_id, path | url（presigned GET） |

失敗すると `{"status": "fail", "message": ...}`。メッセージも C++ と Python で同じです。

### 会社ごとのフォルダ

ファイルとジョブは **会社** ごとです。会社は `admin_company.html`（会社・メンバー設定、super でログイン）で作り、
メンバー（メールアドレス）を足すと、そのユーザの `user.company` が会社の guid になります
（まだいないユーザは、パスワードなし＝OAuth でだけ入れるユーザとして作られる）。

* 同じ会社のメンバーは、誰がアップロードしたファイルもジョブも見られて、解析・ダウンロード・削除ができる
* どの会社にも入っていないユーザ（会社に登録される前に OAuth で初めて入った人、super の root など）は
  `not a member of any company` で断る。`config` だけは通り、`company: null` を返す
* S3 のキーは `uploads/<会社の guid>/<upload_id>/<ファイル名>`

ジョブのフォルダ: `DATA_ROOT/jobs/<job_id>/{job.json, status.json, log.txt, out/, cancel}`。
アップロードしたファイル: `DATA_ROOT/uploads/<会社の guid>/<upload_id>/<ファイル名>`（S3 のキーと同じ）。

## テスト

ブラウザを使うテストには Playwright が要ります（ほかに `test_gradio.py` は `gradio_client`、`sigv4_vs_botocore.py` は `botocore`）:

```sh
pip install -r python/requirements.txt playwright && python -m playwright install chromium
python tests/test_e2e_local.py     # C++/Python サーバ × C++/Python ワーカーの 4 通りで、アップロード〜解析〜ダウンロード
python tests/test_projects.py      # プロジェクトとジョブの削除（走っているジョブの削除も）を両サーバで
python tests/test_apps_ui.py       # デモのアプリ（lpr / pano3d）をブラウザで: プロジェクト・2 本まとめて・CSV・削除
python tests/test_oauth_mock.py    # 偽の認可サーバで OAuth（ブラウザ・チケット・state の再利用拒否）を両サーバで
python tests/test_adapter.py       # 偽の Lambda Runtime API で lambda-adapter（v1/v2、Cookie、バイナリ、偽装ヘッダ）
python tests/test_html_oauth.py    # 画面の「Safieアカウントでログイン」をブラウザ（Playwright）で押す
python tests/test_html_company.py  # 会社・メンバー設定（admin_login → admin_company）をブラウザで
python tests/test_gradio.py        # Gradio の画面（gradio_client で）。--ui build/Release/gradio_app で C++ 版
python tests/test_sigv4.py         # SigV4: C++ と Python が一致
python tests/sigv4_vs_botocore.py  # SigV4: Python と botocore が一致
```

## AWS に置くとき

**一から置くときは [docs/aws_setup.md](docs/aws_setup.md)**（VPC・IAM・S3・S3 Files・DB・Lambda・Batch を順にコマンドで）。
ここはその要点です。

必要なもの（環境変数の例は `deploy/example.env`。値はリポジトリに入れない）:

* MySQL 互換の DB（RDS for MySQL など。テーブルはサーバが最初に作る）。Lambda 用の C++ は `-DUSE_MYSQL=ON` でビルドし、
  `libmysqlclient.so` を zip に入れる（`deploy/lambda/package.sh`、入手方法は docs/aws_setup.md）

* VPC のプライベートサブネットに Lambda と Batch、NAT（OAuth の認可サーバへ出るため）、S3 ゲートウェイエンドポイント
* S3 バケット: バージョニング有効（S3 Files の条件）、CORS で `PUT` を許可し `ExposeHeaders: ETag`、
  未完了のマルチパートを数日で消すライフサイクル
* S3 Files のファイルシステム・マウントターゲット・アクセスポイント。Lambda には
  `FileSystemConfigs` で `/mnt/data`、Batch のジョブ定義には同じアクセスポイントのボリューム
* Lambda のロール: S3（オブジェクトとマルチパート）、`batch:SubmitJob/DescribeJobs/TerminateJob`、
  S3 Files のクライアント権限

つまずいたところ:

* **S3 Files のルートは root:root 0755** に見えるので、アクセスポイントのユーザ（例: uid 1000）は `jobs/` を作れない。
  S3 にディレクトリの印のオブジェクト `jobs/` を、メタデータ `file-owner: 1000`、`file-group: 1000`、
  `file-permissions: 0040775` 付きで置いておく
* プライベートサブネットのルートテーブルに NAT への既定ルートが無いと、Lambda から Batch の API が
  タイムアウトする
* ログインはユーザごとに 1 セッション。同じユーザで別にログインすると、前のトークンは使えなくなる

Batch（Fargate）の例: コンピューティング環境は FARGATE（プライベートサブネット）、ジョブ定義の
`containerProperties.volumes[].s3filesVolumeConfiguration` に S3 Files のアクセスポイントを書いて `/mnt/data` にマウント。
イメージは `python:3.12-slim` のままにして、ワーカー（と `lpr_video` などの解析）は `s3://<bucket>/_app/` に置き、
マウント先の `/mnt/data/_app/` から `/tmp` にコピーして動かすと（マウント先のファイルには実行権が無い）、
イメージを作らずに済みます。コマンドは
`["sh", "-c", "cp /mnt/data/_app/batch_worker /tmp/w && chmod +x /tmp/w && exec /tmp/w --data-root /mnt/data --spec /mnt/data/_app/jobs.json --job \"$0\"", "Ref::job_id"]`
の形。`plate` を使うときは `_app/lpr/`（`lpr_video` と `models/`）も `/tmp/lpr` にコピーして `LPR_DIR=/tmp/lpr` にする。

GPU（`pano3d`）: コンピューティング環境は EC2（`g5.xlarge` など、`ec2Configuration` の `imageType` は
`ECS_AL2023_NVIDIA`。AL2 はもう作れない）、インスタンスロールは `ecsInstanceRole`、ディスクは起動テンプレートで
100 GB ほど。ジョブ定義はイメージ `colmap/colmap:<タグを固定>`、`resourceRequirements` に `GPU: 1`、
`platformCapabilities: ["EC2"]`、S3 Files のボリュームは Fargate と同じ書き方で使える。コマンドで
`_app/pano3d/`（`pano_frames`、`pano2rig`、`ply2scene`、`photo2markers`、`pano3d.sh`、`pano3d_photos.sh`）を `/tmp/pano3d` にコピーして
`PANO3D_DIR=/tmp/pano3d`。Lambda には `BATCH_JOB_QUEUE_GPU` と `BATCH_JOB_DEFINITION_GPU` を足す。
S3 に直接 `jobs/<id>/job.json` を置いて試すときは、`jobs/<id>/` にも上と同じ所有者のメタデータが要る
（無いとワーカーが `out/` を作れない。サーバ経由ならマウント先に書くので要らない）。

S3 Files は、S3 に直接置いたものがマウント先に見えるまで少しかかり、マウント先に書いたものは書き終えて
約 1 分で S3 に出ます。ワーカーは入力が正しい大きさで見えるまで待ち（`INPUT_WAIT_SEC`）、
`job_file_url` は S3 にまだ出ていなければ「wait about a minute」を返します。

## ライセンス

MIT（`LICENSE`）。同梱した依存はそれぞれのライセンスに従います: SQLite（public domain）、
sqlpp11（BSD-2-Clause）、date（MIT）、cpp-httplib（MIT）、nlohmann/json（MIT）、PicoSHA2（MIT）、
mbedtls（Apache-2.0）、MySQL クライアントのヘッダ（GPLv2 + Universal FOSS Exception）、
PostgreSQL のヘッダ（PostgreSQL License）。

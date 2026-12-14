# lambda_batch_base

AWS Lambda の上に、**数 GB のファイルを S3 へ直接アップロードして AWS Batch で解析する**仕組みを
載せるためのベースです。HTTP サーバは **C++ 版と Python 版の 2 つがあり、API も動きも同じ**です。
どちらでも Lambda で動き、手元でもそのまま動きます。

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
* **AWS SDK は使わない**: SigV4 署名から自前（`cpp/main/aws_sigv4.h`、`python/aws_sigv4.py`）。
  botocore と署名が一致することをテストで確認している。
* **Lambda Web Adapter**: `cpp/adapter/lambda_web_adapter.cpp`（[lambda_web_adapter_cpp] を直したもの）。
  C++ でも Python（uvicorn）でも、普通の HTTP サーバをそのまま Lambda に載せる。

[lambda_web_adapter_cpp]: https://github.com/yomei-o/lambda_web_adapter_cpp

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
| `client/lbb_client.py` | Python の API クライアント（依存なし） |
| `html/` | 両サーバが `/html/` で出す画面（`index.html` がアップロードとジョブの画面） |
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

## 環境変数

| 変数 | 意味 |
|---|---|
| `PORT` | 待ち受けポート（既定 8080） |
| `ADMIN_USER` / `ADMIN_PASSWORD` | 最初の super ユーザ（既定 root、パスワード未設定なら乱数をログに出す） |
| `ADMIN_ALLOWED_CIDRS` | super / admin がログインしてよい送信元（既定 `127.0.0.1/32`） |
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
| `upload_list` / `job_list` | skip, limit | uploads / jobs |
| `job_submit` | upload_id, type, params | job_id |
| `job_status` | job_id | job, worker（status.json）, log（末尾 16 KB） |
| `job_cancel` | job_id | |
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
アップロードしたファイル: `DATA_ROOT/uploads/<ユーザの hash>/<upload_id>/<ファイル名>`（S3 のキーと同じ）。

## テスト

```sh
python tests/test_e2e_local.py     # C++/Python サーバ × C++/Python ワーカーの 4 通りで、アップロード〜解析〜ダウンロード
python tests/test_oauth_mock.py    # 偽の認可サーバで OAuth（ブラウザ・チケット・state の再利用拒否）を両サーバで
python tests/test_adapter.py       # 偽の Lambda Runtime API で lambda-adapter（v1/v2、Cookie、バイナリ、偽装ヘッダ）
python tests/test_html_oauth.py    # 画面の「Safieアカウントでログイン」をブラウザ（Playwright）で押す
python tests/test_html_company.py  # 会社・メンバー設定（admin_login → admin_company）をブラウザで
python tests/test_sigv4.py         # SigV4: C++ と Python が一致
python tests/sigv4_vs_botocore.py  # SigV4: Python と botocore が一致
```

## AWS に置くとき

必要なもの（環境変数の例は `deploy/example.env`。値はリポジトリに入れない）:

* VPC のプライベートサブネットに Lambda と Batch、NAT（OAuth の認可サーバへ出るため）、S3 ゲートウェイエンドポイント
* S3 バケット: バージョニング有効（S3 Files の条件）、CORS で `PUT` を許可し `ExposeHeaders: ETag`、
  未完了のマルチパートを数日で消すライフサイクル
* S3 Files のファイルシステム・マウントターゲット・アクセスポイント。Lambda には
  `FileSystemConfigs` で `/mnt/data`、Batch のジョブ定義には同じアクセスポイントのボリューム
* Lambda のロール: S3（オブジェクトとマルチパート）、`batch:SubmitJob/DescribeJobs/TerminateJob`、
  S3 Files のクライアント権限

S3 Files は、S3 に直接置いたものがマウント先に見えるまで少しかかり、マウント先に書いたものは書き終えて
約 1 分で S3 に出ます。ワーカーは入力が正しい大きさで見えるまで待ち（`INPUT_WAIT_SEC`）、
`job_file_url` は S3 にまだ出ていなければ「wait about a minute」を返します。

## ライセンス

MIT（`LICENSE`）。同梱した依存はそれぞれのライセンスに従います: SQLite（public domain）、
sqlpp11（BSD-2-Clause）、date（MIT）、cpp-httplib（MIT）、nlohmann/json（MIT）、PicoSHA2（MIT）、
mbedtls（Apache-2.0）、MySQL クライアントのヘッダ（GPLv2 + Universal FOSS Exception）、
PostgreSQL のヘッダ（PostgreSQL License）。

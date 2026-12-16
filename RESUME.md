# RESUME（続きをやるときのメモ）

## 方針（変えないこと）

* C++ 版と Python 版は **同じ API・同じ fail message・同じ DATA_ROOT の置き方**。片方だけ直さない。
  `tests/test_e2e_local.py` が 4 通り（サーバ × ワーカー）で通ること。
* 公開リポジトリ。**秘密（DB パスワード、OAuth のシークレット、社内の IP、AWS のアカウント ID）は
  ソースに書かない**。環境変数か `deploy/*.local.*`（gitignore 済み）に。
* 「safie」という語は OAuth の部分だけに。
* AWS SDK は使わない（SigV4 は自前、C++ はヘッダだけ・フラットなフォルダで 1 本コンパイル）。
* アップロードは presigned URL で S3 へ直接（Lambda を通さない）。
* exe は VS 2022（mingw だとウイルス誤検知で消える）。

## できていること（2026-12-15）

* ログイン（ローカル + Safie OAuth）、会社ごとの共有、presigned URL での GB 級アップロード、ジョブ（ローカル / AWS Batch
  の CPU と GPU）、プロジェクト、中止・削除。C++ / Python のサーバとワーカーは同じ API
* Gradio の画面（`client/gradio_app.py`、C++ 版 `client/gradio_app.cpp`）
* AWS（Lambda 2 つ、S3 + S3 Files、RDS、Batch の Fargate と GPU）で動いている。作り方は `docs/aws_setup.md`
* デモ 2 つ: 車番認識（`html/lpr/`、`docs/demo_lpr.md`）、360° 動画から 3D マップ＋写真の撮影位置
  （`html/pano3d/`、`docs/demo_pano3d.md`）。どちらも AWS で確認済み

* **ローカルアカウントのログインは権限にかかわらず社内ネットワークだけ**（2026-12-16、バグ修正）。前は super / admin
  だけ IP を見て、一般ユーザは社外からもパスワードで入れた。SafieDev/VoiceIncome-Collab と同じく `/api/user/v0/login` は
  ユーザを調べる前に IP を見る（範囲は `ADMIN_ALLOWED_CIDRS`、名前はそのまま）。Safie（OAuth）のログインには掛けない。
  断ったら `message: "login is not allowed from this network"`（無いユーザでも同じ答え）、画面はその旨を出す。
  テストは `tests/test_login_ip.py`、`test_oauth_mock` は外として立てて OAuth は通ることも見る
* C++ のビルドは `sh tools/build_lowpri.sh [ターゲット]`（優先度を下げて VS 2022 で）

## 次にやること

* 車番認識の推論を AWS では GPU に（ONNX Runtime + CUDA）。時間の 96% が推論（15 分の動画、4 スレッドで実測）
* docs/aws_setup.md の「未確認」を減らす

## 気をつけること

* Windows の Python は既定の文字コードが cp932。JSON は必ず `encoding="utf-8"` で開く
* MSYS の bash から AWS CLI に `/mnt/...` を渡すときは `MSYS_NO_PATHCONV=1`
* S3 Files: S3 に置いたものがマウント先に見えるまで少し、マウント先に書いたものが S3 に出るまで約 1 分

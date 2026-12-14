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

## できていること（2026-12-14）

* 元の server_sample から rapidsos とカメラ代理を外し、ログインはローカル + OAuth（DB に state、
  チケット方式あり）。api_user / api_object / index に「Safieアカウントでログイン」
* lambda-adapter を書き直し（Cookie、複数 Set-Cookie、x-amzn-request-context の付け直しと偽装除去、
  readiness、全メソッド、HTTP 以外は /events、テキスト応答は base64 にしない、変なイベントで落ちない）
* upload / job API（S3 マルチパート or ローカル）、AWS Batch 投入、ワーカー C++/Python
* テスト: e2e 4 通り、OAuth（偽の認可サーバ）両サーバ、adapter 10 項目、SigV4 一致 — すべて PASS
* **本物の Safie アカウントで api_user.html / api_object.html にログインできた**（ローカルアカウントも、C++ サーバ port 8000、ユーザー確認 2026-12-14）

## 次にやること

1. gradio UI（`ui/gradio_app.py`）と gradio_cpp UI（`ui/gradio_app.cpp`）。`client/lbb_client.py` を使う
2. Lambda へ載せる
   * C++: WSL（Ubuntu）か Docker で AL2023 向けにビルド、`bootstrap` が lambda_server と lambda-adapter を起動
   * Python: python3.12 ランタイム + `AWS_LAMBDA_EXEC_WRAPPER` の bootstrap で uvicorn と lambda-adapter
3. AWS Batch: ECR イメージ（ワーカー + ffmpeg + colmap）、コンピュート環境（プライベートサブネット）、
   キュー、S3 Files をマウントするジョブ定義。端から端まで試す
4. Lambda 上での実際の OAuth ログイン（ローカルは確認済み）

## 気をつけること

* Windows の Python は既定の文字コードが cp932。JSON は必ず `encoding="utf-8"` で開く
* MSYS の bash から AWS CLI に `/mnt/...` を渡すときは `MSYS_NO_PATHCONV=1`
* S3 Files: S3 に置いたものがマウント先に見えるまで少し、マウント先に書いたものが S3 に出るまで約 1 分

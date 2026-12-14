"""lambda_batch_base の Gradio 画面（Python）。C++ 版は client/gradio_app.cpp（gradio_cpp）。

サーバ（ローカルでも Lambda でも）の API を lbb_client で呼ぶだけの画面:
ログイン（ローカルアカウント / Safie）→ ファイルを送る → 解析を選んで実行 → 結果（CSV は表で）を見る・落とす。

    pip install gradio
    LBB_BASE=http://127.0.0.1:8000 python client/gradio_app.py      # http://127.0.0.1:7860

ファイルは Gradio のサーバ（この画面を動かしている PC）から S3 へ presigned URL で直接送る。
"""
import csv
import io
import json
import os
import sys
import tempfile
import time

import gradio as gr

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lbb_client import ApiError, Client  # noqa: E402

BASE = os.environ.get("LBB_BASE", "http://127.0.0.1:8000")
DONE = ("SUCCEEDED", "FAILED", "CANCELLED")


def client(base, token):
    if not token:
        raise gr.Error("先にログインしてください")
    return Client(base, token)


def who(base, token):
    """ログインできたら (表示する文, 解析の種類の Dropdown)"""
    cfg = Client(base, token).config()
    co = cfg.get("company")
    msg = "ログイン中: **%s**（会社: %s）" % (cfg.get("user"), co["name"] if co else "なし。アップロードはできません")
    types = cfg.get("types") or {}
    choices = [(t.get("title", k), k) for k, t in types.items()]
    # 既定は probe（どの環境でも動く）。サーバによって types の順は違う（C++ 版は名前順）
    first = "probe" if "probe" in types else (choices[0][1] if choices else None)
    return msg, gr.update(choices=choices, value=first), types


def default_params(types, typ):
    t = (types or {}).get(typ) or {}
    return json.dumps({k: v.get("default", "") for k, v in (t.get("params") or {}).items()}, ensure_ascii=False)


def login_local(base, user, password):
    try:
        token = Client(base).login(user, password)
        msg, dd, types = who(base, token)
    except ApiError as e:
        raise gr.Error(str(e))
    return token, msg, dd, types


def safie_start(base):
    ticket, url = Client(base).oauth_start()
    return ticket, "[ここを開いて Safie でログイン](%s)。終わったら「ログインを確認」を押してください。" % url


def safie_check(base, ticket):
    if not ticket:
        raise gr.Error("先に「Safie でログイン」を押してください")
    c = Client(base)
    if not c.oauth_poll(ticket):
        raise gr.Error("まだログインが終わっていません")
    msg, dd, types = who(base, c.token)
    return c.token, msg, dd, types


def read_csv(path):
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.reader(f))
    if not rows:
        return None
    return {"headers": rows[0], "data": rows[1:]}


def fetch_results(c, job_id):
    """結果のファイルを全部ローカルに落とす。(ファイル名の一覧, 主な結果のパス（CSV があればそれ）, CSV の表)"""
    d = tempfile.mkdtemp(prefix="lbb_")
    names, paths, table, main = [], [], None, None
    for f in c.files(job_id):
        p = f["path"]
        if p in ("job.json", "status.json", "log.txt") or f["size"] > 200 << 20:
            continue
        dst = os.path.join(d, p.replace("/", "_"))
        c.download(job_id, p, dst)
        names.append(p)
        paths.append(dst)
        if table is None and p.lower().endswith(".csv"):
            table = read_csv(dst)
            main = dst
    return names, main or (paths[0] if paths else None), table


def run(base, token, file, typ, params, progress=gr.Progress()):
    c = client(base, token)
    if not file:
        raise gr.Error("ファイルを選んでください")
    if not typ:
        raise gr.Error("解析の種類を選んでください")
    try:
        pr = json.loads(params or "{}")
    except ValueError:
        raise gr.Error("パラメータは JSON で書いてください")
    path = file if isinstance(file, str) else file.name
    name = os.path.basename(path)
    t0 = time.time()
    try:
        up = c.upload(path, filename=name,
                      progress=lambda n, total: progress(0.3 * n / max(1, total), desc="アップロード %d / %d MB" % (n >> 20, total >> 20)))
        job_id = c.submit(up["upload_id"], typ, pr)
        log = "アップロード %.1f 秒。ジョブ %s" % (time.time() - t0, job_id)
        yield log, None, None
        st = None
        while True:
            st = c.status(job_id)
            s = st["job"]["status"]
            w = st.get("worker") or {}
            frac = (w.get("step") or 0) / max(1, w.get("steps") or 1)
            progress(0.3 + 0.6 * frac, desc="解析 %s %s" % (s, w.get("step_name", "")))
            if s in DONE:
                break
            time.sleep(3)
        log += "\n状態: %s %s\n\n%s" % (s, st["job"].get("message", ""), (st.get("log") or "")[-3000:])
        yield log, None, None
        if s != "SUCCEEDED":
            return
        progress(0.95, desc="結果を取り出し中（S3 に出るまで最大 1 分ほど）")
        names, main, table = fetch_results(c, job_id)
        yield log + "\n結果: " + ", ".join(names), main, table
    except ApiError as e:
        raise gr.Error(str(e))


def list_jobs(base, token):
    c = client(base, token)
    try:
        jobs = c.jobs()
    except ApiError as e:
        raise gr.Error(str(e))
    rows = [[j["job_id"], j["type"], j["status"], j["user"], j.get("created_at", ""), j.get("message", "")] for j in jobs]
    return {"headers": ["job_id", "種類", "状態", "実行した人", "作成", "メッセージ"], "data": rows}


def job_results(base, token, job_id):
    c = client(base, token)
    if not job_id:
        raise gr.Error("ジョブを選んでください")
    try:
        st = c.status(job_id)
        if st["job"]["status"] != "SUCCEEDED":
            return "状態: %s\n\n%s" % (st["job"]["status"], (st.get("log") or "")[-3000:]), None, None
        names, main, table = fetch_results(c, job_id)
        return "状態: SUCCEEDED\n結果: %s\n\n%s" % (", ".join(names), (st.get("log") or "")[-3000:]), main, table
    except ApiError as e:
        raise gr.Error(str(e))


def build():
    with gr.Blocks(title="lambda_batch_base") as demo:
        gr.Markdown("# lambda_batch_base\nファイルを送って AWS Batch（ローカルでは手元のワーカー）で解析します。")
        token = gr.State("")
        ticket = gr.State("")
        types = gr.State({})
        base = gr.Textbox(BASE, label="サーバ")
        me = gr.Markdown("ログインしていません")
        with gr.Tab("ログイン"):
            with gr.Row():
                with gr.Column():
                    gr.Markdown("### ローカルアカウント")
                    user = gr.Textbox(label="ユーザ")
                    pw = gr.Textbox(label="パスワード", type="password")
                    b_login = gr.Button("ログイン", variant="primary")
                with gr.Column():
                    gr.Markdown("### Safie アカウント")
                    b_safie = gr.Button("Safie でログイン")
                    safie_msg = gr.Markdown()
                    b_check = gr.Button("ログインを確認")
        with gr.Tab("解析"):
            f = gr.File(label="ファイル（数 GB まで）", type="filepath")
            with gr.Row():
                typ = gr.Dropdown(label="解析の種類", choices=[], allow_custom_value=True)
                params = gr.Textbox(label="パラメータ（JSON）", value="{}")
            b_run = gr.Button("アップロードして実行", variant="primary")
            log = gr.Textbox(label="経過", lines=8)
            out_files = gr.File(label="結果")
            out_table = gr.Dataframe(label="結果（CSV）", wrap=True)
        with gr.Tab("ジョブ"):
            b_list = gr.Button("一覧を更新")
            jobs = gr.Dataframe(label="ジョブ")
            job_id = gr.Textbox(label="job_id")
            b_res = gr.Button("結果を見る", variant="primary")
            j_log = gr.Textbox(label="ログ", lines=8)
            j_files = gr.File(label="結果")
            j_table = gr.Dataframe(label="結果（CSV）", wrap=True)

        b_login.click(login_local, [base, user, pw], [token, me, typ, types], api_name="login")
        b_safie.click(safie_start, [base], [ticket, safie_msg], api_name=False)
        b_check.click(safie_check, [base, ticket], [token, me, typ, types], api_name=False)
        typ.change(default_params, [types, typ], [params], api_name=False)
        b_run.click(run, [base, token, f, typ, params], [log, out_files, out_table], api_name="run")
        b_list.click(list_jobs, [base, token], [jobs], api_name="jobs")
        b_res.click(job_results, [base, token, job_id], [j_log, j_files, j_table], api_name="results")
    return demo


if __name__ == "__main__":
    build().queue().launch(server_name=os.environ.get("GRADIO_HOST", "127.0.0.1"),
                           server_port=int(os.environ.get("GRADIO_PORT", "7860")))

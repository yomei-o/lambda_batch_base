"""Gradio 画面（client/gradio_app.py と、gradio_cpp の client/gradio_app.cpp）のテスト。

C++ サーバを空の DB で立て、会社とユーザを作り、画面を立てて gradio_client で
ログイン → アップロードして probe を実行 → ジョブ一覧 → 結果 まで動かす。
gradio_client は Python 版にも C++ 版にも同じ API で話せるので、同じテストで両方を確かめる。

    pip install gradio_client   (gradio に入っている)
    python tests/test_gradio.py                                   # Python 版
    python tests/test_gradio.py --ui build/Release/gradio_app.exe # C++ 版
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "client"))
from lbb_client import Client  # noqa: E402
from test_e2e_local import check, make_company, make_user, start_server  # noqa: E402

from gradio_client import Client as GClient, handle_file  # noqa: E402

SRV_PORT, UI_PORT = 18290, 18291


def wait_http(url, proc, timeout=60):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if proc.poll() is not None:
            return False
        try:
            with urllib.request.urlopen(url, timeout=2):
                return True
        except Exception:
            time.sleep(0.5)
    return False


def table_rows(t):
    if isinstance(t, dict):
        return t.get("data") or []
    return []


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ui", default="", help="画面のコマンド（既定は python client/gradio_app.py）")
    ap.add_argument("--build", default=os.path.join(ROOT, "build", "Release"))
    a = ap.parse_args()
    exe = lambda n: os.path.join(a.build, n + (".exe" if os.name == "nt" else ""))  # noqa: E731

    wd = tempfile.mkdtemp(prefix="lbb_gradio_")
    base = "http://127.0.0.1:%d" % SRV_PORT
    srv = start_server("cpp", "%s --spec %s" % (exe("batch_worker"), os.path.join(ROOT, "spec", "jobs.json")),
                       SRV_PORT, wd, a.build)
    ui = None
    try:
        root = Client(base)
        root.login("root", "adminpw")
        co = make_company(root, "画面テスト")
        make_user(root, base, "alice", co)

        cmd = a.ui.split() if a.ui else [sys.executable, os.path.join(ROOT, "client", "gradio_app.py")]
        env = dict(os.environ, LBB_BASE=base, GRADIO_PORT=str(UI_PORT), PYTHONUTF8="1",
                   GRADIO_ANALYTICS_ENABLED="False")
        ui = subprocess.Popen(cmd, cwd=wd, env=env, stdout=open(os.path.join(wd, "ui.log"), "wb"),
                              stderr=subprocess.STDOUT)
        check(wait_http("http://127.0.0.1:%d/" % UI_PORT, ui), "ui did not start: %s" % open(os.path.join(wd, "ui.log"), "rb").read()[-2000:])

        g = GClient("http://127.0.0.1:%d/" % UI_PORT, verbose=False)

        # ログイン（State の token は gradio_client のセッションに残る）
        out = g.predict(base, "alice", "pw-alice", api_name="/login")
        me = out[0] if isinstance(out, (list, tuple)) else out
        check("alice" in str(me) and "画面テスト" in str(me), "login: %s" % (out,))
        print("PASS login:", me)

        # アップロードして probe
        src = os.path.join(wd, "data.bin")
        with open(src, "wb") as f:
            f.write(os.urandom(12 << 20))
        t0 = time.time()
        log, files, table = g.predict(base, handle_file(src), "probe", "{}", api_name="/run")
        check("SUCCEEDED" in log, "run: %s" % log)
        pj = files if isinstance(files, str) else (files or {}).get("path", "")
        check("probe" in os.path.basename(pj) and "probe.json" in log, "no probe result: %s / %s" % (files, log))
        print("PASS run probe (%.1f s): %s" % (time.time() - t0, os.path.basename(pj)))

        # 結果の中身（probe.json の SHA-256 が元ファイルと同じか）
        import hashlib
        want = hashlib.sha256(open(src, "rb").read()).hexdigest()
        got = json.load(open(pj, encoding="utf-8"))
        check(want in json.dumps(got), "sha mismatch: %s" % got)
        print("PASS probe sha256")

        # ジョブ一覧 → 結果
        jobs = g.predict(base, api_name="/jobs")
        rows = table_rows(jobs)
        check(len(rows) == 1 and rows[0][2] == "SUCCEEDED", "jobs: %s" % jobs)
        jid = rows[0][0]
        jl, jf, jt = g.predict(base, jid, api_name="/results")
        check("SUCCEEDED" in jl and jf, "results: %s %s" % (jl, jf))
        print("PASS jobs / results")
        print("ALL PASS")
        return 0
    finally:
        for p in (ui, srv):
            if p:
                p.kill()
                p.wait()
        shutil.rmtree(wd, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())

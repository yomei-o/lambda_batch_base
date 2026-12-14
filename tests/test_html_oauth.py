"""画面の「Safieアカウントでログイン」ボタンを、本物のブラウザ（Playwright の Chromium）で押すテスト。
認可サーバは test_oauth_mock.py の偽物。C++ / Python の両サーバで
api_user.html / api_object.html / index.html を試す。

    pip install playwright && python -m playwright install chromium
    python tests/test_html_oauth.py
"""
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from playwright.sync_api import sync_playwright  # noqa: E402

from test_e2e_local import check, wait_up  # noqa: E402
from test_oauth_mock import EMAIL, MOCK_PORT, Mock  # noqa: E402


def start(kind, port, wd):
    env = dict(os.environ)
    for k in ("S3_BUCKET", "BATCH_JOB_QUEUE", "DATABASE_URL", "RDS_PROXY_HOST", "REDIRECT_URI"):
        env.pop(k, None)
    m = "http://127.0.0.1:%d" % MOCK_PORT
    env.update({"ADMIN_PASSWORD": "adminpw", "PORT": str(port), "HTML_DIR": os.path.join(ROOT, "html"),
                "JOBS_SPEC": os.path.join(ROOT, "spec", "jobs.json"), "PYTHONUTF8": "1",
                "SAFIE_CLIENT_ID": "cid", "SAFIE_CLIENT_SECRET": "sec",
                "SAFIE_AUTHORIZE_URL": m + "/authorize", "SAFIE_TOKEN_URL": m + "/token",
                "SAFIE_USER_INFO_URL": m + "/userinfo"})
    cmd = ([os.path.join(ROOT, "build", "Release", "lambda_server.exe" if os.name == "nt" else "lambda_server")]
           if kind == "cpp" else [sys.executable, os.path.join(ROOT, "python", "lambda_server.py")])
    p = subprocess.Popen(cmd, cwd=wd, env=env, stdout=open(os.path.join(wd, "server.log"), "wb"),
                         stderr=subprocess.STDOUT)
    check(wait_up(port, p), "server did not start")
    return p


def token_works(page, base, tok):
    r = page.request.post(base + "/api/batch/v0/config", data="{}",
                          headers={"Authorization": "Bearer " + tok, "Content-Type": "application/json"})
    return r.json().get("status") == "success"


def run(kind, port, browser):
    base = "http://127.0.0.1:%d" % port
    for name in ("api_user", "api_object"):
        ctx = browser.new_context()
        page = ctx.new_page()
        page.goto(base + "/html/%s.html" % name)
        page.click("#button3_oauth")
        page.wait_for_url("**/html/%s.html" % name, timeout=15000)
        page.wait_for_function("typeof access_token === 'string' && access_token.length > 0", timeout=15000)
        tok = page.evaluate("access_token")
        shown = page.input_value("#textarea3_2")
        check(EMAIL in shown and tok in shown, "%s: textarea %s" % (name, shown))
        check(token_works(page, base, tok), "%s: token does not work" % name)
        # ページを開き直してもログインしたまま（sessionStorage）
        page.reload()
        page.wait_for_function("access_token === %r" % tok, timeout=5000)
        page.click("#button3_logout")
        check(page.evaluate("access_token") == "" and
              page.evaluate("sessionStorage.getItem('access_token')") is None, "%s: logout" % name)
        ctx.close()
        print("  PASS", kind, name, flush=True)

    ctx = browser.new_context()
    page = ctx.new_page()
    page.goto(base + "/")
    page.click("#btnOauth")
    page.wait_for_url("**/html/index.html", timeout=15000)
    page.wait_for_selector("#main", state="visible", timeout=15000)
    check(page.inner_text("#who") == EMAIL, page.inner_text("#who"))
    check("storage=local" in page.inner_text("#cfg"), page.inner_text("#cfg"))
    # 会社に入っていない OAuth ユーザにはアップロード画面ではなく案内を出す
    check(page.is_visible("#noCompany") and not page.is_visible("#work"), "no-company message")
    ctx.close()
    print("  PASS", kind, "index", flush=True)


def main():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", MOCK_PORT), Mock)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    ok = True
    with sync_playwright() as pw:
        browser = pw.chromium.launch()
        for i, kind in enumerate(("cpp", "py")):
            wd = tempfile.mkdtemp(prefix="lbb-html-")
            p = None
            try:
                p = start(kind, 18190 + i, wd)
                run(kind, 18190 + i, browser)
                print("PASS html oauth", kind, flush=True)
            except Exception as e:
                ok = False
                print("FAIL html oauth", kind, repr(e)[:800], flush=True)
                with open(os.path.join(wd, "server.log"), encoding="utf-8", errors="replace") as f:
                    print(f.read()[-1500:])
            finally:
                if p is not None:
                    p.kill()
                    p.wait()
                time.sleep(1)
                shutil.rmtree(wd, ignore_errors=True)
        browser.close()
    srv.shutdown()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

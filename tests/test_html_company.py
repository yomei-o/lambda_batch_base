"""会社・メンバー設定の画面（admin_login.html → admin_company.html）をブラウザで動かすテスト。
C++ / Python の両サーバで、会社の登録 → メンバー追加 → ユーザの company が会社の guid になる →
メンバー削除・会社削除 まで。

    python tests/test_html_company.py
"""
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
from playwright.sync_api import sync_playwright  # noqa: E402

from test_e2e_local import check, wait_up  # noqa: E402

ROOT_GUID = "0" * 32


def api(base, path, body, token):
    req = urllib.request.Request(base + path, data=json.dumps(body).encode(), method="POST",
                                 headers={"Content-Type": "application/json", "Authorization": "Bearer " + token})
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.loads(r.read().decode("utf-8"))


def start(kind, port, wd):
    env = dict(os.environ)
    for k in ("S3_BUCKET", "BATCH_JOB_QUEUE", "DATABASE_URL", "RDS_PROXY_HOST", "SAFIE_CLIENT_ID"):
        env.pop(k, None)
    env.update({"ADMIN_PASSWORD": "admin", "PORT": str(port), "HTML_DIR": os.path.join(ROOT, "html"),
                "JOBS_SPEC": os.path.join(ROOT, "spec", "jobs.json"), "PYTHONUTF8": "1"})
    cmd = ([os.path.join(ROOT, "build", "Release", "lambda_server.exe" if os.name == "nt" else "lambda_server")]
           if kind == "cpp" else [sys.executable, os.path.join(ROOT, "python", "lambda_server.py")])
    p = subprocess.Popen(cmd, cwd=wd, env=env, stdout=open(os.path.join(wd, "server.log"), "wb"),
                         stderr=subprocess.STDOUT)
    check(wait_up(port, p), "server did not start")
    return p


def run(kind, port, browser):
    base = "http://127.0.0.1:%d" % port
    page = browser.new_context().new_page()
    errors = []
    page.on("pageerror", lambda e: errors.append(str(e)))

    page.goto(base + "/html/admin_login.html")
    page.locator("input").nth(0).fill("root")
    page.locator("input").nth(1).fill("admin")
    page.locator("button").first.click()
    page.wait_for_url("**/admin_company.html", timeout=15000)
    page.wait_for_selector("text=会社・メンバー設定", timeout=30000)
    tok = page.evaluate("sessionStorage.getItem('access_token')")

    # 会社を登録
    page.fill("input[placeholder='会社名を入力']", "テスト株式会社")
    page.get_by_role("button", name="作る").click()
    page.wait_for_selector("text=テスト株式会社", timeout=10000)
    lst = api(base, "/api/object/v0/list", {"guid": ROOT_GUID}, tok)["object_list"]
    comps = [o for o in lst if o["type"] == "folder" and o["subtype"] == "company"]
    check(len(comps) == 1 and comps[0]["name"] == "テスト株式会社", comps)
    cguid = comps[0]["guid"]
    sub = api(base, "/api/object/v0/list", {"guid": cguid}, tok)["object_list"]
    check(any(o["subtype"] == "admin" for o in sub), "company has no admin folder: %s" % sub)

    # メンバーを追加（まだいないユーザ → company 付きで作られる）
    page.click("text=テスト株式会社")
    page.wait_for_selector("text=テスト株式会社 のメンバー設定", timeout=10000)
    page.fill("input[placeholder='メールアドレス']", "member@example.com")
    page.fill("input[placeholder='名前']", "メンバー1")
    page.get_by_role("button", name="追加する").click()
    page.wait_for_selector("text=member@example.com", timeout=10000)
    time.sleep(1)
    users = api(base, "/api/user/v0/list", {"limit": 100}, tok)
    ul = users.get("user_list") or users.get("users") or []
    m = [u for u in ul if u.get("user") == "member@example.com"]
    check(m and m[0].get("company") == cguid, "member company: %s" % (m or users))

    # 再読み込みしても見える
    page.reload()
    page.wait_for_selector("text=テスト株式会社", timeout=30000)
    page.click("text=テスト株式会社")
    page.wait_for_selector("text=member@example.com", timeout=10000)

    # メンバー削除 → 会社削除
    page.once("dialog", lambda d: d.accept())
    row = page.locator("tr", has_text="member@example.com")
    row.get_by_role("button").click()
    page.wait_for_selector("text=member@example.com", state="detached", timeout=10000)
    page.once("dialog", lambda d: d.accept())
    page.locator("li", has_text="テスト株式会社").get_by_role("button").click()
    time.sleep(1)
    lst = api(base, "/api/object/v0/list", {"guid": ROOT_GUID}, tok)["object_list"]
    check(not [o for o in lst if o["subtype"] == "company"], "company not deleted: %s" % lst)
    check(not errors, "page errors: %s" % errors)


def main():
    ok = True
    with sync_playwright() as pw:
        browser = pw.chromium.launch()
        for i, kind in enumerate(("cpp", "py")):
            wd = tempfile.mkdtemp(prefix="lbb-company-")
            p = None
            try:
                p = start(kind, 18195 + i, wd)
                run(kind, 18195 + i, browser)
                print("PASS company", kind, flush=True)
            except Exception as e:
                ok = False
                print("FAIL company", kind, repr(e)[:1000], flush=True)
                with open(os.path.join(wd, "server.log"), encoding="utf-8", errors="replace") as f:
                    print(f.read()[-1500:])
            finally:
                if p is not None:
                    p.kill()
                    p.wait()
                time.sleep(1)
                shutil.rmtree(wd, ignore_errors=True)
        browser.close()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

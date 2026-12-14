"""本物の Safie アカウントで通しのテスト（動いているサーバに対して。既定 http://127.0.0.1:8000）。

リダイレクト先として登録した URL のサーバでしか動かないので、自分でサーバを起動しておく。
アカウントは環境変数か deploy/safie_test.local.env（gitignore 済み）から:
    SAFIE_TEST_EMAIL=...   SAFIE_TEST_PASSWORD=...
そのアカウントは、どこかの会社のメンバーにしておくこと（admin_company.html）。

    python tests/test_safie_real.py [--base http://127.0.0.1:8000] [--headed]

確かめること:
  1. index.html: Safie でログイン → 会社名 → 画面からアップロード（3 パート）→ probe → 結果のダウンロード
  2. api_user.html / api_object.html: Safie でログイン → トークンが使える
  3. チケット方式（gradio などブラウザ以外）: lbb_client でチケット → ブラウザでログイン → 受け取ったトークンで
     アップロード → ジョブ → ダウンロード
  4. 後片付け（このテストでアップロードしたものを消す）
"""
import argparse
import hashlib
import json
import os
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "client"))
from lbb_client import Client  # noqa: E402
from playwright.sync_api import sync_playwright  # noqa: E402


def load_account():
    env = {}
    p = os.path.join(ROOT, "deploy", "safie_test.local.env")
    if os.path.exists(p):
        with open(p, encoding="utf-8") as f:
            for line in f:
                if "=" in line and not line.startswith("#"):
                    k, v = line.strip().split("=", 1)
                    env[k] = v
    email = os.environ.get("SAFIE_TEST_EMAIL") or env.get("SAFIE_TEST_EMAIL")
    pw = os.environ.get("SAFIE_TEST_PASSWORD") or env.get("SAFIE_TEST_PASSWORD")
    if not email or not pw:
        print("SKIP: SAFIE_TEST_EMAIL / SAFIE_TEST_PASSWORD が無い")
        sys.exit(0)
    return email, pw


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def safie_login(page, email, pw, base):
    """Safie の認可画面でログイン（同意画面が出たら許可）して、こちらのサーバに戻るまで"""
    page.wait_for_selector("#username", timeout=30000)
    page.fill("#username", email)
    page.fill("#password", pw)
    page.click("input[type=submit][name=authorize]")
    t0 = time.time()
    while time.time() - t0 < 60:
        page.wait_for_load_state("load")
        if page.url.startswith(base):
            return
        btn = page.query_selector("input[type=submit], button[type=submit]")
        if btn and "safie" in page.url:
            err = page.query_selector(".error, .alert, .errorlist")
            if err and err.inner_text().strip():
                raise AssertionError("Safie: " + err.inner_text().strip()[:200])
            btn.click()
        time.sleep(1)
    raise AssertionError("did not come back from Safie: " + page.url)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def test_index(browser, base, email, pw, tmp, cleanup):
    ctx = browser.new_context(accept_downloads=True)
    page = ctx.new_page()
    page.goto(base + "/")
    page.click("#btnOauth")
    safie_login(page, email, pw, base)
    page.wait_for_selector("#main", state="visible", timeout=20000)
    check(page.inner_text("#who") == email, "who=" + page.inner_text("#who"))
    company = page.inner_text("#company")
    check(company and page.is_visible("#work"), "not in a company? " + page.inner_text("#main")[:300])
    print("    company:", company)

    # 画面からアップロード（パートは既定 16 MiB なので 40 MiB で 3 パート）
    src = os.path.join(tmp, "safie_ui_test.bin")
    with open(src, "wb") as f:
        f.write(os.urandom(40 * 1024 * 1024 + 7))
    page.set_input_files("#file", src)
    t0 = time.time()
    page.click("#btnUpload")
    page.wait_for_function("document.getElementById('upMsg').textContent.startsWith('完了') || "
                           "document.getElementById('upMsg').textContent.startsWith('失敗')", timeout=300000)
    msg = page.inner_text("#upMsg")
    check(msg.startswith("完了"), msg)
    print("    upload 40 MiB via UI: %.1f s" % (time.time() - t0))
    tok = page.evaluate("token")
    c = Client(base, token=tok)
    up = [u for u in c.uploads() if u["filename"] == "safie_ui_test.bin"][0]
    cleanup.append((c, up["upload_id"]))
    check(up["user"] == email and up["size"] == os.path.getsize(src), up)

    # 画面から probe
    row = page.locator("#uploads tr", has_text="safie_ui_test.bin").first
    row.get_by_role("button", name="解析").click()
    page.select_option("#jtype", "probe")
    page.click("#btnSubmit")
    page.wait_for_selector("#detail b.st-SUCCEEDED", timeout=120000)
    with page.expect_download(timeout=180000) as dl:
        page.click("#detail a:has-text('probe.json')")
    dst = os.path.join(tmp, "probe_ui.json")
    dl.value.save_as(dst)
    with open(dst, encoding="utf-8") as f:
        pr = json.load(f)
    check(pr["sha256"] == sha256_file(src), pr)
    ctx.close()


def test_api_pages(browser, base, email, pw):
    for name in ("api_user", "api_object"):
        ctx = browser.new_context()
        page = ctx.new_page()
        page.goto(base + "/html/%s.html" % name)
        page.click("#button3_oauth")
        safie_login(page, email, pw, base)
        page.wait_for_url("**/html/%s.html" % name, timeout=20000)
        page.wait_for_function("typeof access_token === 'string' && access_token.length > 0", timeout=15000)
        tok = page.evaluate("access_token")
        check(email in page.input_value("#textarea3_2"), page.input_value("#textarea3_2"))
        r = Client(base, token=tok).call("/api/user/v0/token", {}, need_success=False)
        check(r.get("status") == "success", r)
        print("    %s: token ok (type=%s)" % (name, r.get("type")))
        ctx.close()


def test_ticket(browser, base, email, pw, tmp, cleanup):
    c = Client(base)
    ticket, url = c.oauth_start()
    check(c.oauth_poll(ticket) is None, "pending")
    ctx = browser.new_context()
    page = ctx.new_page()
    page.goto(url)
    safie_login(page, email, pw, base)
    page.wait_for_url("**/oauth_done.html*", timeout=20000)
    ctx.close()
    r = c.oauth_wait(ticket, timeout=30, interval=1)
    check(r["user"] == email, r)
    src = os.path.join(tmp, "safie_client_test.bin")
    with open(src, "wb") as f:
        f.write(os.urandom(5 * 1024 * 1024 + 11))
    up = c.upload(src)
    cleanup.append((c, up["upload_id"]))
    j = c.submit(up["upload_id"], "probe")
    st = c.wait(j, timeout=120, interval=1)
    check(st["job"]["status"] == "SUCCEEDED", st["job"])
    c.download(j, "probe.json", os.path.join(tmp, "probe_client.json"))
    with open(os.path.join(tmp, "probe_client.json"), encoding="utf-8") as f:
        check(json.load(f)["sha256"] == sha256_file(src), "sha")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default="http://127.0.0.1:8000")
    ap.add_argument("--headed", action="store_true")
    a = ap.parse_args()
    email, pw = load_account()
    urllib.request.urlopen(a.base + "/health", timeout=5)
    tmp = tempfile.mkdtemp(prefix="lbb-safie-")
    cleanup = []
    ok = True
    with sync_playwright() as p:
        browser = p.chromium.launch(headless=not a.headed)
        for name, fn in (("index (UI upload + probe)", lambda: test_index(browser, a.base, email, pw, tmp, cleanup)),
                         ("api_user / api_object", lambda: test_api_pages(browser, a.base, email, pw)),
                         ("ticket (client upload + probe)", lambda: test_ticket(browser, a.base, email, pw, tmp, cleanup))):
            try:
                fn()
                print("PASS", name, flush=True)
            except Exception as e:
                ok = False
                print("FAIL", name, repr(e)[:800], flush=True)
        browser.close()
    # 同じユーザがログインし直すと前のトークンは無効になる（ユーザごとにセッション 1 つ）ので、
    # 最後に取ったトークンで消す（同じ会社なので誰のアップロードでも消せる）
    for _, uid in cleanup:
        try:
            cleanup[-1][0].batch("upload_delete", upload_id=uid)
        except Exception as e:
            print("cleanup:", e)
    import shutil
    shutil.rmtree(tmp, ignore_errors=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

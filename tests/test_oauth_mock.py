"""OAuth ログインのテスト（偽の認可サーバを立てる）。C++ / Python サーバの両方で
  1) ブラウザの流れ: safie-auth → 認可 → callback → oauth_done.html#access_token=...
  2) チケットの流れ（gradio などブラウザ外のアプリ）: ticket 付きで開始 → /api/auth/v0/ticket で受け取る
  3) state の使い回し・期限切れ・壊れたチケットが通らないこと

    python tests/test_oauth_mock.py
"""
import http.server
import json
import os
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "client"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lbb_client import Client  # noqa: E402
from test_e2e_local import check, wait_up  # noqa: E402

MOCK_PORT = 18170
EMAIL = "oauth-user@example.com"
seen = {}


class Mock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        if u.path == "/authorize":
            seen["authorize"] = q
            loc = q["redirect_uri"] + "?" + urllib.parse.urlencode({"code": "CODE123", "state": q["state"]})
            self.send_response(302)
            self.send_header("Location", loc)
            self.end_headers()
        elif u.path == "/userinfo":
            ok = self.headers.get("Authorization") == "Bearer AT-xyz"
            self._json({"mail_address": EMAIL} if ok else {}, 200 if ok else 401)
        else:
            self._json({}, 404)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        form = dict(urllib.parse.parse_qsl(self.rfile.read(n).decode()))
        seen["token"] = form
        if form.get("code") == "CODE123" and form.get("client_secret") == "sec":
            self._json({"access_token": "AT-xyz", "refresh_token": "RT", "expires_in": 3600})
        else:
            self._json({"error": "invalid_grant"}, 400)

    def _json(self, obj, code=200):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a, **k):
        return None


opener = urllib.request.build_opener(NoRedirect)


def follow(url, max_hops=6):
    """302 をたどって、最後の Location（oauth_done.html#...）を返す"""
    for _ in range(max_hops):
        try:
            opener.open(url, timeout=10)
            return url
        except urllib.error.HTTPError as e:
            if e.code not in (301, 302, 303):
                raise
            loc = e.headers["Location"]
            url = urllib.parse.urljoin(url, loc)
            if "/html/oauth_done.html" in url:
                return url
    return url


def frag(url):
    return dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(url).fragment))


def run(kind, port, workdir):
    base = "http://127.0.0.1:%d" % port
    env = dict(os.environ)
    for k in ("S3_BUCKET", "BATCH_JOB_QUEUE", "DATABASE_URL", "RDS_PROXY_HOST", "REDIRECT_URI"):
        env.pop(k, None)
    m = "http://127.0.0.1:%d" % MOCK_PORT
    env.update({"ADMIN_PASSWORD": "adminpw", "PORT": str(port), "HTML_DIR": os.path.join(ROOT, "html"),
                "JOBS_SPEC": os.path.join(ROOT, "spec", "jobs.json"), "PYTHONUTF8": "1",
                "SAFIE_CLIENT_ID": "cid", "SAFIE_CLIENT_SECRET": "sec",
                "SAFIE_AUTHORIZE_URL": m + "/authorize", "SAFIE_TOKEN_URL": m + "/token",
                "SAFIE_USER_INFO_URL": m + "/userinfo",
                # ローカルアカウントのログインは社内ネットワークだけ。ここ（127.0.0.1）は外として扱い、
                # Safie（OAuth）ではログインできて、ローカルアカウントでは断られることを確かめる
                "ADMIN_ALLOWED_CIDRS": "10.0.0.0/8"})
    cmd = ([os.path.join(ROOT, "build", "Release", "lambda_server.exe" if os.name == "nt" else "lambda_server")]
           if kind == "cpp" else [sys.executable, os.path.join(ROOT, "python", "lambda_server.py")])
    log = open(os.path.join(workdir, "server.log"), "wb")
    p = subprocess.Popen(cmd, cwd=workdir, env=env, stdout=log, stderr=subprocess.STDOUT)
    try:
        check(wait_up(port, p), "server did not start")
        c = Client(base)
        check(c.call("/api/auth/v0/config")["enabled"] is True, "config")
        r = c.call("/api/user/v0/login", {"user": "root", "password": "adminpw"}, need_success=False)
        check(r.get("status") == "fail" and r.get("message") == "login is not allowed from this network", r)
        r = c.call("/api/user/v0/login", {"user": "nobody", "password": "x"}, need_success=False)
        check(r.get("message") == "login is not allowed from this network", "same answer for unknown user %r" % r)

        # 1) ブラウザの流れ
        end = follow(base + "/api/auth/safie-auth?return=/html/api_user.html")
        f = frag(end)
        check("access_token" in f and f.get("user") == EMAIL and f.get("return") == "/html/api_user.html", end)
        check(seen["authorize"]["client_id"] == "cid" and
              seen["authorize"]["redirect_uri"] == base + "/api/auth/safie/callback", seen["authorize"])
        check(seen["token"]["grant_type"] == "authorization_code", seen["token"])
        c.token = f["access_token"]
        check(c.config()["status"] == "success", "session works for batch api")
        u = c.call("/api/user/v0/token", {}, need_success=False)
        check(u.get("status") == "success", u)

        # 同じ state はもう使えない
        st = seen["authorize"]["state"]
        end2 = follow(base + "/api/auth/safie/callback?code=CODE123&state=" + st)
        check("error=" in end2, end2)
        # 変な return は既定に
        f3 = frag(follow(base + "/api/auth/safie-auth?return=//evil.example/x"))
        check(f3.get("return") == "/html/index.html", f3)

        # 2) チケットの流れ
        c2 = Client(base)
        ticket, url = c2.oauth_start()
        check(c2.oauth_poll(ticket) is None, "pending before login")
        end = follow(url)
        check(frag(end).get("ticket") == "1" and "access_token" not in frag(end), end)
        r = c2.oauth_poll(ticket)
        check(r and r["user"] == EMAIL, r)
        check(c2.oauth_poll(ticket) is None, "ticket is single use")
        check(c2.config()["status"] == "success", "ticket session works")

        # 3) 壊れたチケット
        e = follow(base + "/api/auth/safie-auth?ticket=short")
        check("error=" in e, e)
    finally:
        p.kill()
        p.wait()


def main():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", MOCK_PORT), Mock)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    import shutil
    import tempfile
    ok = True
    for i, kind in enumerate(("cpp", "py")):
        wd = tempfile.mkdtemp(prefix="lbb-oauth-")
        try:
            run(kind, 18180 + i, wd)
            print("PASS oauth", kind, flush=True)
        except Exception as e:
            ok = False
            print("FAIL oauth", kind, repr(e), flush=True)
            with open(os.path.join(wd, "server.log"), encoding="utf-8", errors="replace") as f:
                print(f.read()[-2000:])
        time.sleep(1)
        shutil.rmtree(wd, ignore_errors=True)
    srv.shutdown()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

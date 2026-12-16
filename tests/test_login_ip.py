"""ローカルアカウントのログインの IP 制限: C++ / Python サーバの両方。

    python tests/test_login_ip.py [--build build/Release] [--only cpp]

許す範囲（既定 127.0.0.1/32）でサーバを立てて、管理者 root と一般ユーザ alice がログインできることを見る →
同じ DB のまま ADMIN_ALLOWED_CIDRS=10.0.0.0/8（ここは外）で立て直し → root も alice も（権限にかかわらず）断られ、
無いユーザにも同じ答えを返す（社外にはユーザがあるかどうかも教えない）。Safie（OAuth）は test_oauth_mock で見る。
"""
import argparse
import os
import shutil
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from test_e2e_local import check, make_company, make_user, start_server  # noqa: E402
from lbb_client import Client  # noqa: E402

DENIED = "login is not allowed from this network"


def login(base, user, pw):
    return Client(base).call("/api/user/v0/login", {"user": user, "password": pw}, need_success=False)


def run(srv, port, build):
    wd = tempfile.mkdtemp(prefix="lbb-login-ip-")
    base = "http://127.0.0.1:%d" % port
    p = None
    try:
        os.environ.pop("ADMIN_ALLOWED_CIDRS", None)
        p = start_server(srv, "unused", port, wd, build)
        root = Client(base)
        root.login("root", "adminpw")
        make_user(root, base, "alice", make_company(root, "会社A"))   # type=user
        check(login(base, "alice", "pw-alice").get("status") == "success", "alice inside")
        r = login(base, "alice", "wrong")
        check(r.get("status") == "fail" and r.get("message") != DENIED, "wrong password inside %r" % r)
        p.terminate()
        p.wait()
        p = None
        time.sleep(1)

        os.environ["ADMIN_ALLOWED_CIDRS"] = "10.0.0.0/8"
        p = start_server(srv, "unused", port, wd, build)
        for u, pw in (("root", "adminpw"), ("alice", "pw-alice"), ("alice", "wrong"), ("nobody", "x")):
            r = login(base, u, pw)
            check(r == {"status": "fail", "message": DENIED}, "%s outside %r" % (u, r))
    finally:
        os.environ.pop("ADMIN_ALLOWED_CIDRS", None)
        if p:
            p.terminate()
            p.wait()
        time.sleep(1)
        shutil.rmtree(wd, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=os.path.join(ROOT, "build", "Release"))
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    ok = True
    for port, srv in ((18295, "cpp"), (18296, "py")):
        if a.only and a.only != srv:
            continue
        try:
            run(srv, port, a.build)
            print("PASS server=%s" % srv, flush=True)
        except Exception as e:
            ok = False
            print("FAIL server=%s %r" % (srv, e), flush=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()

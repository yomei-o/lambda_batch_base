"""お試し用に「会社」と、その会社に入った（パスワードで入れる）ユーザを作る。

    python client/make_demo_user.py --base http://127.0.0.1:8000 --admin-password pw \\
        --company デモ社 --user alice --password alice-pw

管理画面（admin_company.html）で足せるメンバーはパスワードの無い（Safie でだけ入れる）ユーザなので、
手元でローカルアカウントのまま試すときに使う。同じ名前の会社がもうあれば、それを使う。
"""
import argparse
import os
import secrets
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lbb_client import ApiError, Client  # noqa: E402

ROOT_GUID = "0" * 32


def find_company(root, name):
    try:
        r = root.call("/api/object/v0/list", {"guid": ROOT_GUID, "limit": 100})
    except ApiError:
        return None
    for o in r.get("object_list") or []:
        if o.get("type") == "folder" and o.get("subtype") == "company" and o.get("name") == name:
            return o.get("guid")
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default="http://127.0.0.1:8000")
    ap.add_argument("--admin", default="root")
    ap.add_argument("--admin-password", required=True)
    ap.add_argument("--company", required=True)
    ap.add_argument("--user", required=True)
    ap.add_argument("--password", required=True)
    a = ap.parse_args()
    root = Client(a.base)
    root.login(a.admin, a.admin_password)
    guid = find_company(root, a.company)
    if guid is None:
        guid = secrets.token_hex(16)
        root.call("/api/object/v0/add", {"guid": guid, "parent_guid": ROOT_GUID, "enable": "enabled",
                                         "type": "folder", "subtype": "company"})
        root.call("/api/object/v0/update", {"guid": guid, "name": a.company})
        print("会社を作りました:", a.company)
    else:
        print("会社はもうあります:", a.company)
    root.call("/api/user/v0/add", {"user": a.user, "password": a.password, "type": "user", "company": guid})
    c = Client(a.base)
    c.login(a.user, a.password)
    cfg = c.config()
    print("ユーザ %s でログインできました（会社: %s）" % (a.user, (cfg.get("company") or {}).get("name")))


if __name__ == "__main__":
    main()

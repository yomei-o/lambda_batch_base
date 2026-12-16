import ipaddress
from fastapi import FastAPI, Request, HTTPException, Depends
import sys


# ローカルアカウントでログインしてよい送信元（権限にかかわらず）。環境変数 ADMIN_ALLOWED_CIDRS（カンマ区切り）、
# 未設定なら 127.0.0.1/32 だけ。C++ 版 ipmatch.h と同じ。Safie アカウント（OAuth）のログインには掛けない。
import os
ALLOWED_CIDRS = [c.strip() for c in os.environ.get("ADMIN_ALLOWED_CIDRS", "127.0.0.1/32").split(",") if c.strip()]

# 事前にオブジェクト化しておくと高速
ALLOWED_NETWORKS = [ipaddress.ip_network(cidr) for cidr in ALLOWED_CIDRS]

def get_client_ip(request: Request):
    # Lambda の中で動いているときだけ x-amzn-request-context を信じる
    # （lambda-adapter がクライアントの同名ヘッダを捨てて付け直す）。ローカルでは見ない。
    if os.environ.get("AWS_LAMBDA_RUNTIME_API"):
        import json
        try:
            ctx = json.loads(request.headers.get("x-amzn-request-context", ""))
            return ctx["http"]["sourceIp"]
        except Exception:
            return None
    # 信頼できるリバースプロキシの後ろに置くときだけ TRUST_X_FORWARDED_FOR=1
    if os.environ.get("TRUST_X_FORWARDED_FOR") == "1":
        xff = request.headers.get("x-forwarded-for", "")
        if xff:
            return xff.split(",")[0].strip()
    if request.client is None:
        return None
    return request.client.host


# CIDRの範囲内かどうかを返す（例外は投げない）
def is_ip_in_cidrs(request: Request) -> bool:
    client_ip_str = get_client_ip(request)

    if not client_ip_str:
        print("#### is_ip_in_cidrs IP address missing",file=sys.stderr)
        return False

    # ローカルだと "127.0.0.1" や "::1" (IPv6) が入ってくる
    try:
        client_ip = ipaddress.ip_address(client_ip_str)
    except ValueError:
        print(f"#### is_ip_in_cidrs invalid IP address {client_ip_str}",file=sys.stderr)
        return False

    if not any(client_ip in net for net in ALLOWED_NETWORKS):
        print(f"Access denied for {client_ip_str}",file=sys.stderr)
        return False
    print("#### is_ip_in_cidrs OK client_ip="+client_ip_str,file=sys.stderr)
    return True


# CIDRの範囲外なら 403 を返す（Depends用）
def verify_ip_in_cidrs(request: Request):
    if not is_ip_in_cidrs(request):
        client_ip_str = get_client_ip(request)
        if not client_ip_str:
            raise HTTPException(status_code=403, detail="IP address missing")
        raise HTTPException(status_code=403, detail=f"Access denied for {client_ip_str}")

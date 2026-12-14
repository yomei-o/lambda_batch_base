"""OAuth2 ログイン（Safie アカウント）。C++ 版は cpp/main/testsv_api_auth.h（説明もそちら）。

    GET  /api/auth/safie                ログイン画面（html/safie_auth.html へ）
    GET  /api/auth/safie-auth?return=/html/xxx.html&ticket=<英数字16〜64>
    GET  /api/auth/safie/callback
    POST /api/auth/v0/ticket {ticket}
    POST /api/auth/v0/config

環境変数: SAFIE_CLIENT_ID, SAFIE_CLIENT_SECRET, REDIRECT_URI, SAFIE_AUTHORIZE_URL / SAFIE_TOKEN_URL /
          SAFIE_USER_INFO_URL, OAUTH_SCOPE, OAUTH_DEFAULT_COMPANY
"""
import json
import re
import sys
import time
import urllib.parse

from fastapi import APIRouter, Depends, Request
from fastapi.responses import RedirectResponse
from sqlalchemy import or_
from sqlalchemy.orm import Session

import aws_client
import model_batch
import model_session
import model_user
from app_common import env, now_str, random_hex, utc_str
from database import SessionLocal, engine
from testsv_api_user import (SESSION_AUTH_TYPE_TEMP, add_session, generate_simple_uuid, hash_pass)

router = APIRouter()

PROVIDER = "safie"
STATE_EXPIRE_SEC = 600
TICKET_EXPIRE_SEC = 300

model_batch.Base.metadata.create_all(bind=engine, tables=[model_batch.OauthState.__table__,
                                                          model_batch.OauthToken.__table__])


def client_id():
    return env("SAFIE_CLIENT_ID")


def client_secret():
    return env("SAFIE_CLIENT_SECRET")


def authorize_url():
    return env("SAFIE_AUTHORIZE_URL", "https://openapi.safie.link/v2/auth/authorize")


def token_url():
    return env("SAFIE_TOKEN_URL", "https://openapi.safie.link/v2/auth/token")


def user_info_url():
    return env("SAFIE_USER_INFO_URL", "https://openapi.safie.link/v2/users/information")


def redirect_uri(request: Request) -> str:
    from app_common import base_url
    return env("REDIRECT_URI") or base_url(request) + "/api/auth/safie/callback"


_RET_RE = re.compile(r"^[A-Za-z0-9/._-]+$")
_TICKET_RE = re.compile(r"^[A-Za-z0-9]{16,64}$")


def valid_return(r: str) -> bool:
    return bool(r) and len(r) <= 200 and r[0] == "/" and "//" not in r and bool(_RET_RE.match(r))


def valid_ticket(t: str) -> bool:
    return bool(_TICKET_RE.match(t or ""))


def q(s: str) -> str:
    return urllib.parse.quote(s, safe="-_.~")


def redirect(url: str):
    return RedirectResponse(url=url, status_code=302, headers={"Cache-Control": "no-store"})


def redirect_error(msg: str):
    return redirect("/html/oauth_done.html#error=" + q(msg))


def get_db():
    db = SessionLocal()
    try:
        yield db
    finally:
        db.close()


def http(method, url, headers, body=b""):
    u = urllib.parse.urlsplit(url)
    pq = (u.path or "/") + ("?" + u.query if u.query else "")
    return aws_client.send(u.scheme, u.netloc, method, pq, headers, body)


def issue_session(db: Session, user: str) -> str:
    """自前のセッションを発行する（user/password のログインと同じ「ユーザごとに 1 行」の作り）"""
    skey = generate_simple_uuid()
    add_session(db, user, skey)
    (db.query(model_session.Session)
       .filter(model_session.Session.user == user,
               or_(model_session.Session.auth_type.is_(None),
                   model_session.Session.auth_type != SESSION_AUTH_TYPE_TEMP))
       .update({"auth_type": PROVIDER}, synchronize_session=False))
    db.commit()
    return skey


def ensure_user(db: Session, email: str):
    if db.query(model_user.User).filter(model_user.User.user == email).first():
        return
    # パスワードでは入れないように、誰も知らない値のハッシュにしておく
    db.add(model_user.User(user=email, password=hash_pass(email, random_hex(32)), type="user",
                           company=env("OAUTH_DEFAULT_COMPANY", "oauth"), enable="enabled",
                           auth_type=PROVIDER, created_by=PROVIDER, updated_by=PROVIDER))
    db.commit()


def save_provider_token(db: Session, user, at, rt, expires_in):
    T = model_batch.OauthToken
    db.query(T).filter(T.user == user, T.provider == PROVIDER).delete()
    db.add(T(user=user, provider=PROVIDER, access_token=at, refresh_token=rt,
             expire=utc_str(time.time() + expires_in), updated_at=now_str()))
    db.commit()


@router.get("/auth/safie")
def login_page(request: Request):
    r = request.query_params.get("return", "")
    return redirect("/html/safie_auth.html" + (("?return=" + q(r)) if valid_return(r) else ""))


@router.get("/auth/safie-auth")
def authorize(request: Request, db: Session = Depends(get_db)):
    if not client_id():
        return redirect_error("OAuth is not configured (SAFIE_CLIENT_ID)")
    ret = request.query_params.get("return", "")
    ticket = request.query_params.get("ticket", "")
    if not valid_return(ret):
        ret = "/html/index.html"
    if ticket and not valid_ticket(ticket):
        return redirect_error("bad ticket")
    state = random_hex(16)
    S = model_batch.OauthState
    try:
        db.query(S).filter(S.expire < now_str()).delete()
        db.add(S(state=state, ret=ret, ticket=ticket, expire=utc_str(time.time() + STATE_EXPIRE_SEC)))
        db.commit()
    except Exception as e:
        print("oauth: state insert failed: %s" % e, file=sys.stderr)
        return redirect_error("database error")
    return redirect(authorize_url() + "?response_type=code&client_id=" + q(client_id()) +
                    "&redirect_uri=" + q(redirect_uri(request)) +
                    "&scope=" + q(env("OAUTH_SCOPE", "safie-api")) + "&state=" + state)


@router.get("/auth/safie/callback")
def callback(request: Request, db: Session = Depends(get_db)):
    state = request.query_params.get("state", "")
    code = request.query_params.get("code", "")
    if not state or not code:
        return redirect_error(request.query_params.get("error") or "missing code or state")
    S = model_batch.OauthState
    row = (db.query(S).filter(S.state == state, S.expire >= now_str(), S.skey.is_(None)).first())
    if row is None:
        return redirect_error("invalid or expired state")
    ret, ticket = row.ret or "", row.ticket or ""
    db.query(S).filter(S.state == state).delete()   # state は 1 回だけ
    db.commit()

    form = ("grant_type=authorization_code&client_id=" + q(client_id()) +
            "&client_secret=" + q(client_secret()) + "&redirect_uri=" + q(redirect_uri(request)) +
            "&code=" + q(code))
    tr = http("POST", token_url(), {"Content-Type": "application/x-www-form-urlencoded"}, form.encode())
    if not tr.ok or not (200 <= tr.status < 300):
        print("oauth: token request failed: %s %d" % (tr.error, tr.status), file=sys.stderr)
        return redirect_error("failed to get access token")
    try:
        t = json.loads(tr.body)
    except Exception:
        t = {}
    at = t.get("access_token") or ""
    rt = t.get("refresh_token") or ""
    expires_in = t.get("expires_in") if isinstance(t.get("expires_in"), int) else 0
    if not at:
        return redirect_error("no access_token")
    ur = http("GET", user_info_url(), {"Authorization": "Bearer " + at})
    email = ""
    try:
        if ur.ok and ur.status == 200:
            email = json.loads(ur.body).get("mail_address") or ""
    except Exception:
        pass
    if not email:
        return redirect_error("failed to get user info (mail_address)")

    try:
        ensure_user(db, email)
        u = db.query(model_user.User).filter(model_user.User.user == email).first()
        if u is None or u.enable != "enabled":
            return redirect_error("user is disabled")
        skey = issue_session(db, email)
        save_provider_token(db, email, at, rt, expires_in if expires_in > 0 else 3600)
        if ticket:
            db.add(S(state=random_hex(16), ret=ret, ticket=ticket, skey=skey, user=email,
                     expire=utc_str(time.time() + TICKET_EXPIRE_SEC)))
            db.commit()
    except Exception as e:
        print("oauth: session failed: %s" % e, file=sys.stderr)
        return redirect_error("database error")
    print("oauth: login user=%s ticket=%s" % (email, "yes" if ticket else "no"), file=sys.stderr)
    if ticket:
        return redirect("/html/oauth_done.html#ticket=1&user=" + q(email))
    return redirect("/html/oauth_done.html#access_token=" + skey + "&user=" + q(email) + "&return=" + q(ret))


async def _body(request: Request) -> dict:
    try:
        b = await request.json()
        return b if isinstance(b, dict) else {}
    except Exception:
        return {}


@router.post("/auth/v0/ticket")
async def api_ticket(request: Request):
    p = await _body(request)
    ticket = p.get("ticket") if isinstance(p.get("ticket"), str) else ""
    res = {"status": "fail"}
    if not valid_ticket(ticket):
        return res
    db = SessionLocal()
    try:
        S = model_batch.OauthState
        row = db.query(S).filter(S.ticket == ticket, S.expire >= now_str(), S.skey.isnot(None)).first()
        if row is None:
            res["message"] = "pending"
            return res
        res = {"status": "success", "access_token": row.skey, "user": row.user}
        db.query(S).filter(S.ticket == ticket).delete()
        db.commit()
        return res
    finally:
        db.close()


@router.post("/auth/v0/config")
def api_config():
    return {"status": "success", "enabled": bool(client_id()), "provider": PROVIDER}

from fastapi import FastAPI, APIRouter,Body, Request, Header, Depends

from sqlalchemy import or_
from sqlalchemy.orm import Session
from database import SessionLocal, engine

import model_user
import model_session

import hashlib
import uuid, string, secrets
import datetime
from typing import Optional, List

import os
import sys

import ipmatch

router = APIRouter()

#
#
#
def generate_simple_uuid() -> str:
    return uuid.uuid4().hex  # ハイフンなし & 小文字16進数（0-9a-f）


def hash_pass(user: str, passwd: str) -> str:
    str = user + "::" + passwd
    hash_sha256 = hashlib.sha256(str.encode())
    return hash_sha256.hexdigest()


# login API で発行するセッションの有効期間（時間）
SESSION_EXPIRE_HOURS = 24


# session.expire は naive な UTC で保存・比較する。
# ローカル(JST)と Lambda(UTC) で同じ DB を共有しているため、
# ローカル時刻で書くと 9 時間ずれて期限判定が壊れる（有効な
# セッションが期限切れ扱いで削除される）。
def utcnow() -> datetime.datetime:
    return datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)


def get_session_expire() -> datetime.datetime:
    return utcnow() + datetime.timedelta(hours=SESSION_EXPIRE_HOURS)
    # return utcnow() + datetime.timedelta(seconds=10)

#
#

def init_user():
    print("init_user()")

    #model_user.Object.__table__.drop(bind=engine, checkfirst=True)
    # テーブル作成（存在していれば何もしない）
    model_user.Base.metadata.create_all(bind=engine)

    db: Session = SessionLocal()
    try:
        # Fruit テーブルが空なら初期データ投入
        count = db.query(model_user.User).count()
        if count == 0:
            # 最初の管理者（super）。パスワードは ADMIN_PASSWORD、未設定なら乱数を作ってログに出す。
            # ユーザ名は ADMIN_USER（既定 root）。C++ 版と同じ。
            au = os.environ.get("ADMIN_USER") or "root"
            ap = os.environ.get("ADMIN_PASSWORD") or ""
            if not ap:
                ap = secrets.token_hex(8)
                print("init_user: created %s with password %s (set ADMIN_PASSWORD to choose)" % (au, ap),
                      file=sys.stderr)
            db.add(model_user.User(user=au, password=hash_pass(au, ap), company="root",
                                   enable="enabled", type="super"))
            db.commit()
            print("seed data inserted")
        else:
            print("seed skipped (already exists)")

    finally:
        db.close()

init_user()

def init_session():
    print("init_session()")

    #model_session.Object.__table__.drop(bind=engine, checkfirst=True)
    # テーブル作成（存在していれば何もしない）
    model_session.Base.metadata.create_all(bind=engine)

init_session()

def get_db():
    db = SessionLocal()
    try:
        yield db
    finally:
        db.close()


def extract_bearer_token(auth_header):
    if not auth_header:
        return ""
    auth_header = auth_header.strip()
    if auth_header.lower().startswith("bearer"):
        rest = auth_header[6:]
        parts = rest.lstrip().split(None, 1)
        if parts:
            return parts[0].strip()
    return ""
    
def get_skip_limit(data) -> tuple[int, int]:
    skip = 0
    limit = 100
    if "skip" in data:
        skip = int(data["skip"])
    if "limit" in data:
        limit = int(data["limit"])
    if skip < 0:
        skip = 0
    if limit < 1:
        limit = 100
    if limit > 100:
        limit = 100
    #print("skip="+str(skip))
    #print("limit="+str(limit))
    return skip, limit


#
# user
#

def get_users(
    db: Session, skip: int = 0, limit: int = 100
) -> Optional[List[model_user.User]]:
    return db.query(model_user.User).offset(skip).limit(limit).all()


def get_users_count(db: Session) -> int:
    return db.query(model_user.User).count()


def get_users_with_company(
    db: Session, company: str, skip: int = 0, limit: int = 100
) -> Optional[model_user.User]:
    return (
        db.query(model_user.User)
        .filter(model_user.User.company == company)
        .offset(skip)
        .limit(limit)
        .all()
    )


def get_users_with_company_count(db: Session, company: str) -> int:
    return db.query(model_user.User).filter(model_user.User.company == company).count()


def get_user(db: Session, user: str) -> Optional[model_user.User]:
    return db.query(model_user.User).filter(model_user.User.user == user).first()


def add_user(db: Session, user: model_user.User) -> None:
    # 空のユーザ名ではユーザを作らせない
    if not user.user:
        return
    user.enable = "enabled"
    if user.company is None or user.company == "":
        user.company = "noname"
    db.add(user)
    db.commit()


def delete_user(db: Session, user: str) -> None:
    db.query(model_user.User).filter(model_user.User.user == user).delete()
    db.commit()


def update_user(db: Session, user: model_user.User) -> None:
    # 空のユーザ名の行は更新させない（変更途中の内容は破棄する）
    if not user.user:
        db.rollback()
        return
    db.commit()


# session
def get_sessions(
    db: Session, skip: int = 0, limit: int = 100
) -> Optional[List[model_session.Session]]:
    return db.query(model_session.Session).offset(skip).limit(limit).all()


def get_user_from_session(db: Session, skey: str) -> Optional[model_user.User]:
    r = db.query(model_session.Session).filter(model_session.Session.skey == skey).first()
    if r is None:
        return None
    if r.expire < utcnow():
        return None
    user = get_user(db, r.user)
    if user is None:
        return None
    if user.enable != "enabled":
        return None
    return user


def get_sessions_count(db: Session) -> int:
    return db.query(model_session.Session).count()


# object の create_temp_session が発行する一時セッションの auth_type。
# 通常ログインのセッション行とは別行で管理するため、ログイン側は
# この auth_type の行を触らないようにしている。
SESSION_AUTH_TYPE_TEMP = "temp"


# 通常ログイン用（＝一時セッションではない）セッション行を絞り込む条件
def not_temp_session():
    return or_(
        model_session.Session.auth_type.is_(None),
        model_session.Session.auth_type != SESSION_AUTH_TYPE_TEMP,
    )


def add_session(db: Session, user: str, sess: str) -> None:
    # db.query(model_session.Session).filter(model_session.Session.user == user).delete()
    # db.commit()
    s = model_session.Session(user=user, skey="none",expire=get_session_expire())
    r = db.query(model_session.Session).filter(
        model_session.Session.user == user, not_temp_session()).first()
    if r is None:
        db.add(s)
        db.commit()
    r = db.query(model_session.Session).filter(
        model_session.Session.user == user, not_temp_session()).first()
    r.skey = sess
    r.expire = get_session_expire()
    db.commit()
    # 期限切れセッションの削除。commit しないと get_db() の close() で
    # ロールバックされて実際には消えないので注意
    db.query(model_session.Session).filter(
        model_session.Session.expire < utcnow()
    ).delete()
    db.commit()

# 一時セッション（auth_type = "temp"）を作成して skey を返す。
#
# object の create_temp_session から呼ばれる。パスワード確認は行わない
# （呼び出し元 API 側で権限を確認済み）。通常ログインのセッション行とは
# 別行で管理するので、対象ユーザが別端末でログイン中でも追い出さない。
# 同じユーザに再発行するときは既存の一時セッション行を使い回す。
def create_temp_session(db: Session, user: str) -> str:
    if not user:
        return ""
    sess = generate_simple_uuid()
    # 発行ごとに独立した行を作る（以前は 1 行を使い回していたので、同じ会社の
    # 誰かが発行し直すと前に配った URL が無効になっていた）。各行が「発行から
    # 24 時間」の期限を持ち、互いに無効化しない。期限切れの行はログイン時に
    # まとめて削除される（add_session の末尾）。
    # ログイン時だけでなく発行時にも期限切れを掃除する（誰もログインしない間に
    # 発行だけ続いても、古い skey が溜まらないように）。
    db.query(model_session.Session).filter(
        model_session.Session.expire < utcnow()
    ).delete()
    r = model_session.Session(
        user=user,
        skey=sess,
        expire=get_session_expire(),
        auth_type=SESSION_AUTH_TYPE_TEMP,
    )
    db.add(r)
    db.commit()
    return sess


#
# user api
#

def user_login(db: Session, user:dict)->dict:
    res = {"status":"fail"}
    try:
        r = db.query(model_user.User).filter(model_user.User.user == user["user"]).first()
        if r is None:
            return res
        if r.password != hash_pass(user["user"], user["password"]):
            return res
        if r.enable != "enabled":
            return res
        sess = generate_simple_uuid()
        add_session(db, user["user"], sess)
        res["status"] = "success"
        res["access_token"] = sess
    except:
        pass
    return res

def user_list(
    db: Session, skey: str, data: dict, skip: int = 0, limit: int = 100
    ) -> dict:
    total_count = 0
    res = {"status":"fail"}
    try:
        if limit > 100:
            limit = 100
        user = get_user_from_session(db, skey)
        if user is None:
            return res
        if user.type != "super" and user.type != "admin":
            return res
        sess_comp = user.company
        data_company=""
        if "company" in data:
            data_company=data["company"]
        if user.type == "super":
            sess_comp = data_company
            if data_company == "":
                sess_comp = "all"
            if data_company == "all":
                sess_comp = "all"
        if user.type == "super" and sess_comp == "all":
            users = get_users(db, skip, limit)
            total_count = get_users_count(db)
        else:
            users = get_users_with_company(db, sess_comp, skip, limit)
            total_count = get_users_with_company_count(db, sess_comp)
        res["user_list"]=[]
        for user in users:
            item = {}
            for prop in [
                "user",
                "type",
                "company",
                "enable",
                "password",
                "memo",
                "nickname",
                "auth_type",
                "created_by",
                "created_at",
                "updated_by",
                "updated_at",
            ]:
                item[prop]=getattr(user, prop)
            res["user_list"].append(item)
        res["columns"]=[]
        for str in [
            "user",
            "type",
            "company",
            "enable",
            "password",
            "memo",
            "nickname",
            "auth_type",
            "created_by",
            "created_at",
            "updated_by",
            "updated_at",
        ]:
            col ={}
            col["field"] = str
            col["title"] = str
            res["columns"].append(col)
        res["total_count"] = total_count
        res["status"] = "success"
    except:
        pass
    return res

SESSION_PROPS = [
    "user",
    "skey",
    "expire",
    "auth_type",
    "created_at",
    "updated_at",
]


# 全ユーザの全セッションを返す（super 権限のみ）
def session_listall(
    db: Session, skey: str, data: dict, skip: int = 0, limit: int = 100
    ) -> dict:
    total_count = 0
    res = {"status":"fail"}
    try:
        if limit > 100:
            limit = 100
        user = get_user_from_session(db, skey)
        if user is None:
            return res
        if user.type != "super":
            return res
        sessions = get_sessions(db, skip, limit)
        total_count = get_sessions_count(db)
        res["session_listall"]=[]
        for sess in sessions:
            item = {}
            for prop in SESSION_PROPS:
                item[prop]=getattr(sess, prop)
            res["session_listall"].append(item)
        res["columns"]=[]
        for str in SESSION_PROPS:
            col ={}
            col["field"] = str
            col["title"] = str
            res["columns"].append(col)
        res["total_count"] = total_count
        res["status"] = "success"
    except:
        pass
    return res


# 社内ネットワーク限定でログインさせる権限かどうか
# user 権限（一般ユーザ）は社外ネットワークからでもログインできる
# super / admin 権限は社内ネットワーク（ipmatch の CIDR）からのみログインできる
def is_internal_network_only(user_type: str) -> bool:
    return user_type != "user"


def user_add(db: Session, skey: str, user: dict) -> dict:
    res = {"status":"fail"}
    try:
        if "type" not in user:
            return res
        if user["type"] != "super" and user["type"] != "admin" and user["type"] != "user":
            return res
        if "password" not in user:
            return res
        if "user" not in user:
            return res
        if user["user"]=="" or user["password"]=="" or user["type"]=="":
            return res
        cuser = model_user.User(
            user=user["user"], type=user["type"], password=user["password"], company=user.get("company") or ""
            )
        suser = get_user_from_session(db, skey)
        if suser is None:
            return res
        if suser.type != "super" and suser.type != "admin":
            return res
        tuser = get_user(db, user["user"])
        if tuser:
            return res
        if suser.type == "admin":
            if user["type"] != "admin" and user["type"] != "user":
                return res
            cuser.company = suser.company
        cuser.password = hash_pass(user["user"], user["password"])
        cuser.created_by = suser.user
        cuser.updated_by = suser.user
        if cuser.company == "":
            cuser.company = suser.company
        add_user(db, cuser)
        res["status"] = "success"
    except:
        pass
    return res


def user_delete(db: Session, skey: str, user: dict) -> dict:
    res = {"status":"fail"}
    try:
        if "user" not in user:
            return res
        if user["user"]=="":
            return res
        suser = get_user_from_session(db, skey)
        if suser is None:
            return res
        if suser.type != "super" and suser.type != "admin":
            return res
        tuser = get_user(db, user["user"])
        if tuser is None:
            return res
        if suser.type == "admin":
            if tuser.company != suser.company:
                return res
        delete_user(db, user["user"])
        res["status"] = "success"
    except:
        pass
    return res


def user_token(db: Session, skey: str) -> dict:
    res = {"status":"fail"}
    suser = get_user_from_session(db, skey)
    if suser is None:
        return res
    res["type"] = suser.type
    res["company"] = suser.company
    res["status"] = "success"
    return res

def user_update(db: Session, skey: str, user: dict) -> dict:
    res = {"status":"fail"}
    if "user" not in user or user["user"] == "":
        return res
    if "enable" is user:
        if user["enable"] != "enabled" and user["enable"] != "disabled":
            return res
    suser = get_user_from_session(db, skey)
    if suser is None:
        return res
    if suser.type != "super" and suser.type != "admin":
        return res
    if suser.type == "admin":
        if "type" is user:
            if user.type != "admin" and user.type != "user":
                return res
            if user.company != "":
                user.company = ""
    tuser = get_user(db, user["user"])
    if tuser is None:
        user_add(db, skey, user)
        tuser = get_user(db, user["user"])
    if tuser is None:
        return res
    if suser.type == "admin":
        if suser.company != tuser.company:
            return res
    if "password" in user and user["password"]!="":
        tuser.password = hash_pass(user["user"], user["password"])
    if "company" in user and user["company"]!="":
        tuser.company = user["company"]
    if "enable" in user and user["enable"]!="":
        tuser.enable = user["enable"]
    if "type" in user and user["type"]!="":
        tuser.type = user["type"]
    if "memo" in user and user["memo"]!="":
        tuser.memo = user["memo"]
    if "nickname" in user and user["nickname"]!="":
        tuser.type = user["nickname"]
    if "auth_type" in user and user["auth_type"]!="":
        tuser.type = user["auth_type"]
    tuser.updated_by = suser.user
    update_user(db, tuser)
    res["status"] = "success"
    return res


#
#
#
@router.post("/user/v0/xxxxx")
async def api_user_xxxxx(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res={}

    return res

@router.post("/user/v0/hello")
async def api_user_hello(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res={}
    res["hello"]="hello_python"
    res["status"]="success"
    return res


@router.post("/user/v0/login")
async def api_user_login(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    res = {"status":"fail"}

    if "user" not in body:
        return res
    tuser = get_user(db, body["user"])
    if tuser is None:
        return res
    if is_internal_network_only(tuser.type) and not ipmatch.is_ip_in_cidrs(request):
        print("#### login denied (internal network only) user="
            + str(body["user"]) + " type=" + str(tuser.type), file=sys.stderr)
        return res

    res=user_login(db, body)

    return res


@router.post("/user/v0/list")
async def api_user_list(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    skip, limit = get_skip_limit(body)
    res = user_list(db, extract_bearer_token(authorization), body,skip, limit)
    return res

@router.post("/user/v0/sessionlistall")
async def api_user_sessionlistall(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    skip, limit = get_skip_limit(body)
    res = session_listall(db, extract_bearer_token(authorization), body, skip, limit)
    return res


@router.post("/user/v0/add")
async def api_user_add(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = user_add(db, extract_bearer_token(authorization), body)

    return res


@router.post("/user/v0/delete")
async def api_user_delete(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = user_delete(db, extract_bearer_token(authorization), body)

    return res


@router.post("/user/v0/token")
async def api_user_token(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = user_token(db, extract_bearer_token(authorization))

    return res

@router.post("/user/v0/update")
async def api_user_update(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = user_update(db, extract_bearer_token(authorization), body)

    return res

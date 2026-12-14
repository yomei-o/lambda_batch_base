from fastapi import FastAPI, APIRouter,Body, Request, Header, Depends
from sqlalchemy import func
from sqlalchemy.orm import Session
from database import SessionLocal, engine

from testsv_api_user import generate_simple_uuid,get_user_from_session
from testsv_api_user import create_temp_session as create_user_temp_session
import model_session
import model_user
import model_object

import uuid
import hashlib
import json
import uuid, string, secrets
import datetime
from typing import Optional, List

router = APIRouter()

#
#

def init_object():
    print("init_object()")

    #model_object.Object.__table__.drop(bind=engine, checkfirst=True)
    # テーブル作成（存在していれば何もしない）
    model_object.Base.metadata.create_all(bind=engine)

    db: Session = SessionLocal()
    try:
        # Fruit テーブルが空なら初期データ投入
        count = db.query(model_object.Object).count()
        if count == 0:
            objects = [
                model_object.Object(guid="00000000000000000000000000000000",enable="enabled",
		parent_guid="00000000000000000000000000000000",type="folder",subtype="root",name="root folder"),
                model_object.Object(guid="00000000000000000000000000000001",enable="enabled",
		parent_guid="00000000000000000000000000000000",type="folder",subtype="admin",name="admin folder"),
                model_object.Object(guid="00000000000000000000000000000002",enable="enabled",
		parent_guid="00000000000000000000000000000001",type="item",subtype="user",name="user item",val0="root"),
            ]
            db.add_all(objects)
            db.commit()
            print("seed data inserted")
        else:
            print("seed skipped (already exists)")

    finally:
        db.close()

init_object()


#
#
#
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
# object
#

#def generate_simple_uuid() -> str:
#def get_user_from_session(db: Session, skey: str) -> Optional[model_user.User]:

def get_objects_all_count(db: Session) -> int:
    return db.query(model_object.Object).count()

def get_objects_all(
    db: Session, skip: int = 0, limit: int = 100
    ) -> Optional[List[model_user.User]]:
    return db.query(model_object.Object).offset(skip).limit(limit).all()

def get_objects_count(db: Session,guid:str) -> int:
    return db.query(model_object.Object).filter(model_object.Object.parent_guid==guid).count()

def get_objects(
    db: Session, guid:str,skip: int = 0, limit: int = 100
    ) -> Optional[List[model_user.User]]:
    return db.query(model_object.Object).filter(model_object.Object.parent_guid==guid).offset(skip).limit(limit).all()


def object_listall(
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
        total_count=get_objects_all_count(db);
        objects = get_objects_all(db, skip, limit)
        res["object_listall"]=[]
        for object in objects:
            res["object_listall"].append(object)
        res["columns"]=[]
        for str in [
            "guid",
            "parent_guid",
            "type",
            "subtype",
            "enable",
            "name",
            "memo",
            "val0",
            "val1",
            "val2",
            "val3",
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


def object_list(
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
        if not is_admin(db, data["guid"], user.user):
            return False
        total_count=get_objects_count(db,data["guid"]);
        objects = get_objects(db, data["guid"],skip, limit)
        res["object_list"]=[]
        for object in objects:
            res["object_list"].append(object)
        res["columns"]=[]
        for str in [
            "guid",
            "parent_guid",
            "type",
            "subtype",
            "enable",
            "name",
            "memo",
            "val0",
            "val1",
            "val2",
            "val3",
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

from sqlalchemy.orm import Session

def is_admin(db: Session, guid: str, user: str) -> bool:
    # 最初のオブジェクトを取得
    obj = (
        db.query(model_object.Object)
        .filter(model_object.Object.guid == guid)
        .first()
    )

    if not obj:
        return False

    # adminフォルダ or item の場合の guid 差し替えロジック
    if obj.type == "folder" and obj.subtype == "admin":
        guid = obj.parent_guid

    elif obj.type == "item":
        parent = (
            db.query(model_object.Object)
            .filter(model_object.Object.guid == obj.parent_guid)
            .first()
        )

        if parent:
            if parent.type == "folder" and parent.subtype == "admin":
                # adminフォルダ内の item → 親の親
                guid = parent.parent_guid
            else:
                # 通常 item → 親フォルダ
                guid = obj.parent_guid

    # admin フォルダを探す
    admin_folder = (
        db.query(model_object.Object)
        .filter(
            model_object.Object.parent_guid == guid,
            model_object.Object.subtype == "admin"
        )
        .first()
    )

    if not admin_folder:
        return False

    admin_guid = admin_folder.guid

    # admin フォルダ内に user が存在するか
    admin_user = (
        db.query(model_object.Object)
        .filter(
            model_object.Object.parent_guid == admin_guid,
            model_object.Object.val0 == user
        )
        .first()
    )

    if not admin_user:
        return False

    return True

def get_parent_guid(db: Session, guid: str) -> str:
    obj = (
        db.query(model_object.Object.parent_guid)
        .filter(model_object.Object.guid == guid)
        .first()
    )

    if not obj:
        return "error"

    return obj.parent_guid

def is_object(db: Session, guid: str) -> bool:
    exists = (
        db.query(model_object.Object.guid)
        .filter(model_object.Object.guid == guid)
        .first()
    )

    return exists is not None

def is_admin_folder(db: Session, guid: str) -> bool:
    obj = (
        db.query(model_object.Object.type, model_object.Object.subtype)
        .filter(model_object.Object.guid == guid)
        .first()
    )

    if not obj:
        return False

    return obj.type == "folder" and obj.subtype == "admin"


def get_uuid() -> str:
    return str(uuid.uuid4())

def object_add_admin(db: Session, param: dict, user: str) -> bool:
    # 既存 admin フォルダ取得
    admin_folder = (
        db.query(model_object.Object)
        .filter(
            model_object.Object.parent_guid == param["parent_guid"],
            model_object.Object.subtype == "admin"
        )
        .first()
    )

    if not admin_folder:
        return False

    admin_guid = admin_folder.guid

    # 既存 admin 配下のユーザー一覧
    users = (
        db.query(model_object.Object.val0)
        .filter(model_object.Object.parent_guid == admin_guid)
        .all()
    )

    ul = [u.val0 for u in users]

    # 新しい admin フォルダ作成
    new_admin_guid = get_uuid()

    new_admin = model_object.Object(
        guid=new_admin_guid,
        parent_guid=param["guid"],
        enable="enabled",
        created_by=user,
        type="folder",
        subtype="admin",
    )

    db.add(new_admin)

    # ユーザーをコピー
    for u in ul:
        g = get_uuid()
        item = model_object.Object(
            guid=g,
            parent_guid=new_admin_guid,
            enable="enabled",
            created_by=user,
            type="item",
            subtype="user",
            val0=u,
        )
        db.add(item)

    db.commit()
    return True

def object_add(db: Session, param: dict, user: str) -> bool:
    # admin subtype は作成不可
    if param["subtype"] == "admin":
        return False

    # 親に対する admin 権限チェック
    if not is_admin(db, param["parent_guid"], user):
        return False

    # 親オブジェクトが存在するか
    if not is_object(db, param["parent_guid"]):
        return False

    # 既に同じ guid が存在していないか
    if is_object(db, param["guid"]):
        return False

    # admin フォルダ配下に folder を作るのは禁止
    if is_admin_folder(db, param["parent_guid"]) and param["type"] == "folder":
        return False

    # オブジェクト作成
    obj = model_object.Object(
        guid=param["guid"],
        parent_guid=param["parent_guid"],
        enable="enabled",
        created_by=user,
        type=param["type"],
        subtype=param["subtype"],
    )

    db.add(obj)

    # フォルダ作成時は admin フォルダも自動生成
    if param["type"] == "folder":
        if not object_add_admin(db, param, user):
            db.rollback()
            return False

    db.commit()
    return True


def num_of_child(db: Session, guid: str) -> int:
    count = (
        db.query(func.count(model_object.Object.guid))
        .filter(model_object.Object.parent_guid == guid)
        .scalar()
    )
    return count or 0


def get_admin(db: Session, guid: str) -> str:
    admin = (
        db.query(model_object.Object.guid)
        .filter(
            model_object.Object.parent_guid == guid,
            model_object.Object.subtype == "admin"
        )
        .first()
    )

    if not admin:
        return "error"

    return admin.guid
from typing import Dict

def object_delete(db: Session, param: dict, user: str) -> bool:
    # ルートは削除不可
    if param["guid"] == "00000000000000000000000000000000":
        return False

    parent_guid = get_parent_guid(db, param["guid"])

    # 権限チェック
    if not is_admin(db, parent_guid, user):
        return False

    # オブジェクト存在チェック
    if not is_object(db, param["guid"]):
        return False

    # 子が2つ以上あれば削除不可
    if num_of_child(db, param["guid"]) > 1:
        return False

    # admin フォルダ取得
    admin_guid = get_admin(db, param["guid"])

    # 削除処理
    db.query(model_object.Object).filter(model_object.Object.guid == param["guid"]).delete()

    if admin_guid != "error":
        db.query(model_object.Object).filter(model_object.Object.parent_guid == admin_guid).delete()
        db.query(model_object.Object).filter(model_object.Object.guid == admin_guid).delete()

    db.commit()
    return True

from sqlalchemy.orm import Session
from typing import Dict

def object_update(db: Session, param: dict, user: str) -> bool:
    guid = param["guid"]

    # 権限チェック
    if not is_admin(db, guid, user):
        return False

    # オブジェクト存在チェック
    if not is_object(db, guid):
        return False

    # 更新対象カラムを動的に構築
    update_fields = {}

    if "enable" in param:
        update_fields["enable"] = param["enable"]
    if "role" in param:
        update_fields["role"] = param["role"]
    if "name" in param:
        update_fields["name"] = param["name"]
    if "memo" in param:
        update_fields["memo"] = param["memo"]
    if "val0" in param:
        update_fields["val0"] = param["val0"]
    if "val1" in param:
        update_fields["val1"] = param["val1"]
    if "val2" in param:
        update_fields["val2"] = param["val2"]
    if "val3" in param:
        update_fields["val3"] = param["val3"]

    # 更新するものがなければ成功扱い（C++版と同じ挙動）
    if not update_fields:
        return True

    # UPDATE 実行
    db.query(model_object.Object)\
      .filter(model_object.Object.guid == guid)\
      .update(update_fields)

    db.commit()
    return True

# create_temp_session で作られた一時ユーザ（user.auth_type == "temp"）は
# 読み込み系の API しか呼べない。add / update / delete / changecompany /
# create_temp_session / kv_set / kv_delete は拒否する。
USER_AUTH_TYPE_TEMP = "temp"


def is_temp_user(suser) -> bool:
    return suser is not None and suser.auth_type == USER_AUTH_TYPE_TEMP


# guid の object がフォルダとして存在するか（company フォルダの存在チェック用）
def is_folder(db: Session, guid: str) -> bool:
    if not guid:
        return False
    obj = (
        db.query(model_object.Object.type)
        .filter(model_object.Object.guid == guid)
        .first()
    )
    if not obj:
        return False
    return obj.type == "folder"


# admin フォルダの中に val0 == user のアイテムがあるか
def is_user_in_admin_folder(db: Session, admin_guid: str, user: str) -> bool:
    exists = (
        db.query(model_object.Object.guid)
        .filter(
            model_object.Object.parent_guid == admin_guid,
            model_object.Object.val0 == user,
        )
        .first()
    )
    return exists is not None


#
# company フォルダ直下の key,value ストア
#   type = "item", subtype = "kv", name = key, val0 = value
#

KV_SUBTYPE = "kv"


# 呼び出し元のセッションから company フォルダを解決し、権限も確認する。
# company フォルダが無い / 呼び出し元がその管理者でない場合は "" を返す。
def get_kv_folder(db: Session, suser) -> str:
    if suser is None:
        return ""
    company = suser.company
    if not company:
        return ""
    if not is_folder(db, company):
        return ""
    if not is_admin(db, company, suser.user):
        return ""
    return company


def get_kv(db: Session, company: str, key: str):
    return (
        db.query(model_object.Object)
        .filter(
            model_object.Object.parent_guid == company,
            model_object.Object.subtype == KV_SUBTYPE,
            model_object.Object.name == key,
        )
        .first()
    )


def kv_set(db: Session, company: str, key: str, value: str, user: str) -> bool:
    if not key:
        return False
    r = get_kv(db, company, key)
    if r is None:
        db.add(
            model_object.Object(
                guid=get_uuid(),
                parent_guid=company,
                enable="enabled",
                type="item",
                subtype=KV_SUBTYPE,
                name=key,
                val0=value,
                created_by=user,
                updated_by=user,
            )
        )
    else:
        r.val0 = value
        r.updated_by = user
    db.commit()
    return True


def kv_delete(db: Session, company: str, key: str) -> bool:
    if not key:
        return False
    r = get_kv(db, company, key)
    if r is None:
        return False
    db.delete(r)
    db.commit()
    return True


def get_kv_list_count(db: Session, company: str) -> int:
    count = (
        db.query(func.count(model_object.Object.guid))
        .filter(
            model_object.Object.parent_guid == company,
            model_object.Object.subtype == KV_SUBTYPE,
        )
        .scalar()
    )
    return count or 0


KV_PROPS = ["key", "size", "created_by", "updated_by", "created_at", "updated_at"]


def get_kv_list(db: Session, company: str, skip: int = 0, limit: int = 100) -> list:
    rows = (
        db.query(model_object.Object)
        .filter(
            model_object.Object.parent_guid == company,
            model_object.Object.subtype == KV_SUBTYPE,
        )
        .offset(skip)
        .limit(limit)
        .all()
    )
    ret = []
    for o in rows:
        # 値そのものは返さずサイズ（バイト数）だけ返す。画像データの JSON を
        # 入れると Lambda のレスポンス上限（約6MB）に当たるため。
        # 中身が必要なときは kv_get を使う。
        v = o.val0 or ""
        ret.append({
            "key": o.name,
            "size": len(v.encode("utf-8")),
            "created_by": o.created_by,
            "updated_by": o.updated_by,
            "created_at": o.created_at,
            "updated_at": o.updated_at,
        })
    return ret


def get_kv_list_columns() -> list:
    return [{"field": s, "title": s} for s in KV_PROPS]


# key,value ストアの API 本体。
# いずれも呼び出し元が自分の company フォルダの管理者であることを要求する。
def object_kv_set(db: Session, skey: str, param: dict) -> dict:
    res = {"status": "fail"}
    try:
        key = param.get("key", "")
        value = param.get("value", "")
        if not key:
            return res
        suser = get_user_from_session(db, skey)
        if is_temp_user(suser):
            return res
        company = get_kv_folder(db, suser)
        if not company:
            return res
        if not kv_set(db, company, key, value, suser.user):
            return res
        res["status"] = "success"
        res["key"] = key
        res["value"] = value
    except:
        pass
    return res


# remove props.api_key from a camplan floor plan JSON (cameras and sensors).
# anything that is not a camplan plan is returned unchanged; a value that
# mentions api_key but cannot be parsed comes back empty (fail closed).
# same as strip_api_keys() in testsv_api_object.h
def strip_api_keys(value):
    if not value or "api_key" not in value:
        return value
    try:
        doc = json.loads(value)
    except Exception:
        return ""
    if not isinstance(doc, dict) or doc.get("app") != "camplan":
        return value
    for name in ("cameras", "sensors"):
        for it in doc.get(name) or []:
            if isinstance(it, dict) and isinstance(it.get("props"), dict):
                it["props"].pop("api_key", None)
    return json.dumps(doc, ensure_ascii=False, separators=(",", ":"))


def object_kv_get(db: Session, skey: str, param: dict) -> dict:
    res = {"status": "fail"}
    try:
        key = param.get("key", "")
        if not key:
            return res
        suser = get_user_from_session(db, skey)
        company = get_kv_folder(db, suser)
        if not company:
            return res
        r = get_kv(db, company, key)
        if r is None:
            return res
        res["status"] = "success"
        res["key"] = key
        # temp user (shared URL): never hand out stored API keys.
        res["value"] = strip_api_keys(r.val0) if is_temp_user(suser) else r.val0
    except:
        pass
    return res


def object_kv_delete(db: Session, skey: str, param: dict) -> dict:
    res = {"status": "fail"}
    try:
        key = param.get("key", "")
        if not key:
            return res
        suser = get_user_from_session(db, skey)
        if is_temp_user(suser):
            return res
        company = get_kv_folder(db, suser)
        if not company:
            return res
        if not kv_delete(db, company, key):
            return res
        res["status"] = "success"
        res["key"] = key
    except:
        pass
    return res


def object_kv_list(db: Session, skey: str, param: dict, skip: int = 0, limit: int = 100) -> dict:
    res = {"status": "fail"}
    try:
        if limit > 100:
            limit = 100
        company = get_kv_folder(db, get_user_from_session(db, skey))
        if not company:
            return res
        res["kv_list"] = get_kv_list(db, company, skip, limit)
        res["columns"] = get_kv_list_columns()
        res["total_count"] = get_kv_list_count(db, company)
        res["status"] = "success"
    except:
        pass
    return res


# 指定ユーザが呼び出し元と同じ company フォルダにアクセスできる状態を作り、
# そのユーザの一時セッション（24時間）を発行して返す。
#
#   1. 呼び出し元のセッションから company を取得
#   2. company と同じ guid のフォルダ object があること
#   3. 呼び出し元がその company フォルダの管理者であること（is_admin）
#   4. company フォルダ配下の admin フォルダがあること
#   5. 対象ユーザが user テーブルに無ければ同じ company で作成する。
#      既にある場合は company が一致しなければエラー。
#      また admin / super のセッションは発行しない（権限昇格の防止）
#   6. admin フォルダに対象ユーザのアイテムが無ければ追加する
#   7. 一時セッションを発行して access_token として返す
#
# 出力は login API と同じ {"status":"success","access_token":"..."}。
def object_create_temp_session(db: Session, skey: str, param: dict) -> dict:
    res = {"status": "fail"}
    try:
        us = param.get("user", "")
        if not us:
            return res

        # 1. 呼び出し元のセッション
        suser = get_user_from_session(db, skey)
        if suser is None:
            return res
        if is_temp_user(suser):
            return res
        caller = suser.user
        company = suser.company
        if not company:
            return res

        # 2. company フォルダの存在チェック
        if not is_folder(db, company):
            return res

        # 3. 呼び出し元がその company フォルダの管理者であること
        if not is_admin(db, company, caller):
            return res

        # 4. admin フォルダ
        admin_guid = get_admin(db, company)
        if admin_guid == "error":
            return res

        # 5. 対象ユーザ
        tuser = db.query(model_user.User).filter(model_user.User.user == us).first()
        if tuser is None:
            tuser = model_user.User(
                user=us,
                password="##########",
                type="user",
                enable="enabled",
                company=company,
                auth_type=USER_AUTH_TYPE_TEMP,
                created_by=caller,
                updated_by=caller,
            )
            db.add(tuser)
            db.commit()
        else:
            if tuser.company != company:
                return res
            if tuser.type == "super" or tuser.type == "admin":
                return res
            if tuser.enable != "enabled":
                return res

        # 6. admin フォルダに対象ユーザを追加（既にあれば何もしない）
        if not is_user_in_admin_folder(db, admin_guid, us):
            db.add(
                model_object.Object(
                    guid=get_uuid(),
                    parent_guid=admin_guid,
                    enable="enabled",
                    type="item",
                    subtype="user",
                    val0=us,
                    created_by=caller,
                )
            )
            db.commit()

        # 7. 一時セッションを発行
        token = create_user_temp_session(db, us)
        if not token:
            return res

        res["status"] = "success"
        res["access_token"] = token
    except:
        pass
    return res


def object_changecompany(db: Session, param: dict, user: str) -> bool:
    user=param["user"];
    company=param["guid"];
    count=db.query(model_user.User).filter(model_user.User.user==user).count()
    if count==0:
        new_admin = model_user.User(
        user=user,
        enable="enabled",
        type="user",
        password="##########",
        company=company,
        )
        db.add(new_admin)
        db.commit()
    else:
        update_fields = {}
        update_fields["company"] = company
        db.query(model_user.User)\
          .filter(model_user.User.user == user)\
          .update(update_fields)
        db.commit()
    return True
#
#
#
@router.post("/object/v0/xxxxx")
async def api_object_xxxxx(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res={}

    return res

@router.post("/object/v0/hello")
async def api_object_hello(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res={}
    res["hello"]="hello_python_object_api"
    res["status"]="success"
    return res


@router.post("/object/v0/listall")
async def api_object_listall(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    skip, limit = get_skip_limit(body)
    res = object_listall(db, extract_bearer_token(authorization), body,skip, limit)
    return res

@router.post("/object/v0/list")
async def api_object_list(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    skip, limit = get_skip_limit(body)
    res = object_list(db, extract_bearer_token(authorization), body,skip, limit)
    return res

@router.post("/object/v0/add")
async def api_object_add(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = {"status":"fail"}
    try:
        user = get_user_from_session(db,extract_bearer_token(authorization))
        if is_temp_user(user):
            return res
        if object_add(db,body,user.user):
            res = {"status":"success"}
    except:
        pass
    return res

@router.post("/object/v0/delete")
async def api_object_delete(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = {"status":"fail"}
    if True:
    #try:
        user = get_user_from_session(db,extract_bearer_token(authorization))
        if is_temp_user(user):
            return res
        if object_delete(db,body,user.user):
            res = {"status":"success"}
    #except:
    #    pass
    return res

@router.post("/object/v0/update")
async def api_object_update(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = {"status":"fail"}
    #if True:
    try:
        user = get_user_from_session(db,extract_bearer_token(authorization))
        if is_temp_user(user):
            return res
        if object_update(db,body,user.user):
            res = {"status":"success"}
    except:
        pass
    return res

@router.post("/object/v0/create_temp_session")
async def api_object_create_temp_session(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    res = object_create_temp_session(db, extract_bearer_token(authorization), body)
    return res


@router.post("/object/v0/kv_set")
async def api_object_kv_set(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    return object_kv_set(db, extract_bearer_token(authorization), body)


@router.post("/object/v0/kv_get")
async def api_object_kv_get(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    return object_kv_get(db, extract_bearer_token(authorization), body)


@router.post("/object/v0/kv_delete")
async def api_object_kv_delete(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    return object_kv_delete(db, extract_bearer_token(authorization), body)


@router.post("/object/v0/kv_list")
async def api_object_kv_list(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    body = {}
    try:
        body = await request.json()
    except:
        pass
    skip, limit = get_skip_limit(body)
    return object_kv_list(db, extract_bearer_token(authorization), body, skip, limit)


@router.post("/object/v0/changecompany")
async def api_object_chagecompany(request: Request,
    authorization: str = Header(None),
    db: Session = Depends(get_db),
    ):
    try:
        body = await request.json()
    except:
        pass
    res = {"status":"fail"}
    try:
        user = get_user_from_session(db,extract_bearer_token(authorization))
        if user.type != "super":
            return res
        if is_temp_user(user):
            return res
        if object_changecompany(db,body,user.user):
            res = {"status":"success"}
    except:
        pass
    return res


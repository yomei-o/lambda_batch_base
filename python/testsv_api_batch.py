"""大きなファイルのアップロードと解析ジョブ（AWS Batch）。C++ 版は cpp/main/testsv_api_batch.h（説明もそちら）。

両方とも同じ API・同じ fail message・同じ DATA_ROOT の置き方。片方だけ直さないこと。
ファイルとジョブは会社（user.company が指す object の folder/company）ごとに共有する。
"""
import json
import os
import re
import shlex
import subprocess
import sys
import time

from fastapi import APIRouter, Request
from fastapi.responses import FileResponse, JSONResponse, PlainTextResponse, Response

import app_common as app
import aws_client as awsc
import model_batch
import model_object
from database import SessionLocal, engine
from testsv_api_user import get_user_from_session

router = APIRouter()

MiB = 1024 * 1024
MAX_PARTS = 10000
MAX_URLS_PER_CALL = 1000
TERMINAL = ("SUCCEEDED", "FAILED", "CANCELLED")
U = model_batch.Upload
J = model_batch.Job

model_batch.Base.metadata.create_all(bind=engine, tables=[U.__table__, J.__table__])


def _add_company_column():
    """company 列が無かったころの表には足す（C++ 版と同じ）"""
    from sqlalchemy import inspect, text
    insp = inspect(engine)
    for t in ("upload", "job"):
        if "company" not in [c["name"] for c in insp.get_columns(t)]:
            with engine.begin() as conn:
                conn.execute(text("ALTER TABLE %s ADD COLUMN company TEXT" % t))


_add_company_column()


# ---- 設定 ----
def storage():
    return app.env("STORAGE", "local" if not awsc.bucket() else "s3")


def is_s3():
    return storage() == "s3"


def data_root():
    return app.env("DATA_ROOT", "data")


def runner():
    return app.env("JOB_RUNNER", "local" if not app.env("BATCH_JOB_QUEUE") else "batch")


def default_part_size():
    return max(5, int(app.env("PART_SIZE_MB", "16"))) * MiB


def url_expires():
    return int(app.env("UPLOAD_URL_EXPIRES", "21600"))


_SPEC = None


def jobs_spec():
    global _SPEC
    if _SPEC is None:
        cand = [app.env("JOBS_SPEC")] if app.env("JOBS_SPEC") else []
        cand += ["spec/jobs.json", "../spec/jobs.json"]
        for c in cand:
            j = app.read_json_file(c)
            if isinstance(j, dict) and "types" in j:
                print("batch: job types from %s" % c, file=sys.stderr)
                _SPEC = j
                break
        else:
            print("batch: spec/jobs.json not found", file=sys.stderr)
            _SPEC = {"types": {}}
    return _SPEC


def parts_dir(upload_id):
    return os.path.join(data_root(), ".parts", upload_id)


def job_dir(job_id):
    return os.path.join(data_root(), "jobs", job_id)


# ---- 行 → JSON ----
def upload_json(r):
    return {"upload_id": r.upload_id, "filename": r.filename, "user": r.user, "key": r.s3key, "size": r.size,
            "part_size": r.part_size, "status": r.status, "created_at": r.created_at, "updated_at": r.updated_at}


def job_json(r):
    try:
        params = json.loads(r.params or "{}")
    except Exception:
        params = {}
    return {"job_id": r.job_id, "upload_id": r.upload_id, "user": r.user, "type": r.type, "params": params,
            "status": r.status, "message": r.message or "", "runner_id": r.runner_id or "",
            "created_at": r.created_at, "updated_at": r.updated_at}


def fail(msg):
    return {"status": "fail", "message": msg}


class Who:
    def __init__(self):
        self.user = self.company = self.company_name = self.err = ""


def find_company(db, guid):
    """会社 = object の folder/company（admin_company.html で作るもの）。名前を返す。無ければ None"""
    if not guid:
        return None
    O = model_object.Object
    r = (db.query(O.name).filter(O.guid == guid, O.type == "folder", O.subtype == "company",
                                 O.enable == "enabled").first())
    return None if r is None else (r.name or "")


def who(db, auth, need_company=True) -> Who:
    w = Who()
    u = get_user_from_session(db, auth) if auth else None
    if u is None or not u.user:
        w.err = "not logged in"
        return w
    w.user = u.user
    name = find_company(db, u.company or "")
    if name is not None:
        w.company, w.company_name = u.company, name
    elif need_company:
        w.err = "not a member of any company"
    return w


_ID_RE = re.compile(r"^[0-9a-fA-F]{32}$")


def get_id(p, name):
    v = p.get(name) if isinstance(p, dict) else None
    return v if isinstance(v, str) and _ID_RE.match(v) else None


def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def skip_limit(p):
    skip, limit = 0, 100
    try:
        if "skip" in p:
            skip = max(0, int(p["skip"]))
        if "limit" in p:
            limit = int(p["limit"])
    except Exception:
        pass
    if limit < 1 or limit > 100:
        limit = 100
    return skip, limit


def find_upload(db, co, upload_id):
    return db.query(U).filter(U.upload_id == upload_id, U.company == co).first()


def find_job(db, co, job_id):
    return db.query(J).filter(J.job_id == job_id, J.company == co).first()


def touch(row, **kw):
    for k, v in kw.items():
        setattr(row, k, v)
    row.updated_at = app.now_str()


# ---- API ----
def api_config(db, p, auth, req):
    w = who(db, auth, False)
    if w.err:
        return fail(w.err)
    types = {}
    for name, t in jobs_spec()["types"].items():
        params = {k: {"default": v.get("default", ""), "title": v.get("title", k)}
                  for k, v in (t.get("params") or {}).items()}
        types[name] = {"title": t.get("title", name), "params": params}
    return {"status": "success", "storage": storage(), "runner": runner(),
            "part_size": default_part_size(), "user": w.user,
            "company": {"id": w.company, "name": w.company_name} if w.company else None, "types": types}


def api_upload_create(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    if not isinstance(p.get("filename"), str):
        return fail("filename is required")
    if not is_int(p.get("size")):
        return fail("size is required")
    filename, size = p["filename"], p["size"]
    if not filename or len(filename.encode("utf-8")) > 255:
        return fail("bad filename")
    if size <= 0 or size > 5 * 1024 * 1024 * MiB:
        return fail("bad size")
    ps = default_part_size()
    if (size + ps - 1) // ps > MAX_PARTS:
        ps = ((size + MAX_PARTS - 1) // MAX_PARTS + MiB - 1) // MiB * MiB
    count = (size + ps - 1) // ps
    upload_id = app.random_hex(16)
    key = "uploads/%s/%s/%s" % (co, upload_id, app.safe_filename(filename))
    if is_s3():
        mpu, err = awsc.s3_create_multipart(key)
        if not mpu:
            return fail("s3: " + err)
    else:
        os.makedirs(parts_dir(upload_id), exist_ok=True)
        mpu = "local"
    now = app.now_str()
    db.add(U(upload_id=upload_id, user=us, company=co, filename=filename, s3key=key, size=size, part_size=ps,
             mpu_id=mpu, status="uploading", created_at=now, updated_at=now))
    db.commit()
    return {"status": "success", "upload_id": upload_id, "key": key, "part_size": ps, "part_count": count}


def api_upload_urls(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    upload_id = get_id(p, "upload_id")
    if not upload_id:
        return fail("upload_id is required")
    up = find_upload(db, co, upload_id)
    if up is None:
        return fail("no such upload")
    if up.status != "uploading":
        return fail("upload is not in progress")
    count = (up.size + up.part_size - 1) // up.part_size
    parts = p.get("parts")
    if not isinstance(parts, list):
        return fail("parts is required")
    if len(parts) > MAX_URLS_PER_CALL:
        return fail("too many parts in one call")
    urls = {}
    exp = url_expires()
    for n in parts:
        if not is_int(n):
            return fail("bad part number")
        if n < 1 or n > count:
            return fail("bad part number")
        if is_s3():
            urls[str(n)] = awsc.s3_presign_part(up.s3key, up.mpu_id, n, exp)
        else:
            t = {"k": "p", "u": upload_id, "n": n, "e": int(time.time()) + exp}
            urls[str(n)] = app.base_url(req) + "/api/batch/v0/local/part?t=" + app.make_token(t)
    return {"status": "success", "urls": urls, "expires": exp}


def api_upload_complete(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    upload_id = get_id(p, "upload_id")
    if not upload_id:
        return fail("upload_id is required")
    up = find_upload(db, co, upload_id)
    if up is None:
        return fail("no such upload")
    if up.status != "uploading":
        return fail("upload is not in progress")
    count = (up.size + up.part_size - 1) // up.part_size
    if not isinstance(p.get("parts"), list):
        return fail("parts is required")
    parts = []
    for v in p["parts"]:
        if not isinstance(v, dict) or not is_int(v.get("part")) or not isinstance(v.get("etag"), str):
            return fail("bad parts")
        parts.append((v["part"], v["etag"]))
    parts.sort()
    if len(parts) != count or any(parts[i][0] != i + 1 for i in range(count)):
        return fail("parts are missing")
    if is_s3():
        ok, err = awsc.s3_complete_multipart(up.s3key, up.mpu_id, parts)
        if not ok:
            return fail("s3: " + err)
        got, err = awsc.s3_head_size(up.s3key)
        if got != up.size:
            return fail("size mismatch after upload (%d)" % got)
    else:
        d = parts_dir(upload_id)
        for n, etag in parts:
            try:
                with open(os.path.join(d, str(n)), "rb") as f:
                    data = f.read()
            except OSError:
                return fail("part %d is missing" % n)
            if etag.strip('"') != app.sha256_hex(data)[:32]:
                return fail("etag mismatch at part %d" % n)
        dst = os.path.join(data_root(), up.s3key)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        tmp = dst + ".part"
        try:
            with open(tmp, "wb") as out:
                for n, _ in parts:
                    with open(os.path.join(d, str(n)), "rb") as f:
                        while True:
                            b = f.read(1 << 20)
                            if not b:
                                break
                            out.write(b)
            if os.path.getsize(tmp) != up.size:
                os.remove(tmp)
                return fail("size mismatch after upload")
            os.replace(tmp, dst)
            import shutil
            shutil.rmtree(d, ignore_errors=True)
        except OSError:
            return fail("cannot finalize")
    touch(up, status="done")
    db.commit()
    return {"status": "success", "upload": upload_json(up)}


def api_upload_abort(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    upload_id = get_id(p, "upload_id")
    if not upload_id:
        return fail("upload_id is required")
    up = find_upload(db, co, upload_id)
    if up is None:
        return fail("no such upload")
    if up.status != "uploading":
        return fail("upload is not in progress")
    if is_s3():
        ok, err = awsc.s3_abort_multipart(up.s3key, up.mpu_id)
        if not ok:
            return fail("s3: " + err)
    else:
        import shutil
        shutil.rmtree(parts_dir(upload_id), ignore_errors=True)
    touch(up, status="aborted")
    db.commit()
    return {"status": "success"}


def api_upload_list(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    skip, limit = skip_limit(p)
    rows = (db.query(U).filter(U.company == co, U.status != "deleted").order_by(U.id.desc())
            .offset(skip).limit(limit).all())
    return {"status": "success", "uploads": [upload_json(r) for r in rows]}


def api_upload_delete(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    upload_id = get_id(p, "upload_id")
    if not upload_id:
        return fail("upload_id is required")
    up = find_upload(db, co, upload_id)
    if up is None or up.status == "deleted":
        return fail("no such upload")
    if up.status == "uploading":
        return fail("abort the upload first")
    if is_s3():
        ok, err = awsc.s3_delete(up.s3key)
        if not ok:
            return fail("s3: " + err)
    else:
        try:
            os.remove(os.path.join(data_root(), up.s3key))
        except OSError:
            pass
    touch(up, status="deleted")
    db.commit()
    return {"status": "success"}


def start_local_worker(job_id):
    """WORKER_CMD + --data-root DATA_ROOT --job ID を別プロセスで"""
    cmd = app.env("WORKER_CMD")
    if not cmd:
        return False, "WORKER_CMD is not set"
    args = cmd.split() + ["--data-root", os.path.abspath(data_root()), "--job", job_id]
    try:
        kw = {}
        if os.name == "nt":
            kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
        else:
            kw["start_new_session"] = True
        subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **kw)
        return True, ""
    except OSError:
        return False, "cannot start worker: " + args[0]


def api_job_submit(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    upload_id = get_id(p, "upload_id")
    if not upload_id:
        return fail("upload_id is required")
    up = find_upload(db, co, upload_id)
    if up is None or up.status != "done":
        return fail("upload is not complete")
    typ = p.get("type") if isinstance(p.get("type"), str) else ""
    types = jobs_spec()["types"]
    if not typ or typ not in types:
        return fail("unknown job type")
    decl = types[typ].get("params") or {}
    given = p.get("params") if isinstance(p.get("params"), dict) else {}
    for k in given:
        if k not in decl:
            return fail("unknown parameter: " + k)
    params = {}
    for k, d in decl.items():
        v = d.get("default", "")
        if k in given:
            g = given[k]
            if isinstance(g, str):
                v = g
            elif isinstance(g, bool):
                v = "true" if g else "false"
            elif isinstance(g, (int, float)):
                v = json.dumps(g)
            else:
                return fail("bad parameter: " + k)
        if not re.fullmatch(d.get("pattern", r"^[A-Za-z0-9._:-]{0,64}$"), v):
            return fail("bad parameter: " + k)
        params[k] = v

    job_id = app.random_hex(16)
    now = app.now_str()
    job = {"job_id": job_id, "type": typ, "params": params, "input": up.s3key, "input_size": up.size,
           "filename": up.filename, "user": us, "company": co, "created_at": now}
    if not app.write_file(os.path.join(job_dir(job_id), "job.json"),
                          json.dumps(job, ensure_ascii=False, indent=2, sort_keys=True)):
        return fail("cannot write job.json")
    row = J(job_id=job_id, user=us, company=co, upload_id=upload_id, type=typ,
            params=json.dumps(params, separators=(",", ":"), sort_keys=True), status="SUBMITTED",
            message="", runner_id="", created_at=now, updated_at=now)
    db.add(row)
    db.commit()

    r = runner()
    ok, err, runner_id = True, "", ""
    if r == "batch":
        runner_id, err = awsc.batch_submit("job-" + job_id, app.env("BATCH_JOB_QUEUE"),
                                           app.env("BATCH_JOB_DEFINITION"), {"job_id": job_id})
        ok = bool(runner_id)
    elif r == "local":
        ok, err = start_local_worker(job_id)
        runner_id = "local"
    if not ok:
        touch(row, status="FAILED", message="submit: " + err)
        db.commit()
        return fail("submit: " + err)
    row.runner_id = runner_id
    db.commit()
    return {"status": "success", "job_id": job_id, "runner_id": runner_id}


def refresh_job(db, row):
    """status.json（と Batch）を見て DB の状態を進める"""
    if row.status in TERMINAL:
        return row
    s = app.read_json_file(os.path.join(job_dir(row.job_id), "status.json"))
    nst, msg = row.status, row.message or ""
    if isinstance(s, dict) and "state" in s:
        nst = s.get("state") or nst
        msg = s.get("message", msg) or ""
    elif row.runner_id and row.runner_id != "local" and runner() == "batch":
        d, _ = awsc.batch_describe(row.runner_id)
        if isinstance(d, dict) and d.get("status") == "FAILED":
            nst, msg = "FAILED", "batch: " + (d.get("statusReason") or "")
        elif isinstance(d, dict) and d.get("status") in ("STARTING", "RUNNING"):
            nst = "STARTING"   # コンテナは動き出したが、ワーカーはまだ status.json を書いていない
    if nst != row.status or msg != (row.message or ""):
        touch(row, status=nst, message=msg)
        db.commit()
    return row


def api_job_list(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    skip, limit = skip_limit(p)
    rows = db.query(J).filter(J.company == co).order_by(J.id.desc()).offset(skip).limit(limit).all()
    return {"status": "success", "jobs": [job_json(refresh_job(db, r)) for r in rows]}


def api_job_status(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    job_id = get_id(p, "job_id")
    if not job_id:
        return fail("job_id is required")
    row = find_job(db, co, job_id)
    if row is None:
        return fail("no such job")
    row = refresh_job(db, row)
    st = app.read_json_file(os.path.join(job_dir(job_id), "status.json"))
    return {"status": "success", "job": job_json(row), "worker": st if isinstance(st, dict) else {},
            "log": app.tail_file(os.path.join(job_dir(job_id), "log.txt"), 16 * 1024)}


def api_job_cancel(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    job_id = get_id(p, "job_id")
    if not job_id:
        return fail("job_id is required")
    row = find_job(db, co, job_id)
    if row is None:
        return fail("no such job")
    if row.status in TERMINAL:
        return fail("job has already finished")
    app.write_file(os.path.join(job_dir(job_id), "cancel"), app.now_str())
    if runner() == "batch" and row.runner_id and row.runner_id != "local":
        awsc.batch_terminate(row.runner_id, "cancelled by user")
    touch(row, status="CANCELLED", message="cancelled by user")
    db.commit()
    return {"status": "success"}


def api_job_files(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    job_id = get_id(p, "job_id")
    if not job_id:
        return fail("job_id is required")
    if find_job(db, co, job_id) is None:
        return fail("no such job")
    out = os.path.join(job_dir(job_id), "out")
    files = []
    for dp, _, fns in os.walk(out):
        for fn in fns:
            full = os.path.join(dp, fn)
            try:
                files.append((os.path.relpath(full, out).replace(os.sep, "/"), os.path.getsize(full)))
            except OSError:
                pass
            if len(files) >= 2000:
                break
    files.sort()
    return {"status": "success", "files": [{"path": a, "size": b} for a, b in files]}


def api_job_file_url(db, p, auth, req):
    w = who(db, auth)
    if w.err:
        return fail(w.err)
    us, co = w.user, w.company
    job_id = get_id(p, "job_id")
    if not job_id:
        return fail("job_id is required")
    if find_job(db, co, job_id) is None:
        return fail("no such job")
    path = p.get("path") if isinstance(p.get("path"), str) else ""
    if not app.safe_rel_path(path):
        return fail("bad path")
    key = "jobs/%s/out/%s" % (job_id, path)
    name = path.split("/")[-1]
    exp = 3600
    if is_s3():
        # 結果はマウント先に書かれ、書き終わって約 1 分で S3 に出る
        sz, err = awsc.s3_head_size(key)
        if sz < 0:
            return fail("not yet synced to S3 (wait about a minute)" if sz == -1 else "s3: " + err)
        return {"status": "success", "url": awsc.s3_presign_get(key, exp, name), "size": sz}
    full = os.path.join(data_root(), key)
    if not os.path.isfile(full):
        return fail("no such file")
    t = {"k": "f", "f": key, "e": int(time.time()) + exp}
    return {"status": "success", "url": app.base_url(req) + "/api/batch/v0/local/file?t=" + app.make_token(t),
            "size": os.path.getsize(full)}


# ---- ルーティング ----
def _bearer(request: Request) -> str:
    h = request.headers.get("authorization", "").strip()
    if h.lower().startswith("bearer"):
        parts = h[6:].strip().split(None, 1)
        return parts[0] if parts else ""
    return ""


def _make(fn):
    async def handler(request: Request):
        try:
            p = await request.json()
            if not isinstance(p, dict):
                p = {}
        except Exception:
            p = {}
        auth = _bearer(request)

        def run():
            db = SessionLocal()
            try:
                return fn(db, p, auth, request)
            except Exception as e:
                print("batch: %s: %s" % (fn.__name__, e), file=sys.stderr)
                db.rollback()
                return {}
            finally:
                db.close()

        from starlette.concurrency import run_in_threadpool
        return await run_in_threadpool(run)
    return handler


for _name, _fn in [("config", api_config), ("upload_create", api_upload_create),
                   ("upload_urls", api_upload_urls), ("upload_complete", api_upload_complete),
                   ("upload_abort", api_upload_abort), ("upload_list", api_upload_list),
                   ("upload_delete", api_upload_delete), ("job_submit", api_job_submit),
                   ("job_list", api_job_list), ("job_status", api_job_status),
                   ("job_cancel", api_job_cancel), ("job_files", api_job_files),
                   ("job_file_url", api_job_file_url)]:
    router.add_api_route("/batch/v0/" + _name, _make(_fn), methods=["POST"])

CORS = {"Access-Control-Allow-Origin": "*", "Access-Control-Allow-Methods": "GET, PUT, POST, OPTIONS",
        "Access-Control-Allow-Headers": "Content-Type, Authorization", "Access-Control-Expose-Headers": "ETag"}


@router.put("/batch/v0/local/part")
async def local_part(request: Request):
    t = app.read_token(request.query_params.get("t", ""))
    if not isinstance(t, dict) or t.get("k") != "p":
        return PlainTextResponse("invalid or expired token", status_code=403, headers=CORS)
    d = parts_dir(str(t.get("u", "")))
    if not os.path.isdir(d):
        return PlainTextResponse("no such upload", status_code=404, headers=CORS)
    body = await request.body()
    if not app.write_file(os.path.join(d, str(int(t.get("n", 0)))), body):
        return PlainTextResponse("cannot write", status_code=500, headers=CORS)
    h = dict(CORS)
    h["ETag"] = '"%s"' % app.sha256_hex(body)[:32]
    return Response(status_code=200, headers=h)


@router.options("/batch/v0/local/part")
def local_part_options():
    return Response(status_code=200, headers=CORS)


@router.get("/batch/v0/local/file")
def local_file(request: Request):
    t = app.read_token(request.query_params.get("t", ""))
    key = t.get("f", "") if isinstance(t, dict) else ""
    if not isinstance(t, dict) or t.get("k") != "f" or not app.safe_rel_path(key):
        return PlainTextResponse("invalid or expired token", status_code=403, headers=CORS)
    full = os.path.join(data_root(), key)
    if not os.path.isfile(full):
        return PlainTextResponse("not found", status_code=404, headers=CORS)
    return FileResponse(full, media_type="application/octet-stream", filename=os.path.basename(full), headers=CORS)


print("batch: storage=%s runner=%s data_root=%s" % (storage(), runner(), data_root()), file=sys.stderr)
jobs_spec()

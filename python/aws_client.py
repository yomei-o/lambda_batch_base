"""S3（マルチパートアップロード・presigned URL）と AWS Batch を SDK なしで呼ぶ。

C++ 版は cpp/main/aws_client.h（同じ関数名・同じ戻り値）。署名は aws_sigv4.py。
環境変数: AWS_REGION, S3_BUCKET, AWS_ACCESS_KEY_ID / AWS_SECRET_ACCESS_KEY / AWS_SESSION_TOKEN,
          S3_ENDPOINT（任意。http://127.0.0.1:9000 のように書くとパス形式で MinIO などへ）
"""
import http.client
import json
import re

import aws_sigv4 as sv
from app_common import env


class HttpResult:
    def __init__(self):
        self.ok = False
        self.status = 0
        self.body = b""
        self.headers = {}
        self.error = ""


def region() -> str:
    return env("AWS_REGION", env("AWS_DEFAULT_REGION", "ap-northeast-1"))


def bucket() -> str:
    return env("S3_BUCKET")


def s3_endpoint():
    """(scheme, host, path_prefix)"""
    ep = env("S3_ENDPOINT")
    if not ep:
        return "https", "%s.s3.%s.amazonaws.com" % (bucket(), region()), ""
    scheme, _, host = ep.partition("://") if "://" in ep else ("https", "", ep)
    return scheme, host.rstrip("/"), "/" + bucket()


def send(scheme, host, method, path_query, headers, body=b"") -> HttpResult:
    r = HttpResult()
    hs = {k: v for k, v in headers.items() if k.lower() != "host"}
    try:
        conn_cls = http.client.HTTPSConnection if scheme == "https" else http.client.HTTPConnection
        conn = conn_cls(host, timeout=30)
        conn.request(method, path_query, body=body if body else None, headers=hs)
        resp = conn.getresponse()
        r.body = resp.read()
        r.status = resp.status
        r.headers = {k.lower(): v for k, v in resp.getheaders()}
        r.ok = True
        conn.close()
    except Exception as e:
        r.error = "connection failed: %s" % e
    return r


def s3_path(key: str) -> str:
    return s3_endpoint()[2] + "/" + sv.uri_encode(key, False)


def s3_call(method, key, query, body=b"", headers=None) -> HttpResult:
    scheme, host, _ = s3_endpoint()
    path = s3_path(key)
    creds = sv.Credentials.from_env()
    if not creds.valid():
        r = HttpResult()
        r.error = "AWS credentials are not set"
        return r
    if isinstance(body, str):
        body = body.encode("utf-8")
    h = sv.sign_headers(method, host, path, query, headers or {}, body, region(), "s3", creds)
    q = sv.canonical_query(query)
    return send(scheme, host, method, path + ("?" + q if q else ""), h, body)


def xml_value(xml, tag: str) -> str:
    if isinstance(xml, bytes):
        xml = xml.decode("utf-8", "replace")
    m = re.search("<%s>(.*?)</%s>" % (tag, tag), xml, re.S)
    return m.group(1) if m else ""


def s3_error(r: HttpResult) -> str:
    if not r.ok:
        return r.error
    code = xml_value(r.body, "Code")
    return "S3 HTTP %d%s" % (r.status, (" " + code) if code else "")


def s3_create_multipart(key: str):
    """(UploadId, err)"""
    r = s3_call("POST", key, [("uploads", "")], b"", {"Content-Type": "application/octet-stream"})
    if not r.ok or r.status != 200:
        return "", s3_error(r)
    uid = xml_value(r.body, "UploadId")
    return uid, ("" if uid else "no UploadId in response")


def s3_presign(method, key, query, expires: int) -> str:
    scheme, host, _ = s3_endpoint()
    return sv.presign_url(method, host, s3_path(key), query, region(), "s3", sv.Credentials.from_env(),
                          expires, None, scheme)


def s3_presign_part(key, upload_id, part: int, expires: int) -> str:
    return s3_presign("PUT", key, [("partNumber", str(part)), ("uploadId", upload_id)], expires)


def s3_presign_get(key, expires: int, download_name: str = "") -> str:
    q = []
    if download_name:
        q.append(("response-content-disposition", 'attachment; filename="%s"' % download_name))
    return s3_presign("GET", key, q, expires)


def s3_complete_multipart(key, upload_id, parts):
    """parts: [(番号, ETag)]（番号順）→ (ok, err)"""
    xml = "<CompleteMultipartUpload>"
    for n, etag in parts:
        if not etag.startswith('"'):
            etag = '"%s"' % etag
        xml += "<Part><PartNumber>%d</PartNumber><ETag>%s</ETag></Part>" % (n, etag)
    xml += "</CompleteMultipartUpload>"
    r = s3_call("POST", key, [("uploadId", upload_id)], xml, {"Content-Type": "application/xml"})
    if not r.ok or r.status != 200 or b"<Error>" in r.body:   # 200 でも本文が <Error> のことがある
        return False, s3_error(r)
    return True, ""


def s3_abort_multipart(key, upload_id):
    r = s3_call("DELETE", key, [("uploadId", upload_id)])
    if not r.ok or r.status not in (204, 404):
        return False, s3_error(r)
    return True, ""


def s3_head_size(key):
    """(サイズ, err)。無ければ -1、失敗は -2"""
    r = s3_call("HEAD", key, [])
    if not r.ok:
        return -2, r.error
    if r.status == 404:
        return -1, ""
    if r.status != 200:
        return -2, s3_error(r)
    try:
        return int(r.headers.get("content-length", "")), ""
    except ValueError:
        return -2, "no content-length"


def s3_delete(key):
    r = s3_call("DELETE", key, [])
    if not r.ok or r.status not in (200, 204):
        return False, s3_error(r)
    return True, ""


# ---- AWS Batch（REST + JSON） ----

def batch_call(path: str, body: dict) -> HttpResult:
    host = env("BATCH_ENDPOINT_HOST", "batch.%s.amazonaws.com" % region())
    # nlohmann::json の dump() と同じ並び（キー順）・区切りにしておく
    b = json.dumps(body, separators=(",", ":"), sort_keys=True, ensure_ascii=False).encode("utf-8")
    creds = sv.Credentials.from_env()
    if not creds.valid():
        r = HttpResult()
        r.error = "AWS credentials are not set"
        return r
    h = sv.sign_headers("POST", host, path, [], {"Content-Type": "application/json"}, b, region(), "batch", creds)
    return send("https", host, "POST", path, h, b)


def batch_error(r: HttpResult) -> str:
    if not r.ok:
        return r.error
    try:
        j = json.loads(r.body)
        return "Batch HTTP %d %s" % (r.status, j.get("message", j.get("Message", "")))
    except Exception:
        return "Batch HTTP %d" % r.status


def batch_submit(name, queue, definition, parameters):
    """(jobId, err)"""
    r = batch_call("/v1/submitjob", {"jobName": name, "jobQueue": queue, "jobDefinition": definition,
                                     "parameters": parameters})
    if not r.ok or r.status != 200:
        return "", batch_error(r)
    try:
        return json.loads(r.body).get("jobId", ""), ""
    except Exception:
        return "", "bad SubmitJob response"


def batch_describe(job_id):
    """({status, statusReason} or None, err)"""
    r = batch_call("/v1/describejobs", {"jobs": [job_id]})
    if not r.ok or r.status != 200:
        return None, batch_error(r)
    try:
        for x in json.loads(r.body).get("jobs", []):
            return {"status": x.get("status", ""), "statusReason": x.get("statusReason", "")}, ""
    except Exception:
        pass
    return None, ""


def batch_terminate(job_id, reason):
    r = batch_call("/v1/terminatejob", {"jobId": job_id, "reason": reason})
    if not r.ok or r.status != 200:
        return False, batch_error(r)
    return True, ""

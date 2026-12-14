"""AWS Signature Version 4（依存なし）

boto3 を使わずに、S3 の presigned URL・マルチパートアップロードと AWS Batch の
SubmitJob を呼ぶための最小限の署名。C++ 版は cpp/main/aws_sigv4.h で、
同じ入力から同じ署名になる（tests/test_sigv4.py で確かめている）。

資格情報は環境変数から取る（Lambda / Batch の実行ロールが自動で入れるもの）:
    AWS_ACCESS_KEY_ID / AWS_SECRET_ACCESS_KEY / AWS_SESSION_TOKEN / AWS_REGION
"""
import datetime
import hashlib
import hmac
import os
import urllib.parse

UNRESERVED = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~"


def uri_encode(s: str, encode_slash: bool = True) -> str:
    out = []
    for b in s.encode("utf-8"):
        c = chr(b)
        if c in UNRESERVED or (c == "/" and not encode_slash):
            out.append(c)
        else:
            out.append("%%%02X" % b)
    return "".join(out)


def sha256_hex(data) -> str:
    if isinstance(data, str):
        data = data.encode("utf-8")
    return hashlib.sha256(data).hexdigest()


def hmac_sha256(key: bytes, msg: str) -> bytes:
    return hmac.new(key, msg.encode("utf-8"), hashlib.sha256).digest()


class Credentials:
    def __init__(self, access_key="", secret_key="", token=""):
        self.access_key = access_key
        self.secret_key = secret_key
        self.token = token

    @staticmethod
    def from_env():
        return Credentials(os.environ.get("AWS_ACCESS_KEY_ID", ""),
                           os.environ.get("AWS_SECRET_ACCESS_KEY", ""),
                           os.environ.get("AWS_SESSION_TOKEN", ""))

    def valid(self) -> bool:
        return bool(self.access_key and self.secret_key)


def amz_now() -> str:
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def canonical_query(query) -> str:
    """query: [(k, v), ...]。キーで並べて、両方とも URI エンコードする"""
    items = sorted((uri_encode(k), uri_encode(v)) for k, v in query)
    return "&".join("%s=%s" % kv for kv in items)


def signing_key(secret: str, date: str, region: str, service: str) -> bytes:
    k = hmac_sha256(("AWS4" + secret).encode("utf-8"), date)
    k = hmac_sha256(k, region)
    k = hmac_sha256(k, service)
    return hmac_sha256(k, "aws4_request")


def _canonical(method, path, query, headers, payload_hash):
    """headers: {name: value}（小文字にして並べる）→ (canonical_request, signed_headers)"""
    h = {}
    for k, v in headers.items():
        h[k.lower().strip()] = " ".join(str(v).strip().split())
    names = sorted(h)
    canon_headers = "".join("%s:%s\n" % (n, h[n]) for n in names)
    signed = ";".join(names)
    req = "\n".join([method, path, canonical_query(query), canon_headers, signed, payload_hash])
    return req, signed


def sign_headers(method, host, path, query, headers, payload: bytes, region, service,
                 creds: Credentials, amz_date: str = None) -> dict:
    """ヘッダ方式の署名。送るべきヘッダ（Authorization 等を足したもの）を返す。
    path はエンコード済みの値を渡す（S3 は 1 回、その他は uri_encode(path, False) 済み）"""
    amz_date = amz_date or amz_now()
    date = amz_date[:8]
    payload_hash = sha256_hex(payload or b"")
    hs = dict(headers)
    hs["host"] = host
    hs["x-amz-date"] = amz_date
    if service == "s3":
        hs["x-amz-content-sha256"] = payload_hash
    if creds.token:
        hs["x-amz-security-token"] = creds.token
    creq, signed = _canonical(method, path, query, hs, payload_hash)
    scope = "%s/%s/%s/aws4_request" % (date, region, service)
    sts = "\n".join(["AWS4-HMAC-SHA256", amz_date, scope, sha256_hex(creq)])
    sig = hmac.new(signing_key(creds.secret_key, date, region, service),
                   sts.encode("utf-8"), hashlib.sha256).hexdigest()
    hs["Authorization"] = ("AWS4-HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s"
                           % (creds.access_key, scope, signed, sig))
    return hs


def presign_url(method, host, path, query, region, service, creds: Credentials,
                expires: int, amz_date: str = None, scheme: str = "https") -> str:
    """クエリ方式の署名（presigned URL）。ペイロードは UNSIGNED-PAYLOAD"""
    amz_date = amz_date or amz_now()
    date = amz_date[:8]
    scope = "%s/%s/%s/aws4_request" % (date, region, service)
    q = list(query) + [
        ("X-Amz-Algorithm", "AWS4-HMAC-SHA256"),
        ("X-Amz-Credential", "%s/%s" % (creds.access_key, scope)),
        ("X-Amz-Date", amz_date),
        ("X-Amz-Expires", str(int(expires))),
        ("X-Amz-SignedHeaders", "host"),
    ]
    if creds.token:
        q.append(("X-Amz-Security-Token", creds.token))
    creq, _ = _canonical(method, path, q, {"host": host}, "UNSIGNED-PAYLOAD")
    sts = "\n".join(["AWS4-HMAC-SHA256", amz_date, scope, sha256_hex(creq)])
    sig = hmac.new(signing_key(creds.secret_key, date, region, service),
                   sts.encode("utf-8"), hashlib.sha256).hexdigest()
    q.append(("X-Amz-Signature", sig))
    return "%s://%s%s?%s" % (scheme, host, path, canonical_query(q))

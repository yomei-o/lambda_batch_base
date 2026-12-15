"""両 API（auth / batch）で使う小物。C++ 版は cpp/main/app_common.h"""
import base64
import datetime
import hashlib
import hmac
import json
import os
import re
import secrets
import sys
import time


def env(name: str, default: str = "") -> str:
    return os.environ.get(name) or default


def utc_str(t: float) -> str:
    return datetime.datetime.fromtimestamp(int(t), datetime.timezone.utc).strftime("%Y-%m-%d %H:%M:%S")


def now_str() -> str:
    return utc_str(time.time())


def random_hex(nbytes: int = 16) -> str:
    return secrets.token_hex(nbytes)


def sha256_hex(data) -> str:
    if isinstance(data, str):
        data = data.encode("utf-8")
    return hashlib.sha256(data).hexdigest()


_SECRET = None


def app_secret() -> str:
    global _SECRET
    if _SECRET is None:
        _SECRET = env("APP_SECRET")
        if not _SECRET:
            _SECRET = random_hex(32)   # 未設定ならプロセスごと（ローカル用）
            print("APP_SECRET is not set; using a random key for this process", file=sys.stderr)
    return _SECRET


def _b64url(b: bytes) -> str:
    return base64.urlsafe_b64encode(b).decode("ascii").rstrip("=")


def _unb64url(s: str) -> bytes:
    return base64.urlsafe_b64decode(s + "=" * (-len(s) % 4))


def _dump(obj) -> str:
    # nlohmann::json の dump() と同じ形（キー順・区切り）にしておく。署名の対象になるので
    return json.dumps(obj, separators=(",", ":"), sort_keys=True, ensure_ascii=False)


def make_token(payload: dict) -> str:
    """base64url(payload) + "." + hex(HMAC-SHA256(secret, payload))"""
    p = _dump(payload).encode("utf-8")
    return _b64url(p) + "." + hmac.new(app_secret().encode("utf-8"), p, hashlib.sha256).hexdigest()


def read_token(tok: str):
    """署名と期限（"e"）を確かめて中身を返す。だめなら None"""
    try:
        a, sig = tok.split(".", 1)
        p = _unb64url(a)
        good = hmac.new(app_secret().encode("utf-8"), p, hashlib.sha256).hexdigest()
        if not hmac.compare_digest(good, sig):
            return None
        j = json.loads(p.decode("utf-8"))
        if not isinstance(j, dict) or int(j.get("e", 0)) < int(time.time()):
            return None
        return j
    except Exception:
        return None


def write_file(path: str, data) -> bool:
    """いったん別名で書いてから置き換える"""
    if isinstance(data, str):
        data = data.encode("utf-8")
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + ".tmp" + random_hex(4)
        with open(tmp, "wb") as f:
            f.write(data)
    except OSError:
        return False
    for _ in range(100):   # Windows では読む側が開いている瞬間に失敗するので、少し待ってやり直す
        try:
            os.replace(tmp, path)
            return True
        except OSError:
            time.sleep(0.02)
    try:
        os.remove(tmp)
    except OSError:
        pass
    return False


def read_json_file(path: str):
    try:
        with open(path, "rb") as f:
            return json.loads(f.read().decode("utf-8"))
    except Exception:
        return None


def tail_file(path: str, max_bytes: int) -> str:
    try:
        with open(path, "rb") as f:
            f.seek(0, 2)
            size = f.tell()
            f.seek(max(0, size - max_bytes))
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


_SEG_RE = re.compile(r"^[A-Za-z0-9._%+-]+$")


def safe_rel_path(p: str) -> bool:
    if not p or len(p) > 512 or p[0] in "/\\":
        return False
    for seg in p.split("/"):
        if not seg or seg in (".", "..") or not _SEG_RE.match(seg):
            return False
    return True


def safe_filename(name: str) -> str:
    base = re.split(r"[/\\]", name)[-1]
    # C++ 版はバイト単位で置き換えるので、マルチバイト文字はバイト数ぶんの "_" になる
    out = "".join(c if (c.isascii() and (c.isalnum() or c in "._-")) else "_" * len(c.encode("utf-8")) for c in base)
    out = out.lstrip(".")
    if len(out) > 100:
        out = out[-100:]
    return out or "file"


def base_url(request) -> str:
    b = env("PUBLIC_BASE_URL")
    if b:
        return b.rstrip("/")
    h = request.headers
    proto = h.get("x-forwarded-proto") or "http"
    host = h.get("x-forwarded-host") or h.get("host") or "127.0.0.1"
    return "%s://%s" % (proto, host)

"""lambda-adapter（cpp/adapter/lambda_web_adapter.cpp）のテスト。

偽の Lambda Runtime API と、受けた要求をそのまま返すエコーアプリを立て、その間に本物の
lambda-adapter を置いてイベントを流す。AWS は不要。

    python tests/test_adapter.py [--adapter build/Release/lambda-adapter.exe]
"""
import argparse
import base64
import http.server
import json
import os
import queue
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RT_PORT, APP_PORT = 18270, 18271

events = queue.Queue()
results = {}
done = threading.Condition()


class Runtime(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path != "/2018-06-01/runtime/invocation/next":
            return self._send(404, b"")
        rid, ev = events.get()
        b = ev.encode() if isinstance(ev, str) else json.dumps(ev).encode()
        self.send_response(200)
        self.send_header("Lambda-Runtime-Aws-Request-Id", rid)
        self.send_header("Lambda-Runtime-Deadline-Ms", str(int(time.time() * 1000) + 30000))
        self.send_header("Lambda-Runtime-Invoked-Function-Arn", "arn:aws:lambda:xx:000000000000:function:t")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(n)
        parts = self.path.split("/")
        rid, kind = parts[4], parts[5]
        with done:
            results[rid] = (kind, json.loads(body))
            done.notify_all()
        self._send(202, b"{}")

    def _send(self, code, b):
        self.send_response(code)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)


class Echo(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 1   # uvicorn と同じく、使われない接続はすぐ閉じる（keep-alive の使い回しで落ちないか）

    def log_message(self, *a):
        pass

    def handle_any(self):
        n = int(self.headers.get("Content-Length", "0") or 0)
        body = self.rfile.read(n) if n else b""
        if self.path.startswith("/binary"):
            out = bytes(range(256))
            ctype = "application/octet-stream"
        else:
            out = json.dumps({"method": self.command, "path": self.path,
                              "headers": {k.lower(): v for k, v in self.headers.items()},
                              "body_b64": base64.b64encode(body).decode()}, ensure_ascii=False).encode()
            ctype = "application/json; charset=utf-8"
        self.send_response(201 if self.command == "POST" else 200)
        self.send_header("Content-Type", ctype)
        self.send_header("Set-Cookie", "a=1; Path=/")
        self.send_header("Set-Cookie", "b=2; Path=/; HttpOnly")
        self.send_header("X-Multi", "x")
        self.send_header("X-Multi", "y")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(out)

    do_GET = do_POST = do_PUT = do_DELETE = do_PATCH = do_HEAD = do_OPTIONS = handle_any


def invoke(ev, timeout=10):
    rid = "req-%d" % time.monotonic_ns()
    events.put((rid, ev))
    t0 = time.time()
    with done:
        while rid not in results:
            left = timeout - (time.time() - t0)
            if left <= 0:
                raise AssertionError("no response for %s" % rid)
            done.wait(left)
        return results.pop(rid)


def body_of(resp):
    b = resp.get("body", "")
    return base64.b64decode(b) if resp.get("isBase64Encoded") else b.encode()


def echo_of(resp):
    return json.loads(body_of(resp))


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def v2(method="GET", path="/", query="", headers=None, cookies=None, body=None, b64=False):
    ev = {"version": "2.0", "rawPath": path, "rawQueryString": query,
          "headers": headers or {"host": "abc.lambda-url.ap-northeast-1.on.aws", "x-forwarded-proto": "https"},
          "requestContext": {"http": {"method": method, "path": path, "sourceIp": "203.0.113.7"},
                             "requestId": "ctx-1"},
          "isBase64Encoded": b64}
    if cookies is not None:
        ev["cookies"] = cookies
    if body is not None:
        ev["body"] = body
    return ev


TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


@test
def v2_basic():
    kind, r = invoke(v2(path="/api/x%20y/z", query="a=1&b=%E3%81%82&a=2"))
    check(kind == "response" and r["statusCode"] == 200, r)
    e = echo_of(r)
    check(e["method"] == "GET" and e["path"] == "/api/x%20y/z?a=1&b=%E3%81%82&a=2", e["path"])
    check(e["headers"]["host"] == "abc.lambda-url.ap-northeast-1.on.aws", e["headers"])
    ctx = json.loads(e["headers"]["x-amzn-request-context"])
    check(ctx["http"]["sourceIp"] == "203.0.113.7", ctx)
    lc = json.loads(e["headers"]["x-amzn-lambda-context"])
    check(lc["request_id"].startswith("req-") and lc["invoked_function_arn"].endswith(":t"), lc)
    # テキストは base64 にしない
    check(r["isBase64Encoded"] is False, r)


@test
def v2_cookies_both_ways():
    kind, r = invoke(v2(cookies=["s=abc", "t=def"], headers={"host": "h", "cookie": "ignored=1"}))
    e = echo_of(r)
    check(e["headers"]["cookie"] == "s=abc; t=def", e["headers"])
    check(sorted(r["cookies"]) == ["a=1; Path=/", "b=2; Path=/; HttpOnly"], r)
    check("set-cookie" not in r["headers"], r["headers"])
    check(r["headers"]["x-multi"] == "x, y", r["headers"])


@test
def v2_spoofed_context_is_dropped():
    h = {"host": "h", "x-amzn-request-context": '{"http":{"sourceIp":"127.0.0.1"}}',
         "X-Amzn-Lambda-Context": "fake"}
    e = echo_of(invoke(v2(headers=h))[1])
    ctx = json.loads(e["headers"]["x-amzn-request-context"])
    check(ctx["http"]["sourceIp"] == "203.0.113.7", ctx)
    check(json.loads(e["headers"]["x-amzn-lambda-context"])["request_id"].startswith("req-"), e["headers"])


@test
def v2_post_bodies():
    txt = json.dumps({"k": "日本語"})
    _, r = invoke(v2(method="POST", path="/p", body=txt, headers={"host": "h", "content-type": "application/json"}))
    e = echo_of(r)
    check(r["statusCode"] == 201 and base64.b64decode(e["body_b64"]).decode() == txt, e)
    raw = bytes(range(256)) * 3
    _, r = invoke(v2(method="PUT", path="/p", body=base64.b64encode(raw).decode(), b64=True))
    check(base64.b64decode(echo_of(r)["body_b64"]) == raw, "binary request body")


@test
def v2_binary_response():
    _, r = invoke(v2(path="/binary"))
    check(r["isBase64Encoded"] is True and body_of(r) == bytes(range(256)), r)


@test
def v2_methods():
    for m in ("DELETE", "PATCH", "OPTIONS"):
        _, r = invoke(v2(method=m, path="/m"))
        check(echo_of(r)["method"] == m, m)
    _, r = invoke(v2(method="HEAD", path="/m"))
    check(r["statusCode"] == 200 and body_of(r) == b"", r)


@test
def v1_api_gateway():
    ev = {"httpMethod": "POST", "path": "/v1/x",
          "multiValueQueryStringParameters": {"q": ["a b", "あ"], "z": ["1"]},
          "multiValueHeaders": {"Host": ["h1"], "X-Two": ["1", "2"]},
          "body": base64.b64encode(b"\x00\x01").decode(), "isBase64Encoded": True,
          "requestContext": {"identity": {"sourceIp": "198.51.100.1"}}}
    _, r = invoke(ev)
    e = echo_of(r)
    check(e["path"] == "/v1/x?q=a%20b&q=%E3%81%82&z=1", e["path"])
    check(base64.b64decode(e["body_b64"]) == b"\x00\x01", e)
    check(sorted(r["multiValueHeaders"]["set-cookie"]) == ["a=1; Path=/", "b=2; Path=/; HttpOnly"], r)
    check(r["multiValueHeaders"]["x-multi"] == ["x", "y"], r)


@test
def v1_without_request_context():
    _, r = invoke({"httpMethod": "GET", "path": "/nr", "queryStringParameters": None, "headers": None})
    e = echo_of(r)
    check(e["path"] == "/nr" and "x-amzn-request-context" not in e["headers"], e)


@test
def non_http_event_goes_to_events():
    _, r = invoke({"source": "aws.events", "detail": {"n": 1}})
    check(r["method"] == "POST" and r["path"] == "/events", r)
    check(json.loads(base64.b64decode(r["body_b64"]))["detail"]["n"] == 1, r)


@test
def app_closes_idle_connection():
    # Lambda は呼び出しの合間に止まる。その間にアプリが接続を閉じても次の呼び出しが通ること
    for i in range(3):
        _, r = invoke(v2(path="/idle%d" % i))
        check(r["statusCode"] == 200 and echo_of(r)["path"] == "/idle%d" % i, r)
        time.sleep(1.5)


@test
def malformed_events_do_not_kill_adapter():
    kind, r = invoke("this is not json")
    check(kind == "error", (kind, r))
    kind, r = invoke({"version": "2.0", "rawPath": None, "requestContext": {"http": {"method": 5}},
                      "headers": {"x": 1}, "cookies": [1, "c=1"]})
    check(kind == "response" and echo_of(r)["path"] == "/", r)
    check(echo_of(r)["headers"]["cookie"] == "c=1", r)
    # まだ生きている
    _, r = invoke(v2(path="/alive"))
    check(echo_of(r)["path"] == "/alive", r)


def main():
    ap = argparse.ArgumentParser()
    exe = "lambda-adapter.exe" if os.name == "nt" else "lambda-adapter"
    ap.add_argument("--adapter", default=os.path.join(ROOT, "build", "Release", exe))
    a = ap.parse_args()
    for port, h in ((RT_PORT, Runtime), (APP_PORT, Echo)):
        s = http.server.ThreadingHTTPServer(("127.0.0.1", port), h)
        threading.Thread(target=s.serve_forever, daemon=True).start()
    env = dict(os.environ, AWS_LAMBDA_RUNTIME_API="127.0.0.1:%d" % RT_PORT, AWS_LWA_PORT=str(APP_PORT),
               AWS_LAMBDA_FUNCTION_NAME="t")
    p = subprocess.Popen([a.adapter], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    ok = True
    try:
        for t in TESTS:
            try:
                t()
                print("PASS", t.__name__, flush=True)
            except Exception as e:
                ok = False
                print("FAIL", t.__name__, repr(e)[:600], flush=True)
            if p.poll() is not None:
                print("adapter died:", p.stdout.read().decode(errors="replace"))
                return 1
    finally:
        p.kill()
        p.wait()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

"""lambda_batch_base の API クライアント（依存なし）。C++ 版は client/lbb_client.hpp。

    c = Client("http://127.0.0.1:8000")
    c.login("root", "pw")                    # または OAuth: t, url = c.oauth_start(); ブラウザで url → c.oauth_wait(t)
    up = c.upload("movie.mp4", progress=print)
    job = c.submit(up["upload_id"], "probe")
    c.wait(job, progress=print)
    for f in c.files(job): print(f)

アップロードは presigned URL のマルチパートで、サーバ（Lambda）を通らずに S3 へ直接送る。
"""
import concurrent.futures
import json
import os
import secrets
import threading
import time
import urllib.error
import urllib.parse
import urllib.request


class ApiError(Exception):
    pass


class Client:
    def __init__(self, base_url: str, token: str = "", timeout: float = 60):
        self.base = base_url.rstrip("/")
        self.token = token
        self.timeout = timeout

    # ---- 共通 ----
    def call(self, path: str, body: dict = None, need_success: bool = True) -> dict:
        data = json.dumps(body or {}).encode("utf-8")
        req = urllib.request.Request(self.base + path, data=data, method="POST",
                                     headers={"Content-Type": "application/json"})
        if self.token:
            req.add_header("Authorization", "Bearer " + self.token)
        for i in range(3):
            try:
                with urllib.request.urlopen(req, timeout=self.timeout) as r:
                    res = json.loads(r.read().decode("utf-8") or "{}")
                break
            except urllib.error.HTTPError as e:
                # Lambda の 502/503（起動の重なりなど）は少し待ってやり直す
                if e.code not in (502, 503, 504) or i == 2:
                    raise ApiError("%s: HTTP %d %s" % (path, e.code, e.read()[:300]))
                time.sleep(1 + i)
        if need_success and res.get("status") != "success":
            raise ApiError("%s: %s" % (path, res.get("message") or res))
        return res

    def batch(self, api: str, /, **kw) -> dict:
        return self.call("/api/batch/v0/" + api, kw)

    # ---- ログイン ----
    def login(self, user: str, password: str) -> str:
        res = self.call("/api/user/v0/login", {"user": user, "password": password})
        self.token = res["access_token"]
        return self.token

    def oauth_start(self, return_path: str = ""):
        """(ticket, ブラウザで開く URL)。開いてログインしたら oauth_wait(ticket)"""
        ticket = secrets.token_hex(16)
        q = {"ticket": ticket}
        if return_path:
            q["return"] = return_path
        return ticket, self.base + "/api/auth/safie-auth?" + urllib.parse.urlencode(q)

    def oauth_poll(self, ticket: str):
        res = self.call("/api/auth/v0/ticket", {"ticket": ticket}, need_success=False)
        if res.get("status") == "success":
            self.token = res["access_token"]
            return res
        return None

    def oauth_wait(self, ticket: str, timeout: float = 300, interval: float = 2):
        t0 = time.time()
        while time.time() - t0 < timeout:
            r = self.oauth_poll(ticket)
            if r:
                return r
            time.sleep(interval)
        raise ApiError("oauth: timed out")

    # ---- アップロード ----
    @staticmethod
    def _put(url: str, data: bytes, timeout: float) -> str:
        req = urllib.request.Request(url, data=data, method="PUT")
        req.add_header("Content-Type", "application/octet-stream")
        for i in range(4):
            try:
                with urllib.request.urlopen(req, timeout=timeout) as r:
                    etag = r.headers.get("ETag") or ""
                    if not etag:
                        raise ApiError("no ETag in PUT response (CORS ExposeHeaders?)")
                    return etag
            except (urllib.error.URLError, ConnectionError, TimeoutError) as e:
                if i == 3:
                    raise ApiError("PUT failed: %s" % e)
                time.sleep(1 + i * 2)

    def upload(self, path: str, filename: str = None, progress=None, parallel: int = 4,
               cancel: threading.Event = None) -> dict:
        """ファイルを送る。progress(送ったバイト数, 全体) を呼ぶ"""
        size = os.path.getsize(path)
        cr = self.batch("upload_create", filename=filename or os.path.basename(path), size=size)
        uid, ps, count = cr["upload_id"], cr["part_size"], cr["part_count"]
        etags = {}
        done = [0]
        lock = threading.Lock()
        try:
            for start in range(1, count + 1, 100):   # URL は 100 個ずつもらう
                nums = list(range(start, min(count, start + 99) + 1))
                urls = self.batch("upload_urls", upload_id=uid, parts=nums)["urls"]

                def send(n):
                    if cancel is not None and cancel.is_set():
                        raise ApiError("cancelled")
                    with open(path, "rb") as f:
                        f.seek((n - 1) * ps)
                        data = f.read(ps)
                    etag = self._put(urls[str(n)], data, max(60, self.timeout))
                    with lock:
                        etags[n] = etag
                        done[0] += len(data)
                        if progress:
                            progress(done[0], size)

                with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, parallel)) as ex:
                    for fut in [ex.submit(send, n) for n in nums]:
                        fut.result()
            res = self.batch("upload_complete", upload_id=uid,
                             parts=[{"part": n, "etag": etags[n]} for n in sorted(etags)])
            return res["upload"]
        except BaseException:
            try:
                self.batch("upload_abort", upload_id=uid)
            except Exception:
                pass
            raise

    def uploads(self) -> list:
        return self.batch("upload_list")["uploads"]

    # ---- ジョブ ----
    def config(self) -> dict:
        return self.batch("config")

    def submit(self, upload_id: str, type_: str, params: dict = None, project_id: str = "") -> str:
        kw = {"project_id": project_id} if project_id else {}
        return self.batch("job_submit", upload_id=upload_id, type=type_, params=params or {}, **kw)["job_id"]

    def jobs(self, project_id: str = "") -> list:
        kw = {"project_id": project_id} if project_id else {}
        return self.batch("job_list", **kw)["jobs"]

    def delete_job(self, job_id: str):
        """ジョブを消す（走っていれば止める。結果と、ほかで使っていない入力のファイルも消える）"""
        return self.batch("job_delete", job_id=job_id)

    # ---- プロジェクト（kind はアプリの名前: lpr, pano3d など）----
    def projects(self, kind: str) -> list:
        return self.batch("project_list", kind=kind)["projects"]

    def create_project(self, kind: str, name: str) -> str:
        return self.batch("project_create", kind=kind, name=name)["project_id"]

    def rename_project(self, project_id: str, name: str):
        return self.batch("project_rename", project_id=project_id, name=name)

    def delete_project(self, project_id: str) -> int:
        """プロジェクトと、その中のジョブを全部消す。消したジョブの数を返す"""
        return self.batch("project_delete", project_id=project_id)["deleted_jobs"]

    def status(self, job_id: str) -> dict:
        return self.batch("job_status", job_id=job_id)

    def wait(self, job_id: str, timeout: float = 3600, interval: float = 2, progress=None) -> dict:
        t0 = time.time()
        while time.time() - t0 < timeout:
            st = self.status(job_id)
            if progress:
                progress(st)
            if st["job"]["status"] in ("SUCCEEDED", "FAILED", "CANCELLED"):
                return st
            time.sleep(interval)
        raise ApiError("job %s: timed out" % job_id)

    def cancel(self, job_id: str):
        return self.batch("job_cancel", job_id=job_id)

    def files(self, job_id: str) -> list:
        return self.batch("job_files", job_id=job_id)["files"]

    def file_url(self, job_id: str, path: str, wait: float = 180) -> str:
        """結果の URL。ワーカーが書いた結果は約 1 分で S3 に出るので、それまでは待つ"""
        t0 = time.time()
        while True:
            try:
                return self.batch("job_file_url", job_id=job_id, path=path)["url"]
            except ApiError as e:
                if "not yet synced" not in str(e) or time.time() - t0 > wait:
                    raise
                time.sleep(5)

    def download(self, job_id: str, path: str, dst: str) -> str:
        url = self.file_url(job_id, path)
        with urllib.request.urlopen(url, timeout=max(60, self.timeout)) as r, open(dst, "wb") as f:
            while True:
                b = r.read(1 << 20)
                if not b:
                    break
                f.write(b)
        return dst

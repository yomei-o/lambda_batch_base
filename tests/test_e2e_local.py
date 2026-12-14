"""ローカルの通しテスト: C++ / Python サーバ × C++ / Python ワーカーの 4 通りで
ログイン → マルチパートアップロード → probe ジョブ → 結果のダウンロード → 失敗系 → 中断・削除。

    python tests/test_e2e_local.py [--build build/Release] [--only "server=cpp"]

サーバはこのスクリプトが起動して、終わったら自分で止める（起動したプロセスだけ）。
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "client"))
from lbb_client import ApiError, Client  # noqa: E402


def wait_up(port, proc, timeout=30):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if proc.poll() is not None:
            return False
        try:
            with urllib.request.urlopen("http://127.0.0.1:%d/health" % port, timeout=2) as r:
                if r.status == 200:
                    return True
        except Exception:
            time.sleep(0.5)
    return False


def start_server(kind, worker_cmd, port, workdir, build, spec=None):
    env = dict(os.environ)
    for k in ("S3_BUCKET", "BATCH_JOB_QUEUE", "SAFIE_CLIENT_ID", "DATABASE_URL", "RDS_PROXY_HOST", "STORAGE",
              "JOB_RUNNER", "DATA_ROOT"):
        env.pop(k, None)
    env.update({"ADMIN_PASSWORD": "adminpw", "PORT": str(port), "HTML_DIR": os.path.join(ROOT, "html"),
                "JOBS_SPEC": spec or os.path.join(ROOT, "spec", "jobs.json"), "WORKER_CMD": worker_cmd,
                "PART_SIZE_MB": "5", "APP_SECRET": "test-secret", "PYTHONUTF8": "1"})
    if kind == "cpp":
        cmd = [os.path.join(build, "lambda_server.exe" if os.name == "nt" else "lambda_server")]
    else:
        cmd = [sys.executable, os.path.join(ROOT, "python", "lambda_server.py")]
    log = open(os.path.join(workdir, "server.log"), "wb")
    p = subprocess.Popen(cmd, cwd=workdir, env=env, stdout=log, stderr=subprocess.STDOUT)
    if not wait_up(port, p):
        p.kill()
        p.wait()
        raise RuntimeError("server %s did not start" % kind)
    return p


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def expect_fail(fn, want):
    try:
        fn()
    except ApiError as e:
        check(want in str(e), "want %r, got %s" % (want, e))
        return
    check(False, "should fail with %r" % want)


ROOT_GUID = "0" * 32


def make_company(root, name):
    """admin_company.html と同じ手順で会社（object の folder/company）を作る"""
    import secrets
    guid = secrets.token_hex(16)
    root.call("/api/object/v0/add", {"guid": guid, "parent_guid": ROOT_GUID, "enable": "enabled",
                                     "type": "folder", "subtype": "company"})
    root.call("/api/object/v0/update", {"guid": guid, "name": name})
    return guid


def make_user(root, base, name, company):
    root.call("/api/user/v0/add", {"user": name, "password": "pw-" + name, "type": "user", "company": company})
    c = Client(base)
    c.login(name, "pw-" + name)
    return c


def scenario(base, workdir):
    c0 = Client(base)
    expect_fail(lambda: c0.batch("upload_list"), "not logged in")
    root = Client(base)
    root.login("root", "adminpw")
    # super（root）はどの会社にも入っていない → 設定は見られるがアップロードはできない
    rc = root.config()
    check(rc["company"] is None and rc["user"] == "root", rc)
    expect_fail(lambda: root.batch("upload_create", filename="a.bin", size=1), "not a member of any company")
    expect_fail(lambda: root.batch("upload_list"), "not a member of any company")

    ca = make_company(root, "会社A")
    cb = make_company(root, "会社B")
    c = make_user(root, base, "alice", ca)       # 会社A
    bob = make_user(root, base, "bob", ca)       # 会社A
    carol = make_user(root, base, "carol", cb)   # 会社B
    nobody = make_user(root, base, "dave", "no-such-company")
    expect_fail(lambda: nobody.batch("upload_list"), "not a member of any company")

    cfg = c.config()
    check(cfg["storage"] == "local" and cfg["runner"] == "local", cfg)
    check(cfg["company"] == {"id": ca, "name": "会社A"}, cfg)
    check("probe" in cfg["types"], cfg)

    # 3 パートにまたがるファイル（パートは 5 MiB）
    data = os.urandom(12 * 1024 * 1024 + 123)
    src = os.path.join(workdir, "in.bin")
    with open(src, "wb") as f:
        f.write(data)
    seen = []
    up = c.upload(src, filename="テスト 動画.mp4", progress=lambda a, b: seen.append(a))
    check(up["status"] == "done" and up["size"] == len(data), up)
    check(up["key"].startswith("uploads/%s/%s/" % (ca, up["upload_id"])), up["key"])
    check(up["key"].endswith("/" + "_" * 16 + ".mp4") and up["user"] == "alice", up)
    check(seen and seen[-1] == len(data), seen)
    check(any(u["upload_id"] == up["upload_id"] for u in c.uploads()), "upload_list")

    # probe（中身の sha256 が合うこと）
    j = c.submit(up["upload_id"], "probe")
    st = c.wait(j, timeout=120, interval=1)
    check(st["job"]["status"] == "SUCCEEDED", st)
    files = c.files(j)
    check(len(files) == 1 and files[0]["path"] == "probe.json", files)
    dst = c.download(j, "probe.json", os.path.join(workdir, "probe.json"))
    with open(dst, encoding="utf-8") as f:
        pr = json.load(f)
    check(pr["sha256"] == hashlib.sha256(data).hexdigest() and pr["size"] == len(data), pr)

    # 同じ会社の bob は全部見られて使える、別の会社の carol には見えない
    check([u["upload_id"] for u in bob.uploads()] == [up["upload_id"]], "bob uploads")
    check([x["job_id"] for x in bob.jobs()] == [j], "bob jobs")
    check(bob.status(j)["job"]["user"] == "alice", "job user")
    check(bob.files(j)[0]["path"] == "probe.json", "bob files")
    check(bob.file_url(j, "probe.json"), "bob url")
    check(carol.uploads() == [] and carol.jobs() == [], "carol sees nothing")
    expect_fail(lambda: carol.status(j), "no such job")
    expect_fail(lambda: carol.file_url(j, "probe.json"), "no such job")
    expect_fail(lambda: carol.submit(up["upload_id"], "probe"), "upload is not complete")
    expect_fail(lambda: carol.batch("upload_delete", upload_id=up["upload_id"]), "no such upload")

    # 引数チェック
    uid = up["upload_id"]
    expect_fail(lambda: c.batch("job_submit", upload_id=uid, type="nope"), "unknown job type")
    expect_fail(lambda: c.batch("job_submit", upload_id=uid, type="frames", params={"fps": "1;rm"}),
                "bad parameter: fps")
    expect_fail(lambda: c.batch("job_submit", upload_id=uid, type="frames", params={"zzz": "1"}),
                "unknown parameter: zzz")
    expect_fail(lambda: c.file_url(j, "../job.json"), "bad path")
    expect_fail(lambda: c.cancel(j), "already finished")

    # 外部コマンド（ffmpeg）のジョブ: 入っていなければ FAILED、入っていても入力が乱数なので FAILED
    j2 = c.submit(uid, "frames")
    st2 = c.wait(j2, timeout=120, interval=1)
    check(st2["job"]["status"] == "FAILED" and "exited with" in st2["job"]["message"], st2["job"])

    # 他人のトークンでは見えない
    c2 = Client(base, token="0" * 32)
    expect_fail(lambda: c2.status(j), "not logged in")

    # 中断と削除
    cr = c.batch("upload_create", filename="x.bin", size=10)
    c.batch("upload_abort", upload_id=cr["upload_id"])
    expect_fail(lambda: c.batch("upload_abort", upload_id=cr["upload_id"]), "not in progress")
    bob.batch("upload_delete", upload_id=uid)   # 同じ会社なら他人のファイルも消せる
    check(all(u["upload_id"] != uid for u in c.uploads()), "deleted")
    expect_fail(lambda: c.submit(uid, "probe"), "upload is not complete")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=os.path.join(ROOT, "build", "Release"))
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    exe = "batch_worker.exe" if os.name == "nt" else "batch_worker"
    spec = os.path.join(ROOT, "spec", "jobs.json")
    # WORKER_CMD は空白で区切るだけ（引用符は解釈しない）ので、空白を含むパスは不可
    workers = {"cpp": "%s --spec %s" % (os.path.join(a.build, exe), spec),
               "py": "%s %s --spec %s" % (sys.executable, os.path.join(ROOT, "batch", "python", "batch_worker.py"), spec)}
    ok = True
    port = 18080
    for srv in ("cpp", "py"):
        for wk in ("cpp", "py"):
            name = "server=%s worker=%s" % (srv, wk)
            if a.only and a.only not in name:
                continue
            port += 1
            wd = tempfile.mkdtemp(prefix="lbb-e2e-")
            p = None
            try:
                p = start_server(srv, workers[wk], port, wd, a.build)
                scenario("http://127.0.0.1:%d" % port, wd)
                print("PASS", name, flush=True)
            except Exception as e:
                ok = False
                print("FAIL", name, repr(e), flush=True)
                try:
                    with open(os.path.join(wd, "server.log"), encoding="utf-8", errors="replace") as f:
                        print(f.read()[-2000:])
                except OSError:
                    pass
            finally:
                if p is not None:
                    p.kill()
                    p.wait()
                time.sleep(1)
                shutil.rmtree(wd, ignore_errors=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

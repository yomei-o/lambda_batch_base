"""解析ワーカー（Python）。C++ 版は batch/cpp/batch_worker.cpp（同じ動き・同じ status.json）。

    python batch_worker.py --data-root /mnt/data --job <job_id> [--spec spec/jobs.json]

AWS Batch ではジョブ定義の command を ["python3", "/app/batch_worker.py", "--job", "Ref::job_id"]
のようにし、S3 Files を DATA_ROOT（既定 /mnt/data）にマウントしておく。
ローカルではサーバ（JOB_RUNNER=local）が WORKER_CMD で起動する。

    DATA_ROOT/jobs/<id>/job.json     読む（サーバが書いたもの）
    DATA_ROOT/jobs/<id>/status.json  書く {state, step, steps, step_name, message, worker, ...}
    DATA_ROOT/jobs/<id>/log.txt      書く（各コマンドの出力）
    DATA_ROOT/jobs/<id>/out/         結果
    DATA_ROOT/jobs/<id>/cancel       あれば止める
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

WORKER = "python"


def now_str():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M:%S")


def write_json(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2, sort_keys=True)
    # Windows では読む側（サーバ）が開いている瞬間に置き換えが失敗するので、少し待ってやり直す
    for i in range(100):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            if i == 99:
                raise
            time.sleep(0.02)


class Job:
    def __init__(self, data_root, job_id):
        self.root = data_root
        self.id = job_id
        self.dir = os.path.join(data_root, "jobs", job_id)
        self.status = {"state": "RUNNING", "step": 0, "steps": 0, "step_name": "", "message": "",
                       "worker": WORKER, "started_at": now_str(), "updated_at": now_str()}
        self.log_path = os.path.join(self.dir, "log.txt")

    def log(self, msg):
        with open(self.log_path, "a", encoding="utf-8") as f:
            f.write("[%s] %s\n" % (now_str(), msg))

    def set(self, **kw):
        self.status.update(kw)
        self.status["updated_at"] = now_str()
        if self.status["state"] in ("SUCCEEDED", "FAILED", "CANCELLED"):
            self.status["finished_at"] = now_str()
        write_json(os.path.join(self.dir, "status.json"), self.status)

    def cancelled(self):
        return os.path.exists(os.path.join(self.dir, "cancel"))


def find_spec(given):
    here = os.path.dirname(os.path.abspath(__file__))
    for c in [given, os.environ.get("JOBS_SPEC"), "spec/jobs.json", os.path.join(here, "jobs.json"),
              os.path.join(here, "..", "..", "spec", "jobs.json"), "/app/spec/jobs.json"]:
        if c and os.path.isfile(c):
            with open(c, "rb") as f:
                return json.loads(f.read().decode("utf-8"))
    raise RuntimeError("spec/jobs.json not found")


_PH = re.compile(r"\$\{([A-Za-z0-9_]+)\}|\{([A-Za-z0-9_]+)\}")


def expand(s, values):
    """{name} は values から、${NAME} は環境変数から。無ければ例外"""
    def rep(m):
        if m.group(1):
            v = os.environ.get(m.group(1))
            if not v:
                raise RuntimeError("environment variable %s is not set" % m.group(1))
            return v
        if m.group(2) not in values:
            raise RuntimeError("unknown placeholder {%s}" % m.group(2))
        return values[m.group(2)]
    return _PH.sub(rep, s)


def detect_type(head: bytes) -> str:
    if len(head) >= 12 and head[4:8] == b"ftyp":
        return "mov" if head[8:12] == b"qt  " else "mp4"
    if head[:3] == b"\xff\xd8\xff":
        return "jpeg"
    if head[:8] == b"\x89PNG\r\n\x1a\n":
        return "png"
    if head[:4] == b"\x1a\x45\xdf\xa3":
        return "mkv"
    if head[:4] == b"RIFF" and head[8:12] == b"AVI ":
        return "avi"
    return "unknown"


def builtin_probe(job, input_path, out_dir, info):
    h = hashlib.sha256()
    size = 0
    head = b""
    with open(input_path, "rb") as f:
        while True:
            b = f.read(4 << 20)
            if not b:
                break
            if not head:
                head = b[:64]
            h.update(b)
            size += len(b)
            if job.cancelled():
                raise KeyboardInterrupt
    res = {"filename": info.get("filename", ""), "size": size, "sha256": h.hexdigest(), "type": detect_type(head)}
    write_json(os.path.join(out_dir, "probe.json"), res)
    job.log("probe: %s" % json.dumps(res, ensure_ascii=False, sort_keys=True))


def run_command(job, argv):
    """argv をそのまま（シェルなしで）実行。出力は log.txt。cancel を見ながら待つ。戻り値: 終了コード"""
    if argv[0] == "mkdir":   # どの OS でも同じに動くように自前で
        for d in argv[1:]:
            os.makedirs(d, exist_ok=True)
        return 0
    job.log("$ " + " ".join(argv))
    with open(job.log_path, "ab") as logf:
        try:
            p = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=logf, stderr=subprocess.STDOUT)
        except OSError as e:
            job.log("cannot start %s: %s" % (argv[0], e))
            return 127
        while True:
            try:
                return p.wait(timeout=1)
            except subprocess.TimeoutExpired:
                if job.cancelled():
                    p.kill()
                    p.wait()
                    raise KeyboardInterrupt


def wait_input(job, path, size, timeout):
    """S3 に置かれたファイルがマウント先に見えるまで待つ"""
    t0 = time.time()
    while True:
        try:
            if os.path.getsize(path) == size:
                return True
        except OSError:
            pass
        if time.time() - t0 > timeout or job.cancelled():
            return False
        time.sleep(2)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data-root", default=os.environ.get("DATA_ROOT", "/mnt/data"))
    ap.add_argument("--job", default=os.environ.get("JOB_ID", ""))
    ap.add_argument("--spec", default="")
    a = ap.parse_args()
    if not re.fullmatch(r"[0-9a-f]{32}", a.job or ""):
        print("bad --job", file=sys.stderr)
        return 2
    job = Job(a.data_root, a.job)
    info = None
    with open(os.path.join(job.dir, "job.json"), "rb") as f:
        info = json.loads(f.read().decode("utf-8"))
    work = os.environ.get("WORK_DIR") or os.path.join(tempfile.gettempdir(), "lbb-" + job.id)
    out = os.path.join(job.dir, "out")
    os.makedirs(out, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    try:
        spec = find_spec(a.spec)["types"].get(info["type"])
        if spec is None:
            raise RuntimeError("unknown job type: %s" % info["type"])
        steps = [["(builtin)", spec["builtin"]]] if spec.get("builtin") else spec.get("steps", [])
        job.set(state="RUNNING", steps=len(steps), step=0, step_name="waiting for input")
        job.log("job %s type=%s worker=%s" % (job.id, info["type"], WORKER))
        input_path = os.path.join(a.data_root, info["input"])
        if not wait_input(job, input_path, int(info["input_size"]),
                          float(os.environ.get("INPUT_WAIT_SEC", "900"))):
            if job.cancelled():
                raise KeyboardInterrupt
            raise RuntimeError("input file did not appear: %s" % info["input"])
        values = dict(info.get("params") or {})
        values.update({"input": input_path, "out": out, "work": work, "job_id": job.id})
        for i, step in enumerate(steps):
            if job.cancelled():
                raise KeyboardInterrupt
            if step[0] == "(builtin)":
                job.set(step=i + 1, step_name=step[1])
                if step[1] == "probe":
                    builtin_probe(job, input_path, out, info)
                else:
                    raise RuntimeError("unknown builtin: %s" % step[1])
                continue
            argv = [expand(s, values) for s in step]
            job.set(step=i + 1, step_name=os.path.basename(argv[0]))
            rc = run_command(job, argv)
            if rc != 0:
                raise RuntimeError("step %d (%s) exited with %d" % (i + 1, os.path.basename(argv[0]), rc))
        job.set(state="SUCCEEDED", message="")
        job.log("done")
        return 0
    except KeyboardInterrupt:
        job.set(state="CANCELLED", message="cancelled by user")
        job.log("cancelled")
        return 1
    except Exception as e:
        job.set(state="FAILED", message=str(e))
        job.log("failed: %s" % e)
        return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())

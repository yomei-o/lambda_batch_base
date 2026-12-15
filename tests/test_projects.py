"""プロジェクトとジョブの削除のテスト: C++ / Python サーバの両方で同じ結果になること。

    python tests/test_projects.py [--build build/Release] [--only cpp]

作る → 一覧（種類ごと・会社ごと）→ プロジェクトにジョブを出す → プロジェクトで絞った一覧 →
名前の変更 → ジョブの削除（結果のフォルダと、ほかで使っていない入力も消える）→ 走っているジョブの削除 →
プロジェクトの削除（中のジョブも全部）→ 失敗系。
サーバはこのスクリプトが起動して、終わったら自分で止める（起動したプロセスだけ）。
"""
import argparse
import json
import os
import shutil
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "client"))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from lbb_client import Client  # noqa: E402
from test_e2e_local import check, expect_fail, make_company, make_user, start_server  # noqa: E402


def upload_bytes(c, workdir, name, size):
    path = os.path.join(workdir, name)
    with open(path, "wb") as f:
        f.write(os.urandom(size))
    return c.upload(path)["upload_id"]


def scenario(base, workdir):
    data = os.path.join(workdir, "data")
    root = Client(base)
    root.login("root", "adminpw")
    co1, co2 = make_company(root, "会社A"), make_company(root, "会社B")
    alice = make_user(root, base, "alice", co1)
    bob = make_user(root, base, "bob", co1)      # 同じ会社
    carol = make_user(root, base, "carol", co2)  # 別の会社

    # ---- 作る・一覧 ----
    p1 = alice.create_project("lpr", "  三協立山 12月  ")
    p2 = alice.create_project("lpr", "テスト")
    p3 = alice.create_project("pano3d", "ホール")
    names = [p["name"] for p in bob.projects("lpr")]
    check(names == ["テスト", "三協立山 12月"], "list lpr (newest first, trimmed): %r" % names)
    check([p["name"] for p in bob.projects("pano3d")] == ["ホール"], "list pano3d")
    check(carol.projects("lpr") == [], "other company sees nothing")
    pr = bob.projects("lpr")[1]
    check(pr["user"] == "alice" and pr["jobs"] == 0 and pr["kind"] == "lpr", "project fields %r" % pr)

    # ---- 失敗系 ----
    expect_fail(lambda: alice.create_project("LPR", "x"), "bad kind")
    expect_fail(lambda: alice.create_project("", "x"), "bad kind")
    expect_fail(lambda: alice.create_project("lpr", "   "), "bad name")
    expect_fail(lambda: alice.create_project("lpr", "a" * 101), "bad name")
    expect_fail(lambda: alice.create_project("lpr", "改行\nあり"), "bad name")
    check(alice.create_project("pano3d", "あ" * 100), "100 chars (UTF-8) is ok")
    expect_fail(lambda: carol.rename_project(p1, "x"), "no such project")
    expect_fail(lambda: carol.delete_project(p1), "no such project")
    expect_fail(lambda: carol.jobs(project_id=p1), "no such project")
    expect_fail(lambda: alice.batch("project_list"), "bad kind")

    # ---- ジョブをプロジェクトに ----
    u1 = upload_bytes(alice, workdir, "a.bin", 300000)
    u2 = upload_bytes(alice, workdir, "b.bin", 200000)
    u3 = upload_bytes(alice, workdir, "c.bin", 100000)
    expect_fail(lambda: carol.submit(u1, "probe", project_id=p1), "upload is not complete")
    expect_fail(lambda: alice.submit(u1, "probe", project_id="f" * 32), "no such project")
    j1 = alice.submit(u1, "probe", project_id=p1)
    j1b = alice.submit(u1, "probe", project_id=p1)   # 同じ入力をもう一度
    j2 = bob.submit(u2, "probe", project_id=p2)
    j3 = alice.submit(u3, "probe")                     # プロジェクトなし
    for j in (j1, j1b, j2, j3):
        check(alice.wait(j, timeout=120)["job"]["status"] == "SUCCEEDED", "job %s" % j)
    got = [(j["job_id"], j["filename"]) for j in alice.jobs(project_id=p1)]
    check(got == [(j1b, "a.bin"), (j1, "a.bin")], "jobs in p1: %r" % got)
    check([j["job_id"] for j in bob.jobs(project_id=p2)] == [j2], "jobs in p2")
    check(len(alice.jobs()) == 4, "all jobs")
    check(alice.status(j3)["job"]["filename"] == "c.bin", "filename in job_status")
    pr = {p["project_id"]: p for p in alice.projects("lpr")}
    check(pr[p1]["jobs"] == 2 and pr[p1]["succeeded"] == 2 and pr[p1]["running"] == 0, "counts %r" % pr[p1])

    # ---- 名前の変更 ----
    bob.rename_project(p2, "名前を変えた")
    check({p["name"] for p in alice.projects("lpr")} == {"三協立山 12月", "名前を変えた"}, "renamed")
    expect_fail(lambda: bob.rename_project(p2, ""), "bad name")

    # ---- ジョブの削除: 同じ入力を使うジョブが残っていれば入力は残す ----
    key1 = [u for u in alice.uploads() if u["upload_id"] == u1][0]["key"]
    check(os.path.isdir(os.path.join(data, "jobs", j1)), "job dir exists")
    alice.delete_job(j1)
    check(not os.path.exists(os.path.join(data, "jobs", j1)), "job dir removed")
    expect_fail(lambda: alice.status(j1), "no such job")
    expect_fail(lambda: alice.delete_job(j1), "no such job")
    check(os.path.isfile(os.path.join(data, key1)), "input kept while another job uses it")
    check([j["job_id"] for j in alice.jobs(project_id=p1)] == [j1b], "p1 has one job")
    bob.delete_job(j1b)   # 同じ会社の別の人も消せる
    check(not os.path.exists(os.path.join(data, key1)), "input removed with the last job")
    check(u1 not in [u["upload_id"] for u in alice.uploads()], "upload gone from list")
    expect_fail(lambda: carol.delete_job(j2), "no such job")

    # ---- 走っているジョブを消す（ワーカーが止まって、結果が残らないこと）----
    u4 = upload_bytes(alice, workdir, "d.bin", 100000)
    j4 = alice.submit(u4, "slow", project_id=p1)
    t0 = time.time()
    while alice.status(j4)["job"]["status"] != "RUNNING" and time.time() - t0 < 30:
        time.sleep(0.5)
    alice.delete_job(j4)
    time.sleep(4)
    left = os.listdir(os.path.join(data, "jobs", j4)) if os.path.isdir(os.path.join(data, "jobs", j4)) else []
    check("out" not in left, "running job: no results left, got %r" % left)
    expect_fail(lambda: alice.status(j4), "no such job")

    # ---- プロジェクトの削除: 中のジョブも全部 ----
    u5 = upload_bytes(alice, workdir, "e.bin", 100000)
    j5 = alice.submit(u5, "probe", project_id=p2)
    alice.wait(j5, timeout=120)
    n = alice.delete_project(p2)
    check(n == 2, "deleted jobs %d" % n)
    for j in (j2, j5):
        expect_fail(lambda j=j: alice.status(j), "no such job")
        check(not os.path.exists(os.path.join(data, "jobs", j)), "job dir of %s removed" % j)
    check([p["project_id"] for p in alice.projects("lpr")] == [p1], "p2 gone")
    expect_fail(lambda: alice.delete_project(p2), "no such project")
    expect_fail(lambda: alice.submit(u3, "probe", project_id=p2), "no such project")
    check(alice.status(j3)["job"]["status"] == "SUCCEEDED", "job outside projects untouched")
    check(len(alice.projects("pano3d")) == 2 and p3, "other kind untouched")

    # ---- job_type のパラメータ（写真を足す先の地図）: 同じ会社の、pano3d の、完了したジョブだけ ----
    u6 = upload_bytes(alice, workdir, "map.mp4", 100000)
    m1 = alice.submit(u6, "pano3d", project_id=p3)
    check(alice.wait(m1, timeout=120)["job"]["status"] == "SUCCEEDED", "fake map")
    u7 = upload_bytes(alice, workdir, "photos.tar", 10000)
    expect_fail(lambda: alice.submit(u7, "pano3d_photos", params={"map": j3}, project_id=p3), "bad parameter: map")  # probe
    expect_fail(lambda: alice.submit(u7, "pano3d_photos", params={"map": "0" * 32}), "bad parameter: map")
    expect_fail(lambda: alice.submit(u7, "pano3d_photos", params={"map": "xyz"}), "bad parameter: map")
    expect_fail(lambda: alice.submit(u7, "pano3d_photos"), "bad parameter: map")                          # 既定は空
    uc = upload_bytes(carol, workdir, "c_map.mp4", 100000)
    mc = carol.submit(uc, "pano3d")
    carol.wait(mc, timeout=120)
    expect_fail(lambda: alice.submit(u7, "pano3d_photos", params={"map": mc}), "bad parameter: map")       # ほかの会社
    u8 = upload_bytes(alice, workdir, "run.mp4", 100000)
    jr = alice.submit(u8, "slow", project_id=p3)
    expect_fail(lambda: alice.submit(u7, "pano3d_photos", params={"map": jr}), "bad parameter: map")       # 種類違い・走っている
    alice.delete_job(jr)
    ph = alice.submit(u7, "pano3d_photos", params={"map": m1}, project_id=p3)
    check(alice.wait(ph, timeout=120)["job"]["status"] == "SUCCEEDED", "photos job")
    # project_list の type: その種類だけ数える
    pr = {p["project_id"]: p for p in alice.projects("pano3d")}
    check(pr[p3]["jobs"] == 2, "all types counted: %r" % pr[p3])
    pr = {p["project_id"]: p for p in alice.batch("project_list", kind="pano3d", type="pano3d")["projects"]}
    check(pr[p3]["jobs"] == 1 and pr[p3]["succeeded"] == 1, "type filter: %r" % pr[p3])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=os.path.join(ROOT, "build", "Release"))
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    exe = "batch_worker.exe" if os.name == "nt" else "batch_worker"
    ok = True
    for port, srv in ((18191, "cpp"), (18192, "py")):
        if a.only and a.only != srv:
            continue
        wd = tempfile.mkdtemp(prefix="lbb-proj-")
        p = None
        try:
            # 走っているジョブを消すテスト用に、30 秒寝るだけの種類 slow を足した spec
            with open(os.path.join(ROOT, "spec", "jobs.json"), encoding="utf-8") as f:
                spec = json.load(f)
            spec["types"]["slow"] = {"title": "slow", "params": {},
                                     "steps": [[sys.executable, "-c", "import time; time.sleep(30)"]]}
            # 地図と写真は、すぐ終わる偽物に（パラメータの検査を試すため）
            spec["types"]["pano3d"]["steps"] = [[sys.executable, "-c", "pass"]]
            spec["types"]["pano3d_photos"]["steps"] = [[sys.executable, "-c", "pass"]]
            spec_path = os.path.join(wd, "jobs.json")
            with open(spec_path, "w", encoding="utf-8") as f:
                json.dump(spec, f, ensure_ascii=False)
            worker = "%s --spec %s" % (os.path.join(a.build, exe), spec_path)
            p = start_server(srv, worker, port, wd, a.build, spec=spec_path)
            scenario("http://127.0.0.1:%d" % port, wd)
            print("PASS server=%s" % srv, flush=True)
        except Exception as e:
            ok = False
            print("FAIL server=%s %r" % (srv, e), flush=True)
            # 時間切れのジョブなら、そのフォルダの中身（status.json、log.txt）を出す
            import re
            m = re.search(r"job ([0-9a-f]{32}): timed out", str(e))
            if m:
                jd = os.path.join(wd, "data", "jobs", m.group(1))
                print("job dir:", os.listdir(jd) if os.path.isdir(jd) else "missing")
                for fn in ("status.json", "log.txt", "job.json"):
                    try:
                        with open(os.path.join(jd, fn), encoding="utf-8", errors="replace") as f:
                            print("--- %s\n%s" % (fn, f.read()[-1500:]))
                    except OSError:
                        pass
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

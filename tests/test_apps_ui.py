"""デモのアプリ（html/lpr/、html/pano3d/）をブラウザで通すテスト（Playwright）。C++ / Python サーバの両方で。

    python tests/test_apps_ui.py [--build build/Release] [--only cpp] [--shots DIR]

ログイン画面 → プロジェクトを作る → 動画を 2 本まとめてアップロード → 両方完了 →（車番）まとめ CSV →
1 本削除 → 名前の変更 → プロジェクトの削除 → ログアウト。
本物の解析（lpr_video / COLMAP）はローカルに無いので、plate と pano3d の手順を「結果らしいものを書くだけ」の
偽物に差し替えた spec で動かす（画面とサーバのやりとりを確かめるのが目的）。
要るもの: pip install playwright && python -m playwright install chromium
"""
import argparse
import csv
import io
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
from test_e2e_local import check, make_company, make_user, start_server  # noqa: E402

FAKE = r'''
import json, os, sys, time
kind, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
if kind == "plate":
    name = os.path.basename(sys.argv[3])
    with open(os.path.join(out, "plates.csv"), "w", encoding="utf-8-sig", newline="") as f:
        f.write("time,plate,num_conf,region_conf,frames\r\n")
        f.write("00:00:%02d,品川 300 あ %s,0.95,0.70,5\r\n" % (len(name), "12-34"))
        f.write('00:01:00,"多摩 500 わ 56-78",0.99,0.99,9\r\n')
elif kind == "photos":
    # 画面が作った tar: 001.jpg ... と titles.txt（元の名前）
    import tarfile
    with tarfile.open(sys.argv[3]) as t:
        names = t.getnames()
        titles = t.extractfile("titles.txt").read().decode("utf-8").splitlines()
    photos = [n for n in names if n != "titles.txt"]
    assert len(titles) == len(photos), (names, titles)
    with open(os.path.join(out, "markers.json"), "w", encoding="utf-8") as f:
        json.dump([{"title": l.split("\t")[1], "img": "query/" + l.split("\t")[0], "p": [0, 0, 0], "yaw": 0, "pitch": 0}
                   for l in titles[1:]], f, ensure_ascii=False)
    print("registered: %d / %d" % (len(photos) - 1, len(photos)), flush=True)
else:
    for s in ("extract frames", "pano2rig", "feature_extractor"):
        print("== " + s, flush=True); time.sleep(0.3); print("== %s done in 0 s" % s, flush=True)
    print("panoramas: 7", flush=True)
    os.makedirs(os.path.join(out, "scene"), exist_ok=True)
    open(os.path.join(out, "scene", "scene.p3d.json"), "w").write(json.dumps({"poses": []}))
'''


def make_spec(wd):
    with open(os.path.join(ROOT, "spec", "jobs.json"), encoding="utf-8") as f:
        spec = json.load(f)
    fake = os.path.join(wd, "fake_job.py")
    with open(fake, "w", encoding="utf-8") as f:
        f.write(FAKE)
    spec["types"]["plate"]["steps"] = [[sys.executable, fake, "plate", "{out}", "{input}"]]
    spec["types"]["pano3d"]["steps"] = [[sys.executable, fake, "pano3d", "{out}"]]
    spec["types"]["pano3d_photos"]["steps"] = [[sys.executable, fake, "photos", "{out}", "{input}"]]
    path = os.path.join(wd, "jobs.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(spec, f, ensure_ascii=False)
    return path


def run_app(pw, base, app, files, shots, tag):
    br = pw.chromium.launch()
    ctx = br.new_context(viewport={"width": 1150, "height": 950}, accept_downloads=True)
    pg = ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    pg.on("dialog", lambda d: d.accept("名前を変えた" if d.type == "prompt" else None))
    pg.goto(base + "/html/%s/index.html" % app)
    pg.wait_for_url("**/%s/login.html" % app, timeout=10000)
    pg.fill("#user", "alice")
    pg.fill("#pass", "wrong")
    pg.click("#btnLogin")
    pg.wait_for_selector("#loginMsg:has-text('違います')", timeout=10000)
    pg.fill("#pass", "pw-alice")
    pg.click("#btnLogin")
    pg.wait_for_url("**/%s/index.html" % app, timeout=10000)
    pg.wait_for_selector("#plTable tbody tr", timeout=10000)
    # プロジェクトを作って開く
    pg.click("#plCreate")
    pg.wait_for_selector("#plMsg:has-text('名前を入れて')", timeout=5000)
    pg.fill("#plName", "テスト %s" % app)
    pg.click("#plCreate")
    pg.wait_for_selector("#pv:not([hidden])", timeout=10000)
    check(pg.inner_text("#pvName") == "テスト %s" % app, "project name")
    # 2 本まとめて
    pg.set_input_files("#file", files)
    pg.click("#btnRun")
    pg.wait_for_selector("#upMsg:has-text('2 / 2 本の解析を始めました')", timeout=60000)
    t0 = time.time()
    while time.time() - t0 < 90:
        st = [c.inner_text() for c in pg.query_selector_all("#jobs tbody td.st")]
        if len(st) == 2 and all(s == "完了" for s in st):
            break
        pg.click("#btnRefresh")
        time.sleep(1.5)
    check(st == ["完了", "完了"], "%s: both done, got %r" % (app, st))
    names = [r.query_selector("td").inner_text() for r in pg.query_selector_all("#jobs tbody tr")]
    check(sorted(names) == sorted(os.path.basename(f) for f in files), "filenames %r" % names)
    # 1 本を開く
    pg.query_selector_all("#jobs tbody tr")[0].query_selector("td").click()
    if app == "lpr":
        pg.wait_for_selector("#result table", timeout=30000)
        check("2 台" in pg.inner_text("#result"), "lpr result")
        with pg.expect_download() as dl:
            pg.click("#pvExtra button[data-act=csv]")
        rows = list(csv.reader(io.StringIO(open(dl.value.path(), encoding="utf-8-sig").read())))
        check(rows[0][0] == "video" and len(rows) == 5, "merged csv %r" % rows)
        check({r[0] for r in rows[1:]} == {os.path.basename(f) for f in files}, "video column")
    else:
        pg.wait_for_selector("#detail .stages span.done", timeout=30000)
        check("撮影位置 7 か所" in pg.inner_text("#detail"), "pano3d detail")
        check(len(pg.query_selector_all("#jobs a.view")) == 2, "view buttons")
        # 写真を足す（2 回。あとからも足せる）
        map_id = pg.query_selector_all("#jobs tbody tr")[0].get_attribute("data-id")
        pg.wait_for_selector("#photoFiles", timeout=10000)
        for n in (3, 2):
            pg.set_input_files("#photoFiles", [{"name": "入口%d.jpg" % i, "mimeType": "image/jpeg", "buffer": b"\xff\xd8\xff" + bytes(100)}
                                                for i in range(n)])
            pg.click("#photoAdd")
            pg.wait_for_selector("#photoMsg:has-text('%d 枚の位置合わせを始めました')" % n, timeout=30000)
        t0 = time.time()
        while time.time() - t0 < 60:
            txt = pg.inner_text("#photos")
            if "3 枚中 2 枚" in txt and "2 枚中 1 枚" in txt:
                break
            time.sleep(1)
        check("3 枚中 2 枚の位置が決まりました" in txt and "2 枚中 1 枚" in txt, "photo results %r" % txt)
        check("&project=" in pg.get_attribute("#detail a.view", "href"), "viewer gets the project")
        # 1 回ぶんを消す
        pg.query_selector_all("#photos button[data-pd]")[0].click()
        t0 = time.time()
        while len(pg.query_selector_all("#photos button[data-pd]")) != 1 and time.time() - t0 < 10:
            time.sleep(0.3)
        check(len(pg.query_selector_all("#photos button[data-pd]")) == 1, "one photo job left")
        photo_jobs = lambda: [j for j in pg.evaluate("LBB.batch('job_list', {limit: 100})")["jobs"]
                              if j["type"] == "pano3d_photos"]
        check(len(photo_jobs()) == 1 and photo_jobs()[0]["params"]["map"] == map_id, "photo job kept for map")
    pg.screenshot(path=os.path.join(shots, "%s_%s_project.png" % (tag, app)), full_page=True)
    # 1 本削除
    pg.query_selector_all("#jobs tbody tr")[0].query_selector("button[data-act=delete]").click()
    t0 = time.time()
    while len(pg.query_selector_all("#jobs tbody tr[data-id]")) != 1 and time.time() - t0 < 10:
        time.sleep(0.3)
    check(len(pg.query_selector_all("#jobs tbody tr[data-id]")) == 1, "one job left")
    check(pg.is_hidden("#detail"), "detail closed after deleting the open job")
    if app == "pano3d":
        check(not photo_jobs(), "photo jobs deleted with their map")
    # 名前の変更（prompt に「名前を変えた」）
    pg.click("#pvRename")
    pg.wait_for_selector("#pvName:has-text('名前を変えた')", timeout=5000)
    # 一覧へ戻る → 数が出ている
    pg.click("#pvBack")
    pg.wait_for_selector("#pl:not([hidden]) #plTable tbody tr[data-id]", timeout=10000)
    row = pg.inner_text("#plTable tbody tr[data-id]")
    check("名前を変えた" in row and "\t1\t" in row, "list row %r" % row)
    pg.screenshot(path=os.path.join(shots, "%s_%s_list.png" % (tag, app)), full_page=True)
    # プロジェクトの削除
    pg.click("#plTable tbody tr[data-id]")
    pg.wait_for_selector("#pv:not([hidden])", timeout=10000)
    pg.click("#pvDelete")
    pg.wait_for_selector("#pl:not([hidden]) #plTable tbody td.muted", timeout=10000)
    pg.click("#btnLogout")
    pg.wait_for_url("**/%s/login.html" % app, timeout=10000)
    br.close()
    check(not errs, "page errors %r" % errs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=os.path.join(ROOT, "build", "Release"))
    ap.add_argument("--only", default="")
    ap.add_argument("--shots", default="")
    a = ap.parse_args()
    from playwright.sync_api import sync_playwright
    exe = "batch_worker.exe" if os.name == "nt" else "batch_worker"
    ok = True
    for port, srv in ((18391, "cpp"), (18392, "py")):
        if a.only and a.only != srv:
            continue
        wd = tempfile.mkdtemp(prefix="lbb-ui-")
        shots = a.shots or wd
        p = None
        try:
            spec = make_spec(wd)
            p = start_server(srv, "%s --spec %s" % (os.path.join(a.build, exe), spec), port, wd, a.build, spec=spec)
            base = "http://127.0.0.1:%d" % port
            root = Client(base)
            root.login("root", "adminpw")
            make_user(root, base, "alice", make_company(root, "画面の会社"))
            files = []
            for n in ("カメラ1_朝.mp4", "camera2.mp4"):
                f = os.path.join(wd, n)
                with open(f, "wb") as fp:
                    fp.write(b"\0\0\0\x18ftypmp42" + os.urandom(300000))
                files.append(f)
            with sync_playwright() as pw:
                for app in ("lpr", "pano3d"):
                    run_app(pw, base, app, files, shots, srv)
            print("PASS server=%s" % srv, flush=True)
        except Exception as e:
            ok = False
            print("FAIL server=%s %r" % (srv, e), flush=True)
        finally:
            if p is not None:
                p.kill()
                p.wait()
            time.sleep(1)
            if not a.shots:
                shutil.rmtree(wd, ignore_errors=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

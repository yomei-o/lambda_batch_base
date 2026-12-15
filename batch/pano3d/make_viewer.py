"""pano3d_wasm のビューア（viewer/index.html）から html/pano3d/viewer.html を作る。

    python batch/pano3d/make_viewer.py <pano3d_wasm の場所>
    （viewer.js / viewer.wasm は em++ で作る。README の「3D マップ」）

元のページは scene/scene.p3d などを相対 URL で読む。ここでは ?job=<job_id> のとき、その読み込みだけを
/api/batch/v0/job_file_url で得た URL（S3 の presigned URL か、ローカルの署名付き URL）に差し替える。
?project=<project_id> もあれば、そのプロジェクトで地図に写真を足したジョブ（pano3d_photos）の markers.json を集める。
ビューア（wasm）には手を入れない。トークンは sessionStorage の access_token（index.html と同じ）か、
URL の #t=<トークン>（Gradio の画面から開くとき。# 以降はサーバに送られない）。
"""
import os
import sys

HOOK = r"""
// ---- lambda_batch_base: ?job=<id> なら、シーンのファイルをジョブの結果から読む ----
//   scene/<path>              → 地図のジョブ（?job）の out/<path>
//   scene/__job/<id>/<path>   → 別のジョブ（写真を足したジョブ）の out/<path>
//   scene/markers.json        → 同じプロジェクト（?project）で、この地図に写真を足したジョブの markers.json を全部まとめたもの
const LBB_JOB = params.get('job');
const LBB_PROJECT = params.get('project');
// 最初の表示までの読み込みを画面の真ん中に出す（何を読んでいるか、何 % か。大きさが分からなければ何 MB 読んだか）。
// 最初の 1 枚が描けたら（#stats に「幅×高さ」が出たら）消す。そのあとの写真の読み込みには出さない。
const lbbProgress = (() => {
  if (!LBB_JOB) return { set() {}, file(r) { return r; } };
  const box = document.createElement('div');
  box.style.cssText = 'position:fixed;left:50%;top:50%;transform:translate(-50%,-50%);z-index:20;min-width:300px;' +
                      'padding:16px 20px;border-radius:10px;background:rgba(20,22,26,.9);color:#e6e6e6;' +
                      'font:14px system-ui,sans-serif;text-align:center';
  const msg = document.createElement('div');
  const bar = document.createElement('div');
  bar.style.cssText = 'height:6px;margin-top:10px;border-radius:3px;background:#3a3d44;overflow:hidden';
  const fill = document.createElement('div');
  fill.style.cssText = 'height:100%;width:0;background:#4aa3ff;transition:width .2s';
  bar.appendChild(fill); box.append(msg, bar);
  msg.textContent = '3D マップを開いています…';
  document.body.appendChild(box);
  let done = false;
  const size = (n, unit) => unit >= 1048576 ? (n / 1048576).toFixed(1) : Math.ceil(n / 1024);
  const NAMES = [[/^scene\.p3d$/, '点群'], [/^scene\.p3d\.json$/, '撮影位置'], [/markers\.json$/, '写真の位置'],
                 [/^pano\//, '撮影位置の写真'], [/^__job\//, '足した写真']];
  const nameOf = (path) => (NAMES.find(([re]) => re.test(path)) || [0, path])[1];
  const set = (text, frac) => {
    if (done) return;
    msg.textContent = text;
    bar.style.visibility = frac == null ? 'hidden' : 'visible';
    if (frac != null) fill.style.width = (Math.min(1, frac) * 100).toFixed(1) + '%';
  };
  const watch = () => {
    const st = document.getElementById('stats');
    if (!st) return setTimeout(watch, 100);
    new MutationObserver(() => {
      const t = st.textContent;
      if (/\d×\d/.test(t)) { done = true; box.remove(); }
      else if (/fail|invalid|失敗/.test(t)) set(t, null);
    }).observe(st, { childList: true, characterData: true, subtree: true });
  };
  watch();
  // 本体を数えながら読む Response にする（中身はそのまま）
  const file = (res, path) => {
    if (done || !res.ok || !res.body) return res;
    const total = +res.headers.get('Content-Length') || 0;
    const label = nameOf(path);
    let got = 0;
    const show = () => {
      const u = Math.max(total, got), un = u >= 1048576 ? 'MB' : 'KB';
      set(total ? `${label}を読み込み中 ${Math.floor(got / total * 100)}%（${size(got, u)} / ${size(total, u)} ${un}）`
                : `${label}を読み込み中 ${size(got, u)} ${un}`, total ? got / total : null);
    };
    show();
    const reader = res.body.getReader();
    const body = new ReadableStream({
      async pull(c) {
        const { done: end, value } = await reader.read();
        if (end) { c.close(); return; }
        got += value.length; show(); c.enqueue(value);
      },
      cancel(r) { return reader.cancel(r); },
    });
    return new Response(body, { status: res.status, statusText: res.statusText, headers: res.headers });
  };
  return { set, file };
})();
if (LBB_JOB) {
  const m = /(?:^|&)t=([^&]+)/.exec(location.hash.slice(1));
  if (m) { sessionStorage.setItem('access_token', decodeURIComponent(m[1])); history.replaceState(null, '', location.pathname + location.search); }
  sceneDir = 'scene';
  const plainFetch = window.fetch.bind(window);
  const apiUrl = (name) => new URL('../../api/batch/v0/' + name, location.href).href;
  const api = async (name, body) => {
    const r = await plainFetch(apiUrl(name), { method: 'POST', headers: { 'Content-Type': 'application/json',
      Authorization: 'Bearer ' + (sessionStorage.getItem('access_token') || '') }, body: JSON.stringify(body) });
    return r.json().catch(() => ({}));
  };
  const fileFetch = async (job, path, o) => {
    let j = {};
    for (let i = 0; i < 40; i++) {  // 結果は書き終えて約 1 分で S3 に出る。それまでは待つ（無いファイルは待たない）
      j = await api('job_file_url', { job_id: job, path });
      if (j.status === 'success' || !String(j.message || '').includes('not yet synced')) break;
      const st = document.getElementById('stats');
      if (st) st.textContent = '結果が S3 に出るのを待っています（約 1 分）…';
      lbbProgress.set('結果が S3 に出るのを待っています（約 1 分）…', null);
      await new Promise(ok => setTimeout(ok, 5000));
    }
    if (j.status !== 'success') return new Response(j.message || 'not found', { status: 404 });
    return lbbProgress.file(await plainFetch(new URL(j.url, location.href).href, o), path.startsWith('query/') ? '__job/' : path);
  };
  const markersFetch = async () => {
    if (!LBB_PROJECT) return new Response('no project', { status: 404 });
    const r = await api('job_list', { project_id: LBB_PROJECT, limit: 100 });
    const jobs = (r.jobs || []).filter(x => x.type === 'pano3d_photos' && x.status === 'SUCCEEDED' &&
                                           x.params && x.params.map === LBB_JOB).reverse();  // 古い順
    const all = [];
    for (const x of jobs) {
      const res = await fileFetch(x.job_id, 'markers.json');
      if (!res.ok) continue;
      const list = await res.json().catch(() => []);
      for (const mk of list) all.push({ ...mk, img: mk.img ? `__job/${x.job_id}/${mk.img}` : mk.img });
    }
    return all.length ? new Response(JSON.stringify(all), { headers: { 'Content-Type': 'application/json' } })
                      : new Response('[]', { status: 404 });
  };
  window.fetch = async (u, o) => {
    if (typeof u === 'string' && u.startsWith('scene/')) {
      const rest = u.slice(6);
      if (rest === 'markers.json') return markersFetch();
      const mj = /^__job\/([0-9a-f]{32})\/(.+)$/.exec(rest);
      return mj ? fileFetch(mj[1], mj[2], o) : fileFetch(LBB_JOB, rest, o);
    }
    if (u === 'scenes.json') return new Response('[]', { status: 404 });
    return plainFetch(u, o);
  };
  const back = document.createElement('a');
  back.href = 'index.html' + (LBB_PROJECT ? '#p=' + encodeURIComponent(LBB_PROJECT) : '');
  back.textContent = '← 3D マップの一覧へ';
  back.style.cssText = 'position:fixed;left:12px;bottom:12px;z-index:10;background:rgba(0,0,0,.6);color:#fff;' +
                       'padding:6px 12px;border-radius:6px;font:13px system-ui,sans-serif;text-decoration:none';
  document.body.appendChild(back);
}
// 写真（markers の img）は <img src> で読まれるので、?job のときは上の fetch を通して blob にする
function lbbImg(im, u) {
  if (!LBB_JOB) { im.src = u; return; }
  fetch(u).then(r => r.ok ? r.blob() : null).then(b => { if (b) im.src = URL.createObjectURL(b); });
}
"""

def main():
    src = os.path.join(sys.argv[1], "viewer", "index.html")
    dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "html", "pano3d", "viewer.html")
    s = open(src, encoding="utf-8").read()
    anchor = "let sceneDir = params.get('scene');\n"
    assert anchor in s, "viewer/index.html が変わった: " + anchor
    s = s.replace(anchor, anchor + HOOK, 1)
    img = "im.src = `${sceneDir}/${mk.img}`;"
    assert img in s, "viewer/index.html が変わった: " + img
    s = s.replace(img, "lbbImg(im, `${sceneDir}/${mk.img}`);")
    s = s.replace("<head>", "<head>\n<!-- pano3d_wasm (MIT, https://github.com/yomei-o/pano3d_wasm) の viewer/index.html から"
                  " batch/pano3d/make_viewer.py で作ったもの。手で直さない -->", 1)
    open(dst, "w", encoding="utf-8", newline="\n").write(s)
    print("wrote", os.path.normpath(dst))

main()

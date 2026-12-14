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
      await new Promise(ok => setTimeout(ok, 5000));
    }
    if (j.status !== 'success') return new Response(j.message || 'not found', { status: 404 });
    return plainFetch(new URL(j.url, location.href).href, o);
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

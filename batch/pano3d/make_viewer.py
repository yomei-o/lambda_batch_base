"""pano3d_wasm のビューア（viewer/index.html）から html/pano3d/viewer.html を作る。

    python batch/pano3d/make_viewer.py <pano3d_wasm の場所>
    （viewer.js / viewer.wasm は em++ で作る。README の「3D マップ」）

元のページは scene/scene.p3d などを相対 URL で読む。ここでは ?job=<job_id> のとき、その読み込みだけを
/api/batch/v0/job_file_url で得た URL（S3 の presigned URL か、ローカルの署名付き URL）に差し替える。
ビューア（wasm）には手を入れない。トークンは sessionStorage の access_token（index.html と同じ）か、
URL の #t=<トークン>（Gradio の画面から開くとき。# 以降はサーバに送られない）。
"""
import os
import sys

HOOK = r"""
// ---- lambda_batch_base: ?job=<id> なら、シーンのファイルをジョブの結果から読む ----
const LBB_JOB = params.get('job');
if (LBB_JOB) {
  const m = /(?:^|&)t=([^&]+)/.exec(location.hash.slice(1));
  if (m) { sessionStorage.setItem('access_token', decodeURIComponent(m[1])); history.replaceState(null, '', location.pathname + location.search); }
  sceneDir = 'scene';
  const plainFetch = window.fetch.bind(window);
  const api = new URL('../../api/batch/v0/job_file_url', location.href).href;
  window.fetch = async (u, o) => {
    if (typeof u === 'string' && u.startsWith('scene/')) {
      let j = {};
      for (let i = 0; i < 40; i++) {  // 結果は書き終えて約 1 分で S3 に出る。それまでは待つ
        const r = await plainFetch(api, { method: 'POST', headers: { 'Content-Type': 'application/json',
          Authorization: 'Bearer ' + (sessionStorage.getItem('access_token') || '') },
          body: JSON.stringify({ job_id: LBB_JOB, path: u.slice(6) }) });
        j = await r.json().catch(() => ({}));
        if (j.status === 'success' || !String(j.message || '').includes('not yet synced')) break;
        const st = document.getElementById('stats');
        if (st) st.textContent = '結果が S3 に出るのを待っています（約 1 分）…';
        await new Promise(ok => setTimeout(ok, 5000));
      }
      if (j.status !== 'success') return new Response(j.message || 'not found', { status: 404 });
      return plainFetch(new URL(j.url, location.href).href, o);
    }
    if (u === 'scenes.json') return new Response('[]', { status: 404 });
    return plainFetch(u, o);
  };
  const back = document.createElement('a');
  back.href = 'index.html'; back.textContent = '← 3D マップの一覧へ';
  back.style.cssText = 'position:fixed;left:12px;bottom:12px;z-index:10;background:rgba(0,0,0,.6);color:#fff;' +
                       'padding:6px 12px;border-radius:6px;font:13px system-ui,sans-serif;text-decoration:none';
  document.body.appendChild(back);
}
"""

def main():
    src = os.path.join(sys.argv[1], "viewer", "index.html")
    dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "html", "pano3d", "viewer.html")
    s = open(src, encoding="utf-8").read()
    anchor = "let sceneDir = params.get('scene');\n"
    assert anchor in s, "viewer/index.html が変わった: " + anchor
    s = s.replace(anchor, anchor + HOOK, 1)
    s = s.replace("<head>", "<head>\n<!-- pano3d_wasm (MIT, https://github.com/yomei-o/pano3d_wasm) の viewer/index.html から"
                  " batch/pano3d/make_viewer.py で作ったもの。手で直さない -->", 1)
    open(dst, "w", encoding="utf-8", newline="\n").write(s)
    print("wrote", os.path.normpath(dst))

main()

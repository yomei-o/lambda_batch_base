// デモのアプリ（html/lpr/、html/pano3d/）で共通の部品: ログイン、API、S3 への直接アップロード、ジョブの待ち合わせ、結果の取得。
// 各アプリは login.html（ローカルアカウント / Safie）と index.html（メイン）を持ち、この部品を読む。
"use strict";

const LBB = (() => {
  const $ = (id) => document.getElementById(id);
  const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"}[c]));
  const fmtSize = (n) => n >= 1 << 30 ? (n / (1 << 30)).toFixed(2) + " GB" : n >= 1 << 20 ? (n / (1 << 20)).toFixed(1) + " MB" : n + " B";
  const sleep = (ms) => new Promise((ok) => setTimeout(ok, ms));
  const DONE = ["SUCCEEDED", "FAILED", "CANCELLED"];

  const token = () => sessionStorage.getItem("access_token") || "";

  async function api(path, body) {
    const r = await fetch(path, {method: "POST", headers: {"Content-Type": "application/json", "Authorization": "Bearer " + token()},
                                 body: JSON.stringify(body || {})});
    const j = await r.json().catch(() => ({}));
    if (j.status !== "success") {
      const e = new Error(j.message || ("HTTP " + r.status));
      e.status = r.status;
      throw e;
    }
    return j;
  }
  const batch = (name, body) => api("/api/batch/v0/" + name, body);

  // ---- ログイン画面 ----
  // home: ログインできたら行くページ（例 "/html/lpr/index.html"）
  function loginPage(home) {
    if (token()) { location.replace(home); return; }
    $("btnLogin").onclick = async () => {
      $("loginMsg").textContent = "";
      try {
        const r = await fetch("/api/user/v0/login", {method: "POST", headers: {"Content-Type": "application/json"},
                              body: JSON.stringify({user: $("user").value, password: $("pass").value})}).then((r) => r.json());
        if (r.status !== "success")
          throw new Error(r.message === "login is not allowed from this network"
            ? "このネットワークからはローカルアカウントでログインできません。Safie アカウントでログインしてください。" : "ユーザ名かパスワードが違います");
        sessionStorage.setItem("access_token", r.access_token);
        sessionStorage.setItem("email", $("user").value);
        location.replace(home);
      } catch (e) { $("loginMsg").textContent = e.message; }
    };
    $("pass").addEventListener("keydown", (e) => { if (e.key === "Enter") $("btnLogin").click(); });
    // Safie: 認可が済むと /html/oauth_done.html がトークンを入れて home へ戻す
    $("btnOauth").onclick = () => { location.href = "/api/auth/safie-auth?return=" + encodeURIComponent(home); };
  }

  // ---- メイン画面: ログインしていなければ login へ。config を返す ----
  async function mainPage(login) {
    if (!token()) { location.replace(login); return null; }
    let config;
    try { config = await batch("config"); }
    catch (e) { sessionStorage.removeItem("access_token"); location.replace(login); return null; }
    $("who").textContent = config.user || sessionStorage.getItem("email") || "";
    $("company").textContent = config.company ? config.company.name : "";
    $("btnLogout").onclick = () => {
      sessionStorage.removeItem("access_token"); sessionStorage.removeItem("email");
      location.replace(login);
    };
    $("noCompany").hidden = !!config.company;
    $("work").hidden = !config.company;
    return config;
  }

  // ---- アップロード: パートごとの presigned URL へ直接 PUT（4 本並列）。upload_id を返す ----
  async function putPart(url, blob, ctl) {
    for (let i = 0; ; i++) {
      try {
        const r = await fetch(url, {method: "PUT", body: blob});
        if (!r.ok) throw new Error("PUT HTTP " + r.status);
        const etag = r.headers.get("ETag");
        if (!etag) throw new Error("ETag が読めません（S3 の CORS で ExposeHeaders: ETag が必要）");
        return etag;
      } catch (e) {
        if (i >= 3 || ctl.cancel) throw e;
        await sleep(1000 * (1 + i * 2));
      }
    }
  }
  // ctl = {cancel: false}（true にすると止まる）、progress(sent, total, MB/s)
  async function upload(f, progress, ctl = {}) {
    const cr = await batch("upload_create", {filename: f.name, size: f.size});
    const uid = cr.upload_id, ps = cr.part_size, count = cr.part_count, etags = {};
    let sent = 0;
    const t0 = Date.now();
    try {
      for (let s = 1; s <= count; s += 100) {
        const nums = [];
        for (let n = s; n <= Math.min(count, s + 99); n++) nums.push(n);
        const urls = (await batch("upload_urls", {upload_id: uid, parts: nums})).urls;
        let next = 0;
        const worker = async () => {
          while (next < nums.length) {
            if (ctl.cancel) throw new Error("中止しました");
            const n = nums[next++];
            const blob = f.slice((n - 1) * ps, Math.min(f.size, n * ps));
            etags[n] = await putPart(urls[n], blob, ctl);
            sent += blob.size;
            if (progress) progress(sent, f.size, sent / (1 << 20) / Math.max(0.001, (Date.now() - t0) / 1000));
          }
        };
        await Promise.all([worker(), worker(), worker(), worker()]);
      }
      const parts = Object.keys(etags).map(Number).sort((a, b) => a - b).map((n) => ({part: n, etag: etags[n]}));
      await batch("upload_complete", {upload_id: uid, parts});
      return uid;
    } catch (e) {
      batch("upload_abort", {upload_id: uid}).catch(() => {});
      throw e;
    }
  }

  // CSV の 1 行（"" でくくる）
  const csvRow = (cells) => cells.map((c) => {
    c = String(c ?? "");
    return /[",\r\n]/.test(c) ? '"' + c.replace(/"/g, '""') + '"' : c;
  }).join(",") + "\r\n";

  // 手元で作ったデータをファイルとして保存させる
  function saveBlob(name, blob) {
    const a = document.createElement("a");
    a.href = URL.createObjectURL(blob);
    a.download = name;
    document.body.appendChild(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 10000);
  }

  // 結果の URL。ワーカーが書いた結果は約 1 分で S3 に出るので、それまでは待つ（onWait で知らせる）
  async function fileUrl(id, path, onWait) {
    for (let i = 0; ; i++) {
      try { return (await batch("job_file_url", {job_id: id, path})).url; }
      catch (e) {
        if (!e.message.includes("not yet synced") || i >= 36) throw e;
        if (onWait) onWait();
        await sleep(5000);
      }
    }
  }

  // 簡単な CSV（UTF-8、BOM 可、"" のエスケープ）→ 行の配列
  function parseCsv(text) {
    if (text.charCodeAt(0) === 0xfeff) text = text.slice(1);
    const rows = [[]];
    let cell = "", q = false;
    for (let i = 0; i < text.length; i++) {
      const c = text[i];
      if (q) {
        if (c === '"' && text[i + 1] === '"') { cell += '"'; i++; }
        else if (c === '"') q = false;
        else cell += c;
      } else if (c === '"') q = true;
      else if (c === ",") { rows[rows.length - 1].push(cell); cell = ""; }
      else if (c === "\n") { rows[rows.length - 1].push(cell); cell = ""; rows.push([]); }
      else if (c !== "\r") cell += c;
    }
    if (cell || rows[rows.length - 1].length) rows[rows.length - 1].push(cell);
    if (!rows[rows.length - 1].length) rows.pop();
    return rows;
  }

  const statusText = {SUBMITTED: "受付", PENDING: "待ち", RUNNABLE: "待ち", STARTING: "起動中", RUNNING: "処理中",
                      SUCCEEDED: "完了", FAILED: "失敗", CANCELLED: "中止"};

  return {$, esc, fmtSize, sleep, DONE, api, batch, loginPage, mainPage, upload, fileUrl, parseCsv, csvRow, saveBlob,
          statusText, projectApp};

  // ---- プロジェクトの画面（車番認識・3D マップで共通）----
  // #work の中に「プロジェクト一覧」と「1 つのプロジェクト」（#p=<id>）を作る。違うところは o で渡す:
  //   kind       プロジェクトの種類（lpr / pano3d）     type  出すジョブの種類（plate / pano3d）
  //   noun       「動画」など                           accept ファイル選択の accept
  //   optsEl     解析の設定（ページの HTML にある要素。アップロード欄の下へ移す）
  //   params()   ジョブのパラメータ                     note  アップロード欄の下の説明（HTML）
  //   rowButtons(job)          ジョブの行に足すボタン（HTML）
  //   projectButtons(project, jobs)  プロジェクトの見出しに足すボタン（HTML）。押したときは o.onProjectButton(name, project, jobs)
  //   detail(job, st, el)      1 本の詳しい表示（el に書く）。まだ終わっていなければ数秒ごとに呼び直す
  //   beforeDelete(job, project)  ジョブを消す前に呼ぶ（関係するほかのジョブを消すなど）
  function projectApp(o) {
    const work = $("work");
    work.innerHTML = `
      <div id="pl" class="card">
        <h2>プロジェクト</h2>
        <p><input type="text" id="plName" placeholder="新しいプロジェクトの名前（例: 本社 12 月）" style="width:320px" maxlength="100">
           <button id="plCreate" class="primary">作る</button> <span id="plMsg" class="err"></span></p>
        <table id="plTable"><thead><tr><th>名前</th><th>${o.noun}</th><th>処理中</th><th>完了</th><th>失敗・中止</th><th>作った人</th><th>日時 (UTC)</th></tr></thead><tbody></tbody></table>
        <p class="muted">プロジェクトは会社のメンバー全員で共有されます。行をクリックすると開きます。</p>
      </div>
      <div id="pv" hidden>
        <p><a href="#" id="pvBack">← プロジェクト一覧</a></p>
        <div class="card">
          <h2 class="bar"><span id="pvName"></span><span id="pvExtra"></span><button id="pvRename">名前を変える</button><button id="pvDelete">プロジェクトを削除</button></h2>
          <div class="drop" id="drop">${o.noun}（${o.acceptText || "mp4"}）をここにドロップ（何本でも）、または <input type="file" id="file" accept="${o.accept}" multiple></div>
          <div id="optsSlot"></div>
          <p><button id="btnRun" class="primary" disabled>アップロードして解析</button> <button id="btnCancel" disabled>中止</button></p>
          <table id="queue" hidden><thead><tr><th>ファイル</th><th>大きさ</th><th>状態</th></tr></thead><tbody></tbody></table>
          <progress id="prog" value="0" max="1" hidden></progress>
          <div id="upMsg" class="muted"></div>
          <div class="muted">${o.note || ""}</div>
        </div>
        <div class="card">
          <h2 class="bar"><span>${o.noun}</span><button id="btnRefresh">更新</button></h2>
          <table id="jobs"><thead><tr><th>${o.noun}</th><th>状態</th><th>実行した人</th><th>日時 (UTC)</th><th></th></tr></thead><tbody></tbody></table>
          <p class="muted">行をクリックすると結果を表示します。「削除」は${o.noun}と結果をまとめて消します（走っていれば止めます）。</p>
        </div>
        <div class="card" id="detail" hidden></div>
      </div>`;
    if (o.optsEl) { $("optsSlot").appendChild(o.optsEl); o.optsEl.hidden = false; }

    let project = null, jobs = [], current = null, timer = null, busy = false;
    const ctl = {cancel: false};

    // ---- プロジェクト一覧 ----
    async function showList() {
      project = null; current = null; clearTimeout(timer);
      $("pl").hidden = false; $("pv").hidden = true;
      const ps = (await batch("project_list", {kind: o.kind, type: o.type})).projects;
      $("plTable").tBodies[0].innerHTML = ps.map((p) =>
        `<tr data-id="${p.project_id}"><td><b>${esc(p.name)}</b></td><td>${p.jobs}</td><td>${p.running || ""}</td><td>${p.succeeded || ""}</td>` +
        `<td>${p.failed || ""}</td><td>${esc(p.user)}</td><td>${esc(p.created_at)}</td></tr>`).join("") ||
        '<tr><td colspan="7" class="muted">まだありません。上で名前を入れて「作る」を押してください。</td></tr>';
      for (const tr of $("plTable").tBodies[0].rows) if (tr.dataset.id) tr.onclick = () => { location.hash = "p=" + tr.dataset.id; };
    }
    $("plCreate").onclick = async () => {
      $("plMsg").textContent = "";
      try {
        const r = await batch("project_create", {kind: o.kind, name: $("plName").value});
        $("plName").value = "";
        location.hash = "p=" + r.project_id;
      } catch (e) { $("plMsg").textContent = e.message === "bad name" ? "名前を入れてください（100 文字まで）" : e.message; }
    };
    $("plName").addEventListener("keydown", (e) => { if (e.key === "Enter") $("plCreate").click(); });

    // ---- 1 つのプロジェクト ----
    async function showProject(id) {
      const ps = (await batch("project_list", {kind: o.kind, type: o.type})).projects;
      project = ps.find((p) => p.project_id === id);
      if (!project) { location.hash = ""; return; }
      $("pl").hidden = true; $("pv").hidden = false;
      $("pvName").textContent = project.name;
      $("detail").hidden = true; current = null;
      await refresh();
    }
    $("pvBack").onclick = (e) => { e.preventDefault(); location.hash = ""; };
    $("pvRename").onclick = async () => {
      const n = prompt("新しい名前", project.name);
      if (n === null) return;
      try { await batch("project_rename", {project_id: project.project_id, name: n}); project.name = n.trim(); $("pvName").textContent = project.name; }
      catch (e) { alert(e.message === "bad name" ? "名前は 1〜100 文字で入れてください" : e.message); }
    };
    $("pvDelete").onclick = async () => {
      if (busy) { alert("アップロード中です。終わるか中止してから削除してください。"); return; }
      if (!confirm(`プロジェクト「${project.name}」と、その中の${o.noun} ${jobs.length} 本・結果を全部消します。元に戻せません。よろしいですか？`)) return;
      try { await batch("project_delete", {project_id: project.project_id}); location.hash = ""; }
      catch (e) { alert(e.message); }
    };
    $("pvExtra").onclick = (e) => {
      const b = e.target.closest("button[data-act]");
      if (b && o.onProjectButton) o.onProjectButton(b.dataset.act, project, jobs, b);
    };

    async function refresh() {
      if (!project) return;
      const pid = project.project_id;
      const js = (await batch("job_list", {project_id: pid, limit: 100})).jobs.filter((j) => j.type === o.type);
      if (!project || project.project_id !== pid) return;
      jobs = js;
      $("pvExtra").innerHTML = o.projectButtons ? o.projectButtons(project, jobs) : "";
      $("jobs").tBodies[0].innerHTML = jobs.map((j) =>
        `<tr data-id="${j.job_id}" class="${j.job_id === current ? "sel" : ""}"><td>${esc(j.filename)}</td>` +
        `<td class="st st-${esc(j.status)}">${esc(statusText[j.status] || j.status)}</td><td>${esc(j.user)}</td><td>${esc(j.created_at)}</td>` +
        `<td style="white-space:nowrap">${o.rowButtons ? o.rowButtons(j) : ""}` +
        (DONE.includes(j.status) ? "" : ` <button data-act="cancel">中止</button>`) + ` <button data-act="delete">削除</button></td></tr>`).join("") ||
        `<tr><td colspan="5" class="muted">まだありません。上から${o.noun}をアップロードしてください。</td></tr>`;
      for (const tr of $("jobs").tBodies[0].rows) {
        if (!tr.dataset.id) continue;
        tr.onclick = async (e) => {
          const id = tr.dataset.id, act = e.target.closest("button[data-act]")?.dataset.act;
          if (e.target.closest("a")) return;
          if (act === "cancel") return cancelJob(id);
          if (act === "delete") return deleteJob(id);
          show(id);
        };
      }
      if (jobs.some((j) => !DONE.includes(j.status))) {
        clearTimeout(refresh.t);
        refresh.t = setTimeout(() => { if (project && project.project_id === pid && !current) refresh(); }, 10000);
      }
    }
    $("btnRefresh").onclick = () => refresh();

    async function cancelJob(id) {
      try { await batch("job_cancel", {job_id: id}); } catch (e) { alert(e.message); }
      await refresh(); if (current === id) show(id);
    }
    async function deleteJob(id) {
      const j = jobs.find((x) => x.job_id === id);
      const running = j && !DONE.includes(j.status);
      if (!confirm(`「${j ? j.filename : id}」${running ? "の解析を止めて、" : "と"}結果を消します。元に戻せません。よろしいですか？`)) return;
      try {
        if (o.beforeDelete && j) await o.beforeDelete(j, project);   // 例: 地図に足した写真のジョブも消す
        await batch("job_delete", {job_id: id});
      } catch (e) { alert(e.message); }
      if (current === id) { current = null; clearTimeout(timer); $("detail").hidden = true; }
      refresh();
    }

    async function show(id) {
      clearTimeout(timer);
      current = id;
      for (const tr of $("jobs").tBodies[0].rows) tr.classList.toggle("sel", tr.dataset.id === id);
      const d = $("detail");
      d.hidden = false;
      let st;
      try { st = await batch("job_status", {job_id: id}); }
      catch (e) { d.innerHTML = '<span class="err">' + esc(e.message) + "</span>"; return; }
      if (current !== id) return;
      await o.detail(st.job, st, d);
      if (!DONE.includes(st.job.status))
        timer = setTimeout(() => { if (current === id) { show(id); refresh(); } }, o.pollMs || 5000);
      else refresh();
    }

    // ---- アップロード（何本でも。1 本ずつ送って、送れたものから解析を出す）----
    const setFiles = () => { $("btnRun").disabled = busy || !$("file").files.length; };
    $("file").onchange = setFiles;
    const drop = $("drop");
    drop.ondragover = (e) => { e.preventDefault(); drop.classList.add("over"); };
    drop.ondragleave = () => drop.classList.remove("over");
    drop.ondrop = (e) => { e.preventDefault(); drop.classList.remove("over"); if (!busy) { $("file").files = e.dataTransfer.files; setFiles(); } };
    $("btnCancel").onclick = () => { ctl.cancel = true; };

    $("btnRun").onclick = async () => {
      const files = [...$("file").files];
      if (!files.length || !project) return;
      const pid = project.project_id;
      let params;
      try { params = o.params(); } catch (e) { alert(e.message); return; }
      busy = true; ctl.cancel = false;
      $("btnRun").disabled = true; $("btnCancel").disabled = false; $("prog").hidden = false; $("queue").hidden = false;
      $("queue").tBodies[0].innerHTML = files.map((f, i) =>
        `<tr><td>${esc(f.name)}</td><td>${fmtSize(f.size)}</td><td id="q${i}" class="muted">待ち</td></tr>`).join("");
      let ok = 0;
      for (let i = 0; i < files.length; i++) {
        const f = files[i], cell = $("q" + i);
        if (ctl.cancel) { cell.textContent = "中止"; continue; }
        cell.textContent = "アップロード中"; cell.className = "st st-RUNNING";
        try {
          const uid = await upload(f, (sent, total, mbps) => {
            $("prog").value = sent / total;
            cell.textContent = `アップロード中 ${Math.floor(sent / total * 100)}%`;
            $("upMsg").textContent = `${i + 1} / ${files.length}: ${f.name}  ${fmtSize(sent)} / ${fmtSize(total)}（${mbps.toFixed(1)} MB/s）`;
          }, ctl);
          await batch("job_submit", {upload_id: uid, type: o.type, params, project_id: pid});
          cell.textContent = "解析を開始"; cell.className = "st st-SUCCEEDED";
          ok++;
          if (project && project.project_id === pid) refresh();
        } catch (e) {
          cell.textContent = "失敗: " + e.message; cell.className = "st st-FAILED";
        }
      }
      $("upMsg").textContent = `${ok} / ${files.length} 本の解析を始めました。` + (ctl.cancel ? "（中止しました）" : "");
      $("file").value = "";
      busy = false;
      $("btnCancel").disabled = true; $("prog").hidden = true; setFiles();
      if (project && project.project_id === pid) refresh();
    };

    // 閉じる・移るときにアップロード中なら確かめる
    window.addEventListener("beforeunload", (e) => { if (busy) { e.preventDefault(); e.returnValue = ""; } });

    const route = () => {
      const m = /^#p=([0-9a-f]{32})$/.exec(location.hash);
      if (busy && (!project || !m || m[1] !== project.project_id)) {
        if (!confirm("アップロード中です。止めて移りますか？")) { location.hash = project ? "p=" + project.project_id : ""; return; }
        ctl.cancel = true;
      }
      (m ? showProject(m[1]) : showList()).catch((e) => alert(e.message));
    };
    window.addEventListener("hashchange", route);
    route();
    return {refresh, show, project: () => project};
  }
})();

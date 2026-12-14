// lambda_batch_base の画面（C++、gradio_cpp）。Python 版は client/gradio_app.py（同じ画面・同じ API 名）。
//
// サーバ（ローカルでも Lambda でも）の API を lbb_client.hpp で呼ぶだけの画面:
// ログイン（ローカルアカウント / Safie）→ ファイルを送る → 解析を選んで実行 → 結果（CSV は表で）を見る・落とす。
//
//   cmake -DGRADIO_CPP_DIR=C:/prog/claude/gradio_cpp ...   で build/Release/gradio_app.exe ができる
//   LBB_BASE=http://127.0.0.1:8000 gradio_app                → http://127.0.0.1:7860
#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
#define CPPHTTPLIB_OPENSSL_SUPPORT  // Lambda の URL（https）にも話せるように。cpp/openssl の mbedtls 版
#endif
#include "gradio.hpp"
#include "lbb_client.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

namespace {

using gr::json;
namespace fs = std::filesystem;

std::string env_or(const char* k, const std::string& def)
{
    const char* v = std::getenv(k);
    return v && *v ? v : def;
}

lbb::Client client(const std::string& base, const std::string& token)
{
    if (token.empty()) throw gr::Error("先にログインしてください");
    return lbb::Client(base, token);
}

// ログインできたら (表示する文, 解析の種類の Dropdown, 種類の一覧)
std::tuple<std::string, json, json> who(const std::string& base, const std::string& token)
{
    json cfg = lbb::Client(base, token).config();
    const json& co = cfg["company"];
    std::string msg = "ログイン中: **" + cfg.value("user", "") + "**（会社: " +
                      (co.is_object() ? co.value("name", "") : std::string("なし。アップロードはできません")) + "）";
    json types = cfg.value("types", json::object());
    json choices = json::array();
    for (auto& [k, t] : types.items()) choices.push_back({t.value("title", k), k});
    // 既定は probe（どの環境でも動く）。サーバによって types の順は違う（C++ 版は名前順）
    json first = types.contains("probe") ? json("probe") : choices.empty() ? json(nullptr) : choices[0][1];
    return {msg, json(gr::update(first).set("choices", choices)), types};
}

std::string default_params(const json& types, const std::string& typ)
{
    json out = json::object();
    if (types.is_object() && types.contains(typ))
        for (auto& [k, v] : types[typ].value("params", json::object()).items()) out[k] = v.value("default", "");
    return out.dump();
}

// CSV（UTF-8、BOM 付きでもよい）を表に
gr::DataFrame read_csv(const std::string& path)
{
    std::ifstream f(gr::detail::u8path(path), std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s = s.substr(3);
    std::vector<std::vector<std::string>> rows(1);
    std::string cell;
    bool q = false;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (q) {
            if (c == '"' && i + 1 < s.size() && s[i + 1] == '"') cell += '"', i++;
            else if (c == '"') q = false;
            else cell += c;
        } else if (c == '"') {
            q = true;
        } else if (c == ',') {
            rows.back().push_back(cell), cell.clear();
        } else if (c == '\n') {
            rows.back().push_back(cell), cell.clear();
            rows.emplace_back();
        } else if (c != '\r') {
            cell += c;
        }
    }
    if (!cell.empty() || !rows.back().empty()) rows.back().push_back(cell);
    if (rows.back().empty()) rows.pop_back();
    gr::DataFrame df;
    if (rows.empty()) return df;
    df.headers = rows[0];
    for (size_t i = 1; i < rows.size(); i++) df.data.emplace_back(rows[i].begin(), rows[i].end());
    return df;
}

std::string temp_dir()
{
    std::random_device rd;
    fs::path d = fs::temp_directory_path() / ("lbb_" + std::to_string(rd()) + std::to_string(rd()));
    fs::create_directories(d);
    return gr::detail::u8str(d);
}

struct Results {
    std::vector<std::string> names;
    gr::FileData main;
    gr::DataFrame table;
};

// 結果のファイルを全部ローカルに落とす。主な結果は CSV があればそれ
Results fetch_results(const lbb::Client& c, const std::string& job_id)
{
    Results r;
    std::string d = temp_dir();
    std::string first;
    for (auto& f : c.files(job_id)) {
        std::string p = f["path"].get<std::string>();
        if (p == "job.json" || p == "status.json" || p == "log.txt" || f.value("size", 0LL) > (200LL << 20)) continue;
        std::string flat = p;
        for (auto& ch : flat)
            if (ch == '/') ch = '_';
        std::string dst = gr::detail::u8str(gr::detail::u8path(d) / gr::detail::u8path(flat));
        c.download(job_id, p, dst);
        r.names.push_back(p);
        if (first.empty()) first = dst;
        if (r.main.empty() && p.size() > 4 && p.substr(p.size() - 4) == ".csv") {
            r.table = read_csv(dst);
            r.main = gr::FileData::from_path(dst);
        }
    }
    if (r.main.empty() && !first.empty()) r.main = gr::FileData::from_path(first);
    return r;
}

std::string join(const std::vector<std::string>& v)
{
    std::string o;
    for (auto& s : v) o += (o.empty() ? "" : ", ") + s;
    return o;
}

std::string tail(const json& st)
{
    std::string l = st.contains("log") && st["log"].is_string() ? st["log"].get<std::string>() : "";
    return l.size() > 3000 ? l.substr(l.size() - 3000) : l;
}

}  // namespace

int main()
{
    const std::string BASE = env_or("LBB_BASE", "http://127.0.0.1:8000");

    gr::Blocks demo("lambda_batch_base");
    demo.add(gr::Markdown("# lambda_batch_base\nファイルを送って AWS Batch（ローカルでは手元のワーカー）で解析します。"));
    int token = demo.add(gr::State(""));
    int ticket = demo.add(gr::State(""));
    int types = demo.add(gr::State(json::object()));
    int base = demo.add(gr::Textbox("サーバ", 1, "", BASE));
    int me = demo.add(gr::Markdown("ログインしていません"));

    int user = -1, pw = -1, b_login = -1, b_safie = -1, safie_msg = -1, b_check = -1;
    int f = -1, typ = -1, params = -1, b_run = -1, log = -1, out_file = -1, out_table = -1;
    int b_list = -1, jobs = -1, job_id = -1, b_res = -1, j_log = -1, j_file = -1, j_table = -1;
    demo.tabs([&] {
        demo.tab("ログイン", [&] {
            demo.row([&] {
                demo.column([&] {
                    demo.add(gr::Markdown("### ローカルアカウント"));
                    user = demo.add(gr::Textbox("ユーザ"));
                    pw = demo.add(gr::Textbox("パスワード").set("type", "password"));
                    b_login = demo.add(gr::Button("ログイン", "primary"));
                });
                demo.column([&] {
                    demo.add(gr::Markdown("### Safie アカウント"));
                    b_safie = demo.add(gr::Button("Safie でログイン"));
                    safie_msg = demo.add(gr::Markdown(""));
                    b_check = demo.add(gr::Button("ログインを確認"));
                });
            });
        });
        demo.tab("解析", [&] {
            f = demo.add(gr::File("ファイル（数 GB まで）"));
            demo.row([&] {
                typ = demo.add(gr::Dropdown("解析の種類", {}).set("allow_custom_value", true));
                params = demo.add(gr::Textbox("パラメータ（JSON）", 1, "", "{}"));
            });
            b_run = demo.add(gr::Button("アップロードして実行", "primary"));
            log = demo.add(gr::Textbox("経過", 8));
            out_file = demo.add(gr::File("結果"));
            out_table = demo.add(gr::Dataframe("結果（CSV）"));
        });
        demo.tab("ジョブ", [&] {
            b_list = demo.add(gr::Button("一覧を更新"));
            jobs = demo.add(gr::Dataframe("ジョブ"));
            job_id = demo.add(gr::Textbox("job_id"));
            b_res = demo.add(gr::Button("結果を見る", "primary"));
            j_log = demo.add(gr::Textbox("ログ", 8));
            j_file = demo.add(gr::File("結果"));
            j_table = demo.add(gr::Dataframe("結果（CSV）"));
        });
    });

    demo.click(b_login,
               [](const std::string& base, const std::string& u, const std::string& p) {
                   try {
                       lbb::Client c(base);
                       std::string t = c.login(u, p);
                       auto [msg, dd, ty] = who(base, t);
                       return std::make_tuple(t, msg, dd, ty);
                   } catch (const lbb::ApiError& e) {
                       throw gr::Error(e.what());
                   }
               },
               {base, user, pw}, {token, me, typ, types}, "login");

    demo.click(b_safie,
               [](const std::string& base) {
                   auto [t, url] = lbb::Client(base).oauth_start();
                   return std::make_tuple(t, "[ここを開いて Safie でログイン](" + url +
                                                 ")。終わったら「ログインを確認」を押してください。");
               },
               {base}, {ticket, safie_msg}, "safie_start");

    demo.click(b_check,
               [](const std::string& base, const std::string& t) {
                   if (t.empty()) throw gr::Error("先に「Safie でログイン」を押してください");
                   lbb::Client c(base);
                   if (!c.oauth_poll(t)) throw gr::Error("まだログインが終わっていません");
                   auto [msg, dd, ty] = who(base, c.token);
                   return std::make_tuple(c.token, msg, dd, ty);
               },
               {base, ticket}, {token, me, typ, types}, "safie_check");

    demo.change(typ, [](const json& ty, const std::string& t) { return default_params(ty, t); }, {types, typ}, {params},
                "params");

    demo.click(b_run,
               [](const std::string& base, const std::string& tok, const gr::FileData& file, const std::string& t,
                  const std::string& ps, const gr::Progress& progress) {
                   lbb::Client c = client(base, tok);
                   if (file.empty() || file.path.empty()) throw gr::Error("ファイルを選んでください");
                   if (t.empty()) throw gr::Error("解析の種類を選んでください");
                   json pr = json::parse(ps.empty() ? "{}" : ps, nullptr, false);
                   if (pr.is_discarded() || !pr.is_object()) throw gr::Error("パラメータは JSON で書いてください");
                   try {
                       auto t0 = std::chrono::steady_clock::now();
                       std::string name = file.orig_name.empty() ? gr::detail::u8str(gr::detail::u8path(file.path).filename()) : file.orig_name;
                       json up = c.upload(file.path, name, [&](long long n, long long total) {
                           progress(0.3 * n / std::max(1LL, total),
                                    "アップロード " + std::to_string(n >> 20) + " / " + std::to_string(total >> 20) + " MB");
                       });
                       std::string jid = c.submit(up["upload_id"].get<std::string>(), t, pr);
                       double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                       char b[64];
                       std::snprintf(b, sizeof b, "%.1f", sec);
                       std::string lg = std::string("アップロード ") + b + " 秒。ジョブ " + jid;
                       json st;
                       std::string s;
                       for (;;) {
                           st = c.status(jid);
                           s = st["job"]["status"].get<std::string>();
                           json w = st.value("worker", json::object());
                           double frac = (double)w.value("step", 0) / std::max(1, w.value("steps", 1));
                           progress(0.3 + 0.6 * frac, "解析 " + s + " " + w.value("step_name", ""));
                           if (s == "SUCCEEDED" || s == "FAILED" || s == "CANCELLED") break;
                           std::this_thread::sleep_for(std::chrono::seconds(3));
                       }
                       lg += "\n状態: " + s + " " + st["job"].value("message", "") + "\n\n" + tail(st);
                       if (s != "SUCCEEDED") return std::make_tuple(lg, gr::FileData{}, gr::DataFrame{});
                       progress(0.95, "結果を取り出し中（S3 に出るまで最大 1 分ほど）");
                       Results r = fetch_results(c, jid);
                       return std::make_tuple(lg + "\n結果: " + join(r.names), r.main, r.table);
                   } catch (const lbb::ApiError& e) {
                       throw gr::Error(e.what());
                   }
               },
               {base, token, f, typ, params}, {log, out_file, out_table}, "run");

    demo.click(b_list,
               [](const std::string& base, const std::string& tok) {
                   lbb::Client c = client(base, tok);
                   try {
                       gr::DataFrame df;
                       df.headers = {"job_id", "種類", "状態", "実行した人", "作成", "メッセージ"};
                       for (auto& j : c.jobs())
                           df.data.push_back({j.value("job_id", ""), j.value("type", ""), j.value("status", ""),
                                              j.value("user", ""), j.contains("created_at") ? j["created_at"] : json(""),
                                              j.value("message", "")});
                       return df;
                   } catch (const lbb::ApiError& e) {
                       throw gr::Error(e.what());
                   }
               },
               {base, token}, {jobs}, "jobs");

    demo.click(b_res,
               [](const std::string& base, const std::string& tok, const std::string& jid) {
                   lbb::Client c = client(base, tok);
                   if (jid.empty()) throw gr::Error("ジョブを選んでください");
                   try {
                       json st = c.status(jid);
                       std::string s = st["job"]["status"].get<std::string>();
                       if (s != "SUCCEEDED") return std::make_tuple("状態: " + s + "\n\n" + tail(st), gr::FileData{}, gr::DataFrame{});
                       Results r = fetch_results(c, jid);
                       return std::make_tuple("状態: SUCCEEDED\n結果: " + join(r.names) + "\n\n" + tail(st), r.main, r.table);
                   } catch (const lbb::ApiError& e) {
                       throw gr::Error(e.what());
                   }
               },
               {base, token, job_id}, {j_log, j_file, j_table}, "results");

    gr::LaunchOptions opt;
    opt.host = env_or("GRADIO_HOST", "127.0.0.1");
    opt.port = std::atoi(env_or("GRADIO_PORT", "7860").c_str());
    opt.auto_port = false;
    demo.launch(opt);
}

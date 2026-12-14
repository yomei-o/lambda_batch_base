// 大きなファイルのアップロードと、解析ジョブ（AWS Batch）。Python 版は python/testsv_api_batch.py。
//
// アップロードはブラウザ／アプリから S3 へ直接（presigned URL のマルチパート）。
// このサーバ（Lambda）は URL を配るのと、最後に Complete するだけなので、
// Lambda の 6MB の上限や 15 分の上限に当たらない。
//
// S3 バケットは S3 Files で Lambda と Batch の両方に DATA_ROOT としてマウントされている前提。
// S3 キー k のファイルは DATA_ROOT/k に見える。ジョブのやりとりもそこで行う:
//     DATA_ROOT/jobs/<job_id>/job.json     サーバが書く（種類・パラメータ・入力）
//     DATA_ROOT/jobs/<job_id>/status.json  ワーカーが書く（state, step, message, ...）
//     DATA_ROOT/jobs/<job_id>/log.txt      ワーカーが書く
//     DATA_ROOT/jobs/<job_id>/out/...      結果
//     DATA_ROOT/jobs/<job_id>/cancel       止めてほしいときにサーバが置く
//
// STORAGE=local（S3_BUCKET が無いときの既定）では、S3 の代わりにこのサーバ自身が
// 署名付き URL を受けて DATA_ROOT に保存する。ローカルで全体を試すため。
//
// API（POST、Authorization: Bearer <token>）:
//   /api/batch/v0/config             保存先・パートの大きさ・ジョブの種類
//   /api/batch/v0/upload_create      {filename, size} → {upload_id, part_size, part_count}
//   /api/batch/v0/upload_urls        {upload_id, parts:[1,2,...]} → {urls:{"1":url,...}}
//   /api/batch/v0/upload_complete    {upload_id, parts:[{part, etag}]}
//   /api/batch/v0/upload_abort       {upload_id}
//   /api/batch/v0/upload_list        {skip, limit}
//   /api/batch/v0/upload_delete      {upload_id}
//   /api/batch/v0/job_submit         {upload_id, type, params:{}, [project_id]} → {job_id}
//   /api/batch/v0/job_list           {skip, limit, [project_id]}（各ジョブに入力の filename も付く）
//   /api/batch/v0/job_status         {job_id} → {job, status(status.json), log}
//   /api/batch/v0/job_cancel         {job_id}
//   /api/batch/v0/job_delete         {job_id}  走っていれば止め、結果と行を消す。入力はほかのジョブが使っていなければ消す
//   /api/batch/v0/project_create     {kind, name} → {project_id}   kind はアプリの名前（lpr, pano3d など）
//   /api/batch/v0/project_list       {kind, [type]} → {projects:[{project_id, name, jobs, running, succeeded, failed, ...}]}
//   /api/batch/v0/project_rename     {project_id, name}
//   /api/batch/v0/project_delete     {project_id}  中のジョブも全部 job_delete と同じように消す
//   /api/batch/v0/job_files          {job_id} → {files:[{path,size}]}
//   /api/batch/v0/job_file_url       {job_id, path} → {url}
// ファイルとジョブは会社（user.company が指す object の folder/company）ごと。同じ会社のメンバーは
// 全部見られて、解析も削除もできる。どの会社にも入っていないユーザは "not a member of any company"。
// S3 のキーは uploads/<会社の guid>/<upload_id>/<ファイル名>。
// ローカル保存モードだけ（トークン付き、Bearer なし）:
//   PUT /api/batch/v0/local/part?t=...   GET /api/batch/v0/local/file?t=...
//
// 環境変数: STORAGE(s3|local) S3_BUCKET AWS_REGION DATA_ROOT JOBS_SPEC PART_SIZE_MB
//           JOB_RUNNER(batch|local|none) BATCH_JOB_QUEUE BATCH_JOB_DEFINITION WORKER_CMD
//           APP_SECRET PUBLIC_BASE_URL
#ifndef API_BATCH_H_
#define API_BATCH_H_

#include <regex>
#include <thread>

#ifdef _WIN32
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "app_common.h"
#include "aws_client.h"
#include "database.h"
#include "lambda_server.h"
#include "model_job.h"
#include "model_object.h"
#include "model_project.h"
#include "model_upload.h"
#include "testsv_api_user.h"

namespace batch {

namespace fs = std::filesystem;

static const long long MiB = 1024LL * 1024LL;
static const int MAX_PARTS = 10000;
static const int MAX_URLS_PER_CALL = 1000;

// ---- 設定 ----
inline std::string storage() { return app::env("STORAGE", awsc::bucket().empty() ? "local" : "s3"); }
inline bool is_s3() { return storage() == "s3"; }
inline fs::path data_root() { return fs::path(app::env("DATA_ROOT", "data")); }
inline std::string runner()
{
    return app::env("JOB_RUNNER", app::env("BATCH_JOB_QUEUE").empty() ? "local" : "batch");
}
inline long long default_part_size() { return std::max(5LL, atoll(app::env("PART_SIZE_MB", "16").c_str())) * MiB; }
inline int url_expires() { return atoi(app::env("UPLOAD_URL_EXPIRES", "21600").c_str()); }

inline const json& jobs_spec()
{
    static const json spec = [] {
        std::vector<std::string> cand;
        std::string e = app::env("JOBS_SPEC");
        if (!e.empty()) cand.push_back(e);
        cand.push_back("spec/jobs.json");
        cand.push_back("../spec/jobs.json");
        for (auto& c : cand) {
            json j = app::read_json_file(c);
            if (j.is_object() && j.contains("types")) {
                fprintf(stderr, "batch: job types from %s\n", c.c_str());
                return j;
            }
        }
        fprintf(stderr, "batch: spec/jobs.json not found\n");
        return json{{"types", json::object()}};
    }();
    return spec;
}


// ---- DB ----
inline void create_tables(sql::connection& db)
{
#ifdef USE_MYSQL
    const char* id = "id int PRIMARY KEY AUTO_INCREMENT";
#else
    const char* id = "id INTEGER PRIMARY KEY AUTOINCREMENT";
#endif
    db.execute(std::string("CREATE TABLE IF NOT EXISTS upload (") + id +
               ", upload_id TEXT NOT NULL, user TEXT NOT NULL, company TEXT, filename TEXT NOT NULL, s3key TEXT NOT NULL,"
               " size BIGINT NOT NULL, part_size BIGINT NOT NULL, mpu_id TEXT, status TEXT NOT NULL,"
               " created_at TEXT NOT NULL, updated_at TEXT NOT NULL)");
    db.execute(std::string("CREATE TABLE IF NOT EXISTS job (") + id +
               ", job_id TEXT NOT NULL, user TEXT NOT NULL, company TEXT, upload_id TEXT NOT NULL, type TEXT NOT NULL,"
               " params TEXT, status TEXT NOT NULL, message TEXT, runner_id TEXT,"
               " created_at TEXT NOT NULL, updated_at TEXT NOT NULL)");
    db.execute(std::string("CREATE TABLE IF NOT EXISTS project (") + id +
               ", project_id TEXT NOT NULL, company TEXT NOT NULL, kind TEXT NOT NULL, name TEXT NOT NULL,"
               " user TEXT NOT NULL, status TEXT NOT NULL, created_at TEXT NOT NULL, updated_at TEXT NOT NULL)");
    db.execute(std::string("CREATE TABLE IF NOT EXISTS project_job (") + id +
               ", project_id TEXT NOT NULL, job_id TEXT NOT NULL)");
    // company 列が無かったころの表には足す（あればエラーになるので無視）
    for (const char* t : {"upload", "job"}) {
        try {
            db.execute(std::string("ALTER TABLE ") + t + " ADD COLUMN company TEXT");
        } catch (...) {
        }
    }
}

template <typename Row>
inline json upload_json(const Row& r)
{
    return {{"upload_id", std::string(r.uploadId)}, {"filename", std::string(r.filename)},
            {"user", std::string(r.user)},
            {"key", std::string(r.s3Key)},          {"size", (long long)r.size},
            {"part_size", (long long)r.partSize},   {"status", std::string(r.status)},
            {"created_at", std::string(r.createdAt)}, {"updated_at", std::string(r.updatedAt)}};
}

template <typename Row>
inline json job_json(const Row& r)
{
    json params = json::object();
    try {
        params = json::parse(std::string(r.params));
    } catch (...) {
    }
    return {{"job_id", std::string(r.jobId)},     {"upload_id", std::string(r.uploadId)},
            {"user", std::string(r.user)},
            {"type", std::string(r.type)},         {"params", params},
            {"status", std::string(r.status)},     {"message", std::string(r.message)},
            {"runner_id", std::string(r.runnerId)}, {"created_at", std::string(r.createdAt)},
            {"updated_at", std::string(r.updatedAt)}};
}

inline json find_upload(sql::connection& db, const std::string& co, const std::string& upload_id)
{
    const auto tab = test::upload::Upload{};
    for (const auto& r : db(select(all_of(tab)).from(tab).where(tab.uploadId == upload_id and tab.company == co))) {
        json j = upload_json(r);
        j["mpu_id"] = std::string(r.mpuId);
        return j;
    }
    return nullptr;
}

inline json find_job(sql::connection& db, const std::string& co, const std::string& job_id)
{
    const auto tab = test::job::Job{};
    for (const auto& r : db(select(all_of(tab)).from(tab).where(tab.jobId == job_id and tab.company == co)))
        return job_json(r);
    return nullptr;
}

inline void set_upload_status(sql::connection& db, const std::string& upload_id, const std::string& st)
{
    const auto tab = test::upload::Upload{};
    db(update(tab).set(tab.status = st, tab.updatedAt = app::now_str()).where(tab.uploadId == upload_id));
}

inline void set_job_status(sql::connection& db, const std::string& job_id, const std::string& st,
                           const std::string& msg)
{
    const auto tab = test::job::Job{};
    db(update(tab).set(tab.status = st, tab.message = msg, tab.updatedAt = app::now_str())
           .where(tab.jobId == job_id));
}

// ---- 共通 ----
inline json fail(const std::string& msg) { return {{"status", "fail"}, {"message", msg}}; }

// 呼び出し元のユーザと会社。err が空でなければそれを返して断る
struct Who {
    std::string user, company, company_name, err;
};

// 会社 = object の folder/company（admin_company.html で作るもの）。名前も返す
inline bool find_company(sql::connection& db, const std::string& guid, std::string& name)
{
    if (guid.empty()) return false;
    const auto tab = test::object::Object{};
    for (const auto& r : db(select(tab.name).from(tab).where(tab.guid == guid and tab.type == "folder" and
                                                              tab.subtype == "company" and tab.enable == "enabled"))) {
        name = r.name.is_null() ? "" : std::string(r.name);
        return true;
    }
    return false;
}

inline Who who(sql::connection& db, const std::string& auth, bool need_company = true)
{
    Who w;
    json u = user::get_sessioned_user(db, auth);
    if (!u.is_object() || u.value("user", "").empty()) {
        w.err = "not logged in";
        return w;
    }
    w.user = u["user"];
    std::string c = u.contains("company") && u["company"].is_string() ? u["company"].get<std::string>() : "";
    if (find_company(db, c, w.company_name)) w.company = c;
    else if (need_company) w.err = "not a member of any company";
    return w;
}

inline bool get_id(const json& p, const char* name, std::string& out)
{
    if (!p.is_object() || !p.contains(name) || !p[name].is_string()) return false;
    out = p[name].get<std::string>();
    if (out.size() != 32) return false;
    for (char c : out)
        if (!isxdigit((unsigned char)c)) return false;
    return true;
}

inline void skip_limit(const json& p, int& skip, int& limit)
{
    skip = 0;
    limit = 100;
    try {
        if (p.contains("skip")) skip = std::max(0, p["skip"].is_string() ? atoi(p["skip"].get<std::string>().c_str()) : p["skip"].get<int>());
        if (p.contains("limit")) limit = p["limit"].is_string() ? atoi(p["limit"].get<std::string>().c_str()) : p["limit"].get<int>();
    } catch (...) {
    }
    if (limit < 1 || limit > 100) limit = 100;
}

inline fs::path parts_dir(const std::string& upload_id) { return data_root() / ".parts" / upload_id; }
inline fs::path job_dir(const std::string& job_id) { return data_root() / "jobs" / job_id; }

// ---- プロジェクト・削除の下まわり ----
inline bool find_project(sql::connection& db, const std::string& co, const std::string& project_id)
{
    const auto tab = test::project::Project{};
    for (const auto& r : db(select(tab.id).from(tab).where(tab.projectId == project_id and tab.company == co and
                                                           tab.status == "active"))) {
        (void)r;
        return true;
    }
    return false;
}

inline bool valid_kind(const std::string& k)
{
    if (k.empty() || k.size() > 32) return false;
    for (char c : k)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

// プロジェクト名: 前後の空白を除いて 1〜100 文字（UTF-8 の文字数）、制御文字なし
inline bool get_name(const json& p, std::string& out)
{
    if (!p.is_object() || !p.contains("name") || !p["name"].is_string()) return false;
    std::string v = p["name"];
    const char* ws = " \t\r\n\f\v";
    size_t b = v.find_first_not_of(ws), e = v.find_last_not_of(ws);
    if (b == std::string::npos) return false;
    v = v.substr(b, e - b + 1);
    size_t n = 0;
    for (unsigned char c : v) {
        if (c < 32 || c == 127) return false;
        if ((c & 0xC0) != 0x80) n++;
    }
    if (n < 1 || n > 100) return false;
    out = v;
    return true;
}

// アップロードしたファイルを消す。エラーなら文字列
inline std::string remove_upload_file(const json& up)
{
    if (is_s3()) {
        std::string err;
        if (!awsc::s3_delete(up["key"], err)) return "s3: " + err;
        return "";
    }
    std::error_code ec;
    fs::remove(data_root() / up["key"].get<std::string>(), ec);
    return "";
}

inline void cancel_job_files(const json& job)
{
    app::write_file(job_dir(job["job_id"]) / "cancel", app::now_str());
    if (runner() == "batch" && !job.value("runner_id", "").empty() && job["runner_id"] != "local") {
        std::string err;
        awsc::batch_terminate(job["runner_id"], "cancelled by user", err);
    }
}

inline bool is_terminal(const std::string& s);
inline json refresh_job(sql::connection& db, json job);

// フォルダを消す。消せないもの（Windows で開かれているファイルなど）があっても残りは消す（Python の rmtree(ignore_errors=True) と同じ）
inline void remove_tree(const fs::path& dir)
{
    std::error_code ec;
    if (fs::remove_all(dir, ec) != (std::uintmax_t)-1 && !ec) return;
    std::vector<fs::path> v;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) v.push_back(it->path());
    for (auto& p : v) {
        std::error_code e2;
        if (fs::is_directory(p, e2)) remove_tree(p);
        else fs::remove(p, e2);
    }
    fs::remove(dir, ec);
}

// ジョブを消す: 走っていれば止め、結果のフォルダと行を消す。入力のファイルは、ほかのジョブが使っていなければ消す
inline void delete_job(sql::connection& db, const std::string& co, const json& job)
{
    std::string job_id = job["job_id"], upload_id = job["upload_id"];
    bool running = !is_terminal(job["status"]);
    if (running) cancel_job_files(job);
    remove_tree(job_dir(job_id));
    if (running)  // まだ動いているワーカーが止まるように、中止の印だけ置き直す
        app::write_file(job_dir(job_id) / "cancel", app::now_str());
    const auto pj = test::project::ProjectJob{};
    db(remove_from(pj).where(pj.jobId == job_id));
    const auto tab = test::job::Job{};
    db(remove_from(tab).where(tab.jobId == job_id and tab.company == co));
    bool used = false;
    for (const auto& r : db(select(tab.id).from(tab).where(tab.uploadId == upload_id and tab.company == co))) {
        (void)r;
        used = true;
        break;
    }
    if (!used) {
        json up = find_upload(db, co, upload_id);
        if (!up.is_null() && up["status"] == "done" && remove_upload_file(up).empty())
            set_upload_status(db, upload_id, "deleted");
    }
}

// プロジェクトに入っているジョブの job_id
inline std::vector<std::string> project_job_ids(sql::connection& db, const std::string& project_id)
{
    const auto pj = test::project::ProjectJob{};
    std::vector<std::string> v;
    for (const auto& r : db(select(pj.jobId).from(pj).where(pj.projectId == project_id))) v.push_back(r.jobId);
    return v;
}

// ---- API: 設定 ----
inline json api_config(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth, false);
    if (!w.err.empty()) return fail(w.err);
    json types = json::object();
    for (auto& el : jobs_spec()["types"].items()) {
        json params = json::object();
        if (el.value().contains("params"))
            for (auto& pe : el.value()["params"].items())
                params[pe.key()] = {{"default", pe.value().value("default", "")},
                                    {"title", pe.value().value("title", pe.key())}};
        types[el.key()] = {{"title", el.value().value("title", el.key())}, {"params", params}};
        if (el.value().contains("viewer") && el.value()["viewer"].is_string()) types[el.key()]["viewer"] = el.value()["viewer"];
    }
    return {{"status", "success"},
            {"storage", storage()},
            {"runner", runner()},
            {"part_size", default_part_size()},
            {"user", w.user},
            {"company", w.company.empty() ? json(nullptr) : json{{"id", w.company}, {"name", w.company_name}}},
            {"types", types}};
}

// ---- API: アップロード ----
inline json api_upload_create(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    if (!p.is_object() || !p.contains("filename") || !p["filename"].is_string()) return fail("filename is required");
    if (!p.contains("size") || !p["size"].is_number_integer()) return fail("size is required");
    std::string filename = p["filename"].get<std::string>();
    long long size = p["size"].get<long long>();
    if (filename.empty() || filename.size() > 255) return fail("bad filename");
    if (size <= 0 || size > 5LL * 1024 * 1024 * MiB) return fail("bad size");

    long long ps = default_part_size();
    if ((size + ps - 1) / ps > MAX_PARTS) ps = ((size + MAX_PARTS - 1) / MAX_PARTS + MiB - 1) / MiB * MiB;
    int count = (int)((size + ps - 1) / ps);

    std::string upload_id = app::random_hex(16);
    std::string key = "uploads/" + co + "/" + upload_id + "/" + app::safe_filename(filename);
    std::string mpu;
    if (is_s3()) {
        std::string err;
        mpu = awsc::s3_create_multipart(key, err);
        if (mpu.empty()) return fail("s3: " + err);
    } else {
        std::error_code ec;
        fs::create_directories(parts_dir(upload_id), ec);
        mpu = "local";
    }
    const auto tab = test::upload::Upload{};
    std::string now = app::now_str();
    db(insert_into(tab).set(tab.uploadId = upload_id, tab.user = us, tab.company = co, tab.filename = filename, tab.s3Key = key,
                            tab.size = size, tab.partSize = ps, tab.mpuId = mpu, tab.status = "uploading",
                            tab.createdAt = now, tab.updatedAt = now));
    return {{"status", "success"}, {"upload_id", upload_id}, {"key", key}, {"part_size", ps}, {"part_count", count}};
}

inline json api_upload_urls(json& p, std::string auth, const httplib::Request& req)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string upload_id;
    if (!get_id(p, "upload_id", upload_id)) return fail("upload_id is required");
    json up = find_upload(db, co, upload_id);
    if (up.is_null()) return fail("no such upload");
    if (up["status"] != "uploading") return fail("upload is not in progress");
    long long size = up["size"], ps = up["part_size"];
    int count = (int)((size + ps - 1) / ps);
    if (!p.contains("parts") || !p["parts"].is_array()) return fail("parts is required");
    if (p["parts"].size() > (size_t)MAX_URLS_PER_CALL) return fail("too many parts in one call");
    json urls = json::object();
    int exp = url_expires();
    for (auto& v : p["parts"]) {
        if (!v.is_number_integer()) return fail("bad part number");
        int n = v.get<int>();
        if (n < 1 || n > count) return fail("bad part number");
        if (is_s3()) {
            urls[std::to_string(n)] = awsc::s3_presign_part(up["key"], up["mpu_id"], n, exp);
        } else {
            json t = {{"k", "p"}, {"u", upload_id}, {"n", n}, {"e", (long long)time(NULL) + exp}};
            urls[std::to_string(n)] = app::base_url(req) + "/api/batch/v0/local/part?t=" + app::make_token(t);
        }
    }
    return {{"status", "success"}, {"urls", urls}, {"expires", exp}};
}

inline json api_upload_complete(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string upload_id;
    if (!get_id(p, "upload_id", upload_id)) return fail("upload_id is required");
    json up = find_upload(db, co, upload_id);
    if (up.is_null()) return fail("no such upload");
    if (up["status"] != "uploading") return fail("upload is not in progress");
    long long size = up["size"], ps = up["part_size"];
    int count = (int)((size + ps - 1) / ps);
    if (!p.contains("parts") || !p["parts"].is_array()) return fail("parts is required");
    std::vector<std::pair<int, std::string>> parts;
    for (auto& v : p["parts"]) {
        if (!v.is_object() || !v.contains("part") || !v["part"].is_number_integer() || !v.contains("etag") ||
            !v["etag"].is_string())
            return fail("bad parts");
        parts.push_back({v["part"].get<int>(), v["etag"].get<std::string>()});
    }
    std::sort(parts.begin(), parts.end());
    if ((int)parts.size() != count) return fail("parts are missing");
    for (int i = 0; i < count; i++)
        if (parts[i].first != i + 1) return fail("parts are missing");

    std::string key = up["key"];
    if (is_s3()) {
        std::string err;
        if (!awsc::s3_complete_multipart(key, up["mpu_id"], parts, err)) return fail("s3: " + err);
        long long got = awsc::s3_head_size(key, err);
        if (got != size) return fail("size mismatch after upload (" + std::to_string(got) + ")");
    } else {
        // パートの ETag を確かめてから順につなぐ
        fs::path dir = parts_dir(upload_id);
        for (auto& pt : parts) {
            std::string data;
            if (!app::read_file(dir / std::to_string(pt.first), data)) return fail("part " + std::to_string(pt.first) + " is missing");
            std::string etag = pt.second;
            if (!etag.empty() && etag.front() == '"') etag = etag.substr(1, etag.size() - 2);
            if (etag != app::sha256_hex(data).substr(0, 32)) return fail("etag mismatch at part " + std::to_string(pt.first));
        }
        fs::path dst = data_root() / key;
        std::error_code ec;
        fs::create_directories(dst.parent_path(), ec);
        fs::path tmp = dst;
        tmp += ".part";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) return fail("cannot write");
            std::vector<char> buf(1 << 20);
            for (auto& pt : parts) {
                std::ifstream in(dir / std::to_string(pt.first), std::ios::binary);
                while (in) {
                    in.read(buf.data(), (std::streamsize)buf.size());
                    out.write(buf.data(), in.gcount());
                }
            }
        }
        if ((long long)fs::file_size(tmp, ec) != size) {
            fs::remove(tmp, ec);
            return fail("size mismatch after upload");
        }
        fs::rename(tmp, dst, ec);
        fs::remove_all(dir, ec);
        if (ec) return fail("cannot finalize");
    }
    set_upload_status(db, upload_id, "done");
    json res = {{"status", "success"}};
    res["upload"] = find_upload(db, co, upload_id);
    res["upload"].erase("mpu_id");
    return res;
}

inline json api_upload_abort(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string upload_id;
    if (!get_id(p, "upload_id", upload_id)) return fail("upload_id is required");
    json up = find_upload(db, co, upload_id);
    if (up.is_null()) return fail("no such upload");
    if (up["status"] != "uploading") return fail("upload is not in progress");
    if (is_s3()) {
        std::string err;
        if (!awsc::s3_abort_multipart(up["key"], up["mpu_id"], err)) return fail("s3: " + err);
    } else {
        std::error_code ec;
        fs::remove_all(parts_dir(upload_id), ec);
    }
    set_upload_status(db, upload_id, "aborted");
    return {{"status", "success"}};
}

inline json api_upload_list(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    int skip, limit;
    skip_limit(p, skip, limit);
    const auto tab = test::upload::Upload{};
    json list = json::array();
    for (const auto& r : db(select(all_of(tab)).from(tab).where(tab.company == co and tab.status != "deleted")
                                .order_by(tab.id.desc()).offset((size_t)skip).limit((size_t)limit)))
        list.push_back(upload_json(r));
    return {{"status", "success"}, {"uploads", list}};
}

inline json api_upload_delete(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string upload_id;
    if (!get_id(p, "upload_id", upload_id)) return fail("upload_id is required");
    json up = find_upload(db, co, upload_id);
    if (up.is_null() || up["status"] == "deleted") return fail("no such upload");
    if (up["status"] == "uploading") return fail("abort the upload first");
    std::string err = remove_upload_file(up);
    if (!err.empty()) return fail(err);
    set_upload_status(db, upload_id, "deleted");
    return {{"status", "success"}};
}

// ---- ジョブの実行 ----
#ifndef _WIN32
// 子プロセスを待つ（ゾンビを残さない）
inline void reap_children()
{
    static std::once_flag once;
    std::call_once(once, [] { signal(SIGCHLD, SIG_IGN); });
}
#endif

inline std::vector<std::string> split_ws(const std::string& s)
{
    std::vector<std::string> v;
    std::istringstream ss(s);
    std::string w;
    while (ss >> w) v.push_back(w);
    return v;
}

// ローカルでワーカーを別プロセスで起動する（WORKER_CMD + --data-root DATA_ROOT --job ID）
inline bool start_local_worker(const std::string& job_id, std::string& err)
{
    std::string cmd = app::env("WORKER_CMD");
    if (cmd.empty()) {
        err = "WORKER_CMD is not set";
        return false;
    }
    std::vector<std::string> args = split_ws(cmd);
    args.push_back("--data-root");
    args.push_back(fs::absolute(data_root()).string());
    args.push_back("--job");
    args.push_back(job_id);
#ifdef _WIN32
    std::vector<std::string> quoted;
    for (auto& a : args) quoted.push_back("\"" + a + "\"");
    std::vector<const char*> argv;
    for (auto& a : quoted) argv.push_back(a.c_str());
    argv.push_back(nullptr);
    intptr_t r = _spawnvp(_P_NOWAIT, args[0].c_str(), argv.data());
    if (r == -1) {
        err = "cannot start worker: " + args[0];
        return false;
    }
#else
    reap_children();
    pid_t pid = fork();
    if (pid < 0) {
        err = "fork failed";
        return false;
    }
    if (pid == 0) {
        setsid();
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
#endif
    return true;
}

inline json api_job_submit(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string upload_id;
    if (!get_id(p, "upload_id", upload_id)) return fail("upload_id is required");
    json up = find_upload(db, co, upload_id);
    if (up.is_null() || up["status"] != "done") return fail("upload is not complete");
    std::string type = p.is_object() ? p.value("type", "") : "";
    const json& types = jobs_spec()["types"];
    if (type.empty() || !types.contains(type)) return fail("unknown job type");
    const json& spec = types[type];

    // パラメータ: 宣言されたものだけ、pattern に合う値だけ
    json given = (p.contains("params") && p["params"].is_object()) ? p["params"] : json::object();
    json params = json::object();
    json decl = spec.contains("params") ? spec["params"] : json::object();
    for (auto& el : given.items())
        if (!decl.contains(el.key())) return fail("unknown parameter: " + el.key());
    for (auto& el : decl.items()) {
        std::string v = el.value().value("default", "");
        if (given.contains(el.key())) {
            const json& g = given[el.key()];
            if (g.is_string()) v = g.get<std::string>();
            else if (g.is_number() || g.is_boolean()) v = g.dump();
            else return fail("bad parameter: " + el.key());
        }
        std::string pat = el.value().value("pattern", "^[A-Za-z0-9._:-]{0,64}$");
        if (!std::regex_match(v, std::regex(pat))) return fail("bad parameter: " + el.key());
        // "job_type": 値は同じ会社の、その種類の、完了したジョブの job_id（例: 写真を足す先の地図）
        if (el.value().contains("job_type") && el.value()["job_type"].is_string() && !el.value()["job_type"].get<std::string>().empty()) {
            json ref = json::object({{"v", v}});
            std::string rid;
            json found = get_id(ref, "v", rid) ? find_job(db, co, rid) : json(nullptr);
            if (!found.is_null()) found = refresh_job(db, found);
            if (found.is_null() || found["type"] != el.value()["job_type"] || found["status"] != "SUCCEEDED")
                return fail("bad parameter: " + el.key());
        }
        params[el.key()] = v;
    }
    std::string project_id;
    if (p.contains("project_id") && !(p["project_id"].is_null() || p["project_id"] == "")) {
        if (!get_id(p, "project_id", project_id) || !find_project(db, co, project_id)) return fail("no such project");
    }

    std::string job_id = app::random_hex(16);
    std::string now = app::now_str();
    json job = {{"job_id", job_id},           {"type", type},          {"params", params},
                {"input", up["key"]},         {"input_size", up["size"]}, {"filename", up["filename"]},
                {"user", us}, {"company", co}, {"created_at", now}};
    if (!app::write_file(job_dir(job_id) / "job.json", job.dump(2))) return fail("cannot write job.json");

    const auto tab = test::job::Job{};
    db(insert_into(tab).set(tab.jobId = job_id, tab.user = us, tab.company = co, tab.uploadId = upload_id, tab.type = type,
                            tab.params = params.dump(), tab.status = "SUBMITTED", tab.message = "",
                            tab.runnerId = "", tab.createdAt = now, tab.updatedAt = now));
    if (!project_id.empty()) {
        const auto pj = test::project::ProjectJob{};
        db(insert_into(pj).set(pj.projectId = project_id, pj.jobId = job_id));
    }

    std::string err, runner_id;
    std::string r = runner();
    bool ok = true;
    if (r == "batch") {
        // jobs.json の "batch": "gpu" なら BATCH_JOB_QUEUE_GPU / BATCH_JOB_DEFINITION_GPU（無ければ既定のもの）
        std::string sfx = spec.contains("batch") && spec["batch"].is_string() ? spec["batch"].get<std::string>() : "";
        for (auto& c : sfx) c = isalnum((unsigned char)c) ? (char)toupper((unsigned char)c) : '_';
        std::string queue = sfx.empty() ? "" : app::env(("BATCH_JOB_QUEUE_" + sfx).c_str());
        std::string jdef = sfx.empty() ? "" : app::env(("BATCH_JOB_DEFINITION_" + sfx).c_str());
        if (queue.empty()) queue = app::env("BATCH_JOB_QUEUE");
        if (jdef.empty()) jdef = app::env("BATCH_JOB_DEFINITION");
        runner_id = awsc::batch_submit("job-" + job_id, queue, jdef, {{"job_id", job_id}}, err);
        ok = !runner_id.empty();
    } else if (r == "local") {
        ok = start_local_worker(job_id, err);
        runner_id = "local";
    }
    if (!ok) {
        set_job_status(db, job_id, "FAILED", "submit: " + err);
        return fail("submit: " + err);
    }
    db(update(tab).set(tab.runnerId = runner_id).where(tab.jobId == job_id));
    return {{"status", "success"}, {"job_id", job_id}, {"runner_id", runner_id}};
}

static const char* TERMINAL[] = {"SUCCEEDED", "FAILED", "CANCELLED"};
inline bool is_terminal(const std::string& s)
{
    for (auto t : TERMINAL)
        if (s == t) return true;
    return false;
}

// status.json（とBatch）を見て DB の状態を進める
inline json refresh_job(sql::connection& db, json job)
{
    std::string st = job["status"];
    if (is_terminal(st)) return job;
    json s = app::read_json_file(job_dir(job["job_id"]) / "status.json");
    std::string nst = st, msg = job.value("message", "");
    if (s.is_object() && s.contains("state")) {
        nst = s.value("state", st);
        msg = s.value("message", msg);
    } else if (!job.value("runner_id", "").empty() && job["runner_id"] != "local" && runner() == "batch") {
        // ワーカーがまだ（またはついに）何も書いていない。コンテナが起動できなかったときなど
        std::string err;
        json d = awsc::batch_describe(job["runner_id"], err);
        if (d.is_object() && d["status"] == "FAILED") {
            nst = "FAILED";
            msg = "batch: " + d.value("statusReason", "");
        } else if (d.is_object() && (d["status"] == "STARTING" || d["status"] == "RUNNING")) {
            nst = "STARTING";   // コンテナは動き出したが、ワーカーはまだ status.json を書いていない
        }   // SUBMITTED / PENDING / RUNNABLE のあいだは今のまま（戻さない）
    }
    if (nst != st || msg != job.value("message", "")) {
        set_job_status(db, job["job_id"], nst, msg);
        job["status"] = nst;
        job["message"] = msg;
    }
    return job;
}

inline json api_job_list(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    int skip, limit;
    skip_limit(p, skip, limit);
    const auto tab = test::job::Job{};
    std::vector<json> jobs;
    if (p.contains("project_id") && !(p["project_id"].is_null() || p["project_id"] == "")) {
        std::string project_id;
        if (!get_id(p, "project_id", project_id) || !find_project(db, co, project_id)) return fail("no such project");
        std::vector<std::string> ids = project_job_ids(db, project_id);
        if (!ids.empty())
            for (const auto& r : db(select(all_of(tab)).from(tab).where(tab.company == co and tab.jobId.in(sqlpp::value_list(ids)))
                                        .order_by(tab.id.desc()).offset((size_t)skip).limit((size_t)limit)))
                jobs.push_back(job_json(r));
    } else {
        for (const auto& r : db(select(all_of(tab)).from(tab).where(tab.company == co)
                                    .order_by(tab.id.desc()).offset((size_t)skip).limit((size_t)limit)))
            jobs.push_back(job_json(r));
    }
    json list = json::array();
    for (auto& j : jobs) {
        json up = find_upload(db, co, j["upload_id"]);
        json r = refresh_job(db, j);
        r["filename"] = up.is_null() ? "" : up.value("filename", "");
        list.push_back(r);
    }
    return {{"status", "success"}, {"jobs", list}};
}

inline json api_job_status(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string job_id;
    if (!get_id(p, "job_id", job_id)) return fail("job_id is required");
    json job = find_job(db, co, job_id);
    if (job.is_null()) return fail("no such job");
    job = refresh_job(db, job);
    json up = find_upload(db, co, job["upload_id"]);
    job["filename"] = up.is_null() ? "" : up.value("filename", "");
    json st = app::read_json_file(job_dir(job_id) / "status.json");
    return {{"status", "success"},
            {"job", job},
            {"worker", st.is_null() ? json::object() : st},
            {"log", app::tail_file(job_dir(job_id) / "log.txt", 16 * 1024)}};
}

inline json api_job_cancel(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string job_id;
    if (!get_id(p, "job_id", job_id)) return fail("job_id is required");
    json job = find_job(db, co, job_id);
    if (job.is_null()) return fail("no such job");
    if (is_terminal(job["status"])) return fail("job has already finished");
    cancel_job_files(job);
    set_job_status(db, job_id, "CANCELLED", "cancelled by user");
    return {{"status", "success"}};
}

inline json api_job_delete(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string job_id;
    if (!get_id(p, "job_id", job_id)) return fail("job_id is required");
    json job = find_job(db, co, job_id);
    if (job.is_null()) return fail("no such job");
    delete_job(db, co, job);
    return {{"status", "success"}};
}

// ---- プロジェクト: 会社の中で、種類（kind。例 lpr / pano3d）ごとにジョブをまとめる ----
inline json api_project_create(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string kind = p.is_object() && p.contains("kind") && p["kind"].is_string() ? p["kind"].get<std::string>() : "";
    if (!valid_kind(kind)) return fail("bad kind");
    std::string name;
    if (!get_name(p, name)) return fail("bad name");
    std::string project_id = app::random_hex(16), now = app::now_str();
    const auto tab = test::project::Project{};
    db(insert_into(tab).set(tab.projectId = project_id, tab.company = co, tab.kind = kind, tab.name = name,
                            tab.user = us, tab.status = "active", tab.createdAt = now, tab.updatedAt = now));
    return {{"status", "success"}, {"project_id", project_id}};
}

inline json api_project_list(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string kind = p.is_object() && p.contains("kind") && p["kind"].is_string() ? p["kind"].get<std::string>() : "";
    if (!valid_kind(kind)) return fail("bad kind");
    const auto tab = test::project::Project{};
    std::vector<json> rows;
    for (const auto& r : db(select(all_of(tab)).from(tab).where(tab.company == co and tab.kind == kind and
                                                                tab.status == "active").order_by(tab.id.desc())))
        rows.push_back({{"project_id", std::string(r.projectId)}, {"kind", std::string(r.kind)},
                        {"name", std::string(r.name)}, {"user", std::string(r.user)},
                        {"created_at", std::string(r.createdAt)}, {"updated_at", std::string(r.updatedAt)}});
    json list = json::array();
    // 数えるジョブの種類（省略はすべて）
    std::string typ = p.contains("type") && p["type"].is_string() ? p["type"].get<std::string>() : "";
    for (auto& pr : rows) {
        int n = 0, running = 0, ok = 0, ng = 0;
        for (auto& id : project_job_ids(db, pr["project_id"])) {
            json j = find_job(db, co, id);
            if (j.is_null() || (!typ.empty() && j["type"] != typ)) continue;
            j = refresh_job(db, j);
            n++;
            std::string st = j["status"];
            if (st == "SUCCEEDED") ok++;
            else if (st == "FAILED" || st == "CANCELLED") ng++;
            else running++;
        }
        pr["jobs"] = n;
        pr["running"] = running;
        pr["succeeded"] = ok;
        pr["failed"] = ng;
        list.push_back(pr);
    }
    return {{"status", "success"}, {"projects", list}};
}

inline json api_project_rename(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string project_id;
    if (!get_id(p, "project_id", project_id)) return fail("project_id is required");
    if (!find_project(db, co, project_id)) return fail("no such project");
    std::string name;
    if (!get_name(p, name)) return fail("bad name");
    const auto tab = test::project::Project{};
    db(update(tab).set(tab.name = name, tab.updatedAt = app::now_str()).where(tab.projectId == project_id and tab.company == co));
    return {{"status", "success"}};
}

// プロジェクトと、その中のジョブ（結果・入力のファイルも）を全部消す
inline json api_project_delete(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string project_id;
    if (!get_id(p, "project_id", project_id)) return fail("project_id is required");
    if (!find_project(db, co, project_id)) return fail("no such project");
    int n = 0;
    for (auto& id : project_job_ids(db, project_id)) {
        json j = find_job(db, co, id);
        if (j.is_null()) continue;
        delete_job(db, co, j);
        n++;
    }
    const auto pj = test::project::ProjectJob{};
    db(remove_from(pj).where(pj.projectId == project_id));
    const auto tab = test::project::Project{};
    db(update(tab).set(tab.status = "deleted", tab.updatedAt = app::now_str()).where(tab.projectId == project_id and tab.company == co));
    return {{"status", "success"}, {"deleted_jobs", n}};
}

inline json api_job_files(json& p, std::string auth)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string job_id;
    if (!get_id(p, "job_id", job_id)) return fail("job_id is required");
    if (find_job(db, co, job_id).is_null()) return fail("no such job");
    fs::path out = job_dir(job_id) / "out";
    json files = json::array();
    std::error_code ec;
    if (fs::is_directory(out, ec)) {
        std::vector<std::pair<std::string, long long>> v;
        for (auto it = fs::recursive_directory_iterator(out, ec); it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            v.push_back({fs::relative(it->path(), out, ec).generic_string(), (long long)it->file_size(ec)});
            if (v.size() >= 2000) break;
        }
        std::sort(v.begin(), v.end());
        for (auto& f : v) files.push_back({{"path", f.first}, {"size", f.second}});
    }
    return {{"status", "success"}, {"files", files}};
}

inline json api_job_file_url(json& p, std::string auth, const httplib::Request& req)
{
    sql::connection& db = get_sql_connection();
    Who w = who(db, auth);
    if (!w.err.empty()) return fail(w.err);
    const std::string &us = w.user, &co = w.company;
    std::string job_id;
    if (!get_id(p, "job_id", job_id)) return fail("job_id is required");
    if (find_job(db, co, job_id).is_null()) return fail("no such job");
    std::string path = p.value("path", "");
    if (!app::safe_rel_path(path)) return fail("bad path");
    std::string key = "jobs/" + job_id + "/out/" + path;
    std::string name = fs::path(path).filename().string();
    int exp = 3600;
    if (is_s3()) {
        // 結果はマウント先に書かれ、書き終わって約 1 分で S3 に出る
        std::string err;
        long long sz = awsc::s3_head_size(key, err);
        std::error_code ec0;
        if (sz == -1 && !fs::is_regular_file(data_root() / key, ec0))
            return fail("no such file");   // マウント先にも無い（待っても出てこない）
        if (sz < 0) return fail(sz == -1 ? "not yet synced to S3 (wait about a minute)" : "s3: " + err);
        return {{"status", "success"}, {"url", awsc::s3_presign_get(key, exp, name)}, {"size", sz}};
    }
    std::error_code ec;
    if (!fs::is_regular_file(data_root() / key, ec)) return fail("no such file");
    json t = {{"k", "f"}, {"f", key}, {"e", (long long)time(NULL) + exp}};
    return {{"status", "success"},
            {"url", app::base_url(req) + "/api/batch/v0/local/file?t=" + app::make_token(t)},
            {"size", (long long)fs::file_size(data_root() / key, ec)}};
}

// ---- ローカル保存モードの受け口 ----
inline void cors(httplib::Response& res)
{
    res.set_header("Access-Control-Allow-Origin", "*");
    res.set_header("Access-Control-Allow-Methods", "GET, PUT, POST, OPTIONS");
    res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization");
    res.set_header("Access-Control-Expose-Headers", "ETag");
}

inline void handle_local_part(const httplib::Request& req, httplib::Response& res)
{
    cors(res);
    json t = app::read_token(req.get_param_value("t"));
    if (!t.is_object() || t.value("k", "") != "p") {
        res.status = 403;
        res.set_content("invalid or expired token", "text/plain");
        return;
    }
    std::string upload_id = t.value("u", "");
    int n = t.value("n", 0);
    fs::path dir = parts_dir(upload_id);
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        res.status = 404;
        res.set_content("no such upload", "text/plain");
        return;
    }
    if (!app::write_file(dir / std::to_string(n), req.body)) {
        res.status = 500;
        res.set_content("cannot write", "text/plain");
        return;
    }
    res.set_header("ETag", "\"" + app::sha256_hex(req.body).substr(0, 32) + "\"");
    res.status = 200;
}

inline void handle_local_file(const httplib::Request& req, httplib::Response& res)
{
    cors(res);
    json t = app::read_token(req.get_param_value("t"));
    std::string key = t.is_object() ? t.value("f", "") : "";
    if (!t.is_object() || t.value("k", "") != "f" || !app::safe_rel_path(key)) {
        res.status = 403;
        res.set_content("invalid or expired token", "text/plain");
        return;
    }
    fs::path p = data_root() / key;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) {
        res.status = 404;
        res.set_content("not found", "text/plain");
        return;
    }
    size_t size = (size_t)fs::file_size(p, ec);
    auto f = std::make_shared<std::ifstream>(p, std::ios::binary);
    res.set_header("Content-Disposition", "attachment; filename=\"" + p.filename().string() + "\"");
    res.set_content_provider(size, "application/octet-stream",
                             [f](size_t offset, size_t length, httplib::DataSink& sink) {
                                 std::vector<char> buf(std::min<size_t>(length, 1 << 20));
                                 f->seekg((std::streamoff)offset);
                                 f->read(buf.data(), (std::streamsize)buf.size());
                                 sink.write(buf.data(), (size_t)f->gcount());
                                 return f->gcount() > 0;
                             });
}

inline json api_empty(json& req, std::string auth = "") { return json::object(); }

#define BATCH_ROUTE(name, fn)                                                                       \
    svr.Post("/api/batch/v0/" name, [](const Request& req, Response& res) { API_CALL(fn); });       \
    svr.Options("/api/batch/v0/" name, [](const Request& req, Response& res) { API_CALL(api_empty); })
#define BATCH_ROUTE_REQ(name, fn)                                                                   \
    svr.Post("/api/batch/v0/" name, [](const Request& req, Response& res) { API_CALL_REQ(fn); });   \
    svr.Options("/api/batch/v0/" name, [](const Request& req, Response& res) { API_CALL(api_empty); })

inline void init_api_batch(Server& svr)
{
    {
        db_lock_t lk;
        create_tables(get_sql_connection());
    }
    fprintf(stderr, "batch: storage=%s runner=%s data_root=%s\n", storage().c_str(), runner().c_str(),
            data_root().string().c_str());
    jobs_spec();
    BATCH_ROUTE("config", api_config);
    BATCH_ROUTE("upload_create", api_upload_create);
    BATCH_ROUTE_REQ("upload_urls", api_upload_urls);
    BATCH_ROUTE("upload_complete", api_upload_complete);
    BATCH_ROUTE("upload_abort", api_upload_abort);
    BATCH_ROUTE("upload_list", api_upload_list);
    BATCH_ROUTE("upload_delete", api_upload_delete);
    BATCH_ROUTE("job_submit", api_job_submit);
    BATCH_ROUTE("job_list", api_job_list);
    BATCH_ROUTE("job_status", api_job_status);
    BATCH_ROUTE("job_cancel", api_job_cancel);
    BATCH_ROUTE("job_delete", api_job_delete);
    BATCH_ROUTE("project_create", api_project_create);
    BATCH_ROUTE("project_list", api_project_list);
    BATCH_ROUTE("project_rename", api_project_rename);
    BATCH_ROUTE("project_delete", api_project_delete);
    BATCH_ROUTE("job_files", api_job_files);
    BATCH_ROUTE_REQ("job_file_url", api_job_file_url);
    svr.Put("/api/batch/v0/local/part", handle_local_part);
    svr.Options("/api/batch/v0/local/part", [](const Request& req, Response& res) { cors(res); });
    svr.Get("/api/batch/v0/local/file", handle_local_file);
}

}  // namespace batch

#endif

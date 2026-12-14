// lambda_batch_base の API クライアント（C++、ヘッダオンリー）。Python 版は client/lbb_client.py（同じ関数）。
//
//   lbb::Client c("http://127.0.0.1:8000");
//   c.login("alice", "pw");                    // または OAuth: auto [t, url] = c.oauth_start(); ブラウザで url → c.oauth_wait(t)
//   json up = c.upload("movie.mp4");
//   std::string job = c.submit(up["upload_id"], "probe");
//   c.wait(job);
//   for (auto& f : c.files(job)) c.download(job, f["path"], "out/" + ...);
//
// アップロードは presigned URL のマルチパートで、サーバ（Lambda）を通らずに S3 へ直接送る。
// https を使うときは CPPHTTPLIB_OPENSSL_SUPPORT を定義する（このリポでは cpp/openssl の mbedtls 版）。
#ifndef LBB_CLIENT_HPP_
#define LBB_CLIENT_HPP_

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "httplib.h"
#include "json.hpp"

namespace lbb {

using json = nlohmann::json;

struct ApiError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// "https://host:port/path?query" → ("https://host:port", "/path?query")
inline std::pair<std::string, std::string> split_url(const std::string& url)
{
    size_t s = url.find("://");
    size_t p = url.find('/', s == std::string::npos ? 0 : s + 3);
    if (p == std::string::npos) return {url, "/"};
    return {url.substr(0, p), url.substr(p)};
}

inline std::string url_encode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            o += (char)c;
        } else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

class Client {
public:
    std::string base, token;
    int timeout = 60;

    explicit Client(std::string base_url, std::string tok = "") : base(std::move(base_url)), token(std::move(tok))
    {
        while (!base.empty() && base.back() == '/') base.pop_back();
    }

    // ---- 共通 ----
    json call(const std::string& path, const json& body = json::object(), bool need_success = true) const
    {
        auto [host, prefix] = split_url(base);
        std::string full = (prefix == "/" ? "" : prefix) + path;
        httplib::Headers h;
        if (!token.empty()) h.emplace("Authorization", "Bearer " + token);
        for (int i = 0;; i++) {
            httplib::Client cli(host);
            cli.set_connection_timeout(10, 0);
            cli.set_read_timeout(timeout, 0);
            auto r = cli.Post(full, h, body.dump(), "application/json");
            if (!r) {
                if (i == 2) throw ApiError(path + ": " + httplib::to_string(r.error()));
            } else if (r->status == 502 || r->status == 503 || r->status == 504) {
                // Lambda の 502/503（起動の重なりなど）は少し待ってやり直す
                if (i == 2) throw ApiError(path + ": HTTP " + std::to_string(r->status) + " " + r->body.substr(0, 300));
            } else if (r->status != 200) {
                throw ApiError(path + ": HTTP " + std::to_string(r->status) + " " + r->body.substr(0, 300));
            } else {
                json res = json::parse(r->body.empty() ? "{}" : r->body, nullptr, false);
                if (res.is_discarded()) throw ApiError(path + ": not JSON");
                if (need_success && res.value("status", "") != "success") {
                    std::string m = res.contains("message") && res["message"].is_string() ? res["message"].get<std::string>()
                                                                                           : res.dump();
                    throw ApiError(path + ": " + m);
                }
                return res;
            }
            std::this_thread::sleep_for(std::chrono::seconds(1 + i));
        }
    }

    json batch(const std::string& name, const json& body = json::object()) const
    {
        return call("/api/batch/v0/" + name, body);
    }

    // ---- ログイン ----
    std::string login(const std::string& user, const std::string& password)
    {
        json r = call("/api/user/v0/login", {{"user", user}, {"password", password}});
        token = r["access_token"].get<std::string>();
        return token;
    }

    // (ticket, ブラウザで開く URL)。開いてログインしたら oauth_wait(ticket)
    std::pair<std::string, std::string> oauth_start(const std::string& return_path = "") const
    {
        std::random_device rd;
        static const char* hex = "0123456789abcdef";
        std::string t;
        for (int i = 0; i < 32; i++) t += hex[rd() & 15];
        std::string url = base + "/api/auth/safie-auth?ticket=" + t;
        if (!return_path.empty()) url += "&return=" + url_encode(return_path);
        return {t, url};
    }

    bool oauth_poll(const std::string& ticket)
    {
        json r = call("/api/auth/v0/ticket", {{"ticket", ticket}}, false);
        if (r.value("status", "") != "success") return false;
        token = r["access_token"].get<std::string>();
        return true;
    }

    void oauth_wait(const std::string& ticket, int timeout_s = 300)
    {
        auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(timeout_s)) {
            if (oauth_poll(ticket)) return;
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        throw ApiError("oauth: timed out");
    }

    // ---- アップロード ----
    static std::string put(const std::string& url, const std::string& data)
    {
        auto [host, path] = split_url(url);
        for (int i = 0;; i++) {
            httplib::Client cli(host);
            cli.set_url_encode(false);  // presigned URL は署名済みのまま送る
            cli.set_connection_timeout(10, 0);
            cli.set_read_timeout(120, 0);
            cli.set_write_timeout(120, 0);
            auto r = cli.Put(path, data, "application/octet-stream");
            if (r && r->status == 200) {
                std::string etag = r->get_header_value("ETag");
                if (etag.empty()) throw ApiError("no ETag in PUT response (CORS ExposeHeaders?)");
                return etag;
            }
            if (i == 3)
                throw ApiError("PUT failed: " + (r ? "HTTP " + std::to_string(r->status) : httplib::to_string(r.error())));
            std::this_thread::sleep_for(std::chrono::seconds(1 + i * 2));
        }
    }

    // ファイルを送る。progress(送ったバイト数, 全体) を呼ぶ（どのスレッドからでも呼ばれる）
    json upload(const std::string& path, std::string filename = "",
                std::function<void(long long, long long)> progress = nullptr, int parallel = 4) const
    {
        FILE* f0 = fopen_u8(path);
        if (!f0) throw ApiError("cannot open " + path);
        std::fseek(f0, 0, SEEK_END);
        long long size = ftell64(f0);
        std::fclose(f0);
        if (filename.empty()) {
            size_t s = path.find_last_of("/\\");
            filename = s == std::string::npos ? path : path.substr(s + 1);
        }
        json cr = batch("upload_create", {{"filename", filename}, {"size", size}});
        std::string uid = cr["upload_id"].get<std::string>();
        long long ps = cr["part_size"].get<long long>();
        int count = cr["part_count"].get<int>();
        std::map<int, std::string> etags;
        std::mutex mu;
        std::atomic<long long> done{0};
        try {
            for (int start = 1; start <= count; start += 100) {  // URL は 100 個ずつもらう
                std::vector<int> nums;
                for (int n = start; n <= std::min(count, start + 99); n++) nums.push_back(n);
                json urls = batch("upload_urls", {{"upload_id", uid}, {"parts", nums}})["urls"];
                std::atomic<size_t> next{0};
                std::string err;
                auto worker = [&] {
                    for (size_t k; (k = next++) < nums.size();) {
                        {
                            std::lock_guard<std::mutex> g(mu);
                            if (!err.empty()) return;
                        }
                        int n = nums[k];
                        try {
                            std::string data = read_part(path, (n - 1) * ps, ps);
                            std::string etag = put(urls[std::to_string(n)].get<std::string>(), data);
                            long long d = done += (long long)data.size();
                            {
                                std::lock_guard<std::mutex> g(mu);
                                etags[n] = etag;
                            }
                            if (progress) progress(d, size);
                        } catch (const std::exception& e) {
                            std::lock_guard<std::mutex> g(mu);
                            if (err.empty()) err = e.what();
                            return;
                        }
                    }
                };
                std::vector<std::thread> th;
                for (int i = 0; i < std::max(1, parallel); i++) th.emplace_back(worker);
                for (auto& t : th) t.join();
                if (!err.empty()) throw ApiError(err);
            }
            json parts = json::array();
            for (auto& [n, e] : etags) parts.push_back({{"part", n}, {"etag", e}});
            return batch("upload_complete", {{"upload_id", uid}, {"parts", parts}})["upload"];
        } catch (...) {
            try {
                batch("upload_abort", {{"upload_id", uid}});
            } catch (...) {
            }
            throw;
        }
    }

    json uploads() const { return batch("upload_list")["uploads"]; }

    // ---- ジョブ ----
    json config() const { return batch("config"); }

    std::string submit(const std::string& upload_id, const std::string& type, const json& params = json::object(),
                       const std::string& project_id = "") const
    {
        json b = {{"upload_id", upload_id}, {"type", type}, {"params", params}};
        if (!project_id.empty()) b["project_id"] = project_id;
        return batch("job_submit", b)["job_id"].get<std::string>();
    }

    json jobs(const std::string& project_id = "") const
    {
        json b = json::object();
        if (!project_id.empty()) b["project_id"] = project_id;
        return batch("job_list", b)["jobs"];
    }
    // ジョブを消す（走っていれば止める。結果と、ほかで使っていない入力のファイルも消える）
    json delete_job(const std::string& job_id) const { return batch("job_delete", {{"job_id", job_id}}); }

    // ---- プロジェクト（kind はアプリの名前: lpr, pano3d など）----
    json projects(const std::string& kind) const { return batch("project_list", {{"kind", kind}})["projects"]; }
    std::string create_project(const std::string& kind, const std::string& name) const
    {
        return batch("project_create", {{"kind", kind}, {"name", name}})["project_id"].get<std::string>();
    }
    json rename_project(const std::string& project_id, const std::string& name) const
    {
        return batch("project_rename", {{"project_id", project_id}, {"name", name}});
    }
    // プロジェクトと、その中のジョブを全部消す。消したジョブの数を返す
    int delete_project(const std::string& project_id) const
    {
        return batch("project_delete", {{"project_id", project_id}})["deleted_jobs"].get<int>();
    }
    json status(const std::string& job_id) const { return batch("job_status", {{"job_id", job_id}}); }

    json wait(const std::string& job_id, int timeout_s = 3600, std::function<void(const json&)> progress = nullptr) const
    {
        auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(timeout_s)) {
            json st = status(job_id);
            if (progress) progress(st);
            std::string s = st["job"]["status"].get<std::string>();
            if (s == "SUCCEEDED" || s == "FAILED" || s == "CANCELLED") return st;
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        throw ApiError("job " + job_id + ": timed out");
    }

    json cancel(const std::string& job_id) const { return batch("job_cancel", {{"job_id", job_id}}); }
    json files(const std::string& job_id) const { return batch("job_files", {{"job_id", job_id}})["files"]; }

    // 結果の URL。ワーカーが書いた結果は約 1 分で S3 に出るので、それまでは待つ
    std::string file_url(const std::string& job_id, const std::string& path, int wait_s = 180) const
    {
        auto t0 = std::chrono::steady_clock::now();
        for (;;) {
            try {
                return batch("job_file_url", {{"job_id", job_id}, {"path", path}})["url"].get<std::string>();
            } catch (const ApiError& e) {
                if (std::string(e.what()).find("not yet synced") == std::string::npos ||
                    std::chrono::steady_clock::now() - t0 > std::chrono::seconds(wait_s))
                    throw;
                std::this_thread::sleep_for(std::chrono::seconds(5));
            }
        }
    }

    std::string download(const std::string& job_id, const std::string& path, const std::string& dst) const
    {
        std::string url = file_url(job_id, path);
        if (url.rfind("/", 0) == 0) url = base + url;  // ローカルのサーバは相対 URL を返すことがある
        auto [host, p] = split_url(url);
        httplib::Client cli(host);
        cli.set_url_encode(false);
        cli.set_read_timeout(std::max(60, timeout), 0);
        FILE* f = fopen_u8(dst, "wb");
        if (!f) throw ApiError("cannot write " + dst);
        int status = 0;
        auto r = cli.Get(
            p, [&](const httplib::Response& res) { status = res.status; return true; },
            [&](const char* d, size_t n) { return std::fwrite(d, 1, n, f) == n; });
        std::fclose(f);
        if (!r || status != 200)
            throw ApiError("download " + path + ": " + (r ? "HTTP " + std::to_string(status) : httplib::to_string(r.error())));
        return dst;
    }

    // ---- ファイル（Windows でも UTF-8 のパスで開く）----
    static FILE* fopen_u8(const std::string& path, const char* mode = "rb")
    {
#ifdef _WIN32
        int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], n);
        std::wstring m(mode, mode + strlen(mode));
        return _wfopen(w.c_str(), m.c_str());
#else
        return std::fopen(path.c_str(), mode);
#endif
    }

    static long long ftell64(FILE* f)
    {
#ifdef _WIN32
        return _ftelli64(f);
#else
        return (long long)ftello(f);
#endif
    }

    static std::string read_part(const std::string& path, long long off, long long len)
    {
        FILE* f = fopen_u8(path);
        if (!f) throw ApiError("cannot open " + path);
#ifdef _WIN32
        _fseeki64(f, off, SEEK_SET);
#else
        fseeko(f, (off_t)off, SEEK_SET);
#endif
        std::string d((size_t)len, '\0');
        size_t n = std::fread(&d[0], 1, (size_t)len, f);
        std::fclose(f);
        d.resize(n);
        return d;
    }
};

}  // namespace lbb

#endif

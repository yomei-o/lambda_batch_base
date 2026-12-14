// S3（マルチパートアップロード・presigned URL）と AWS Batch を SDK なしで呼ぶ。
// 署名は aws_sigv4.h。Python 版は python/aws_client.py（同じ関数名・同じ戻り値）。
//
// 環境変数: AWS_REGION, S3_BUCKET, AWS_ACCESS_KEY_ID / AWS_SECRET_ACCESS_KEY / AWS_SESSION_TOKEN
//           S3_ENDPOINT（任意。http://127.0.0.1:9000 のように書くとパス形式で MinIO などへ）
#ifndef AWS_CLIENT_H_
#define AWS_CLIENT_H_

#include <string>
#include <vector>

#include "app_common.h"
#include "aws_sigv4.h"
#include "httplib.h"
#include "json.hpp"

namespace awsc {

using json = nlohmann::json;

struct HttpResult {
    bool ok = false;  // 通信できたか
    int status = 0;
    std::string body;
    httplib::Headers headers;
    std::string error;
};

inline std::string region() { return app::env("AWS_REGION", app::env("AWS_DEFAULT_REGION", "ap-northeast-1")); }
inline std::string bucket() { return app::env("S3_BUCKET"); }

struct Endpoint {
    std::string scheme, host;  // host は port 込み
    std::string path_prefix;   // パス形式のときの "/bucket"
};

inline Endpoint s3_endpoint()
{
    Endpoint e;
    std::string ep = app::env("S3_ENDPOINT");
    if (ep.empty()) {
        e.scheme = "https";
        e.host = bucket() + ".s3." + region() + ".amazonaws.com";
        return e;
    }
    size_t p = ep.find("://");
    e.scheme = p == std::string::npos ? "https" : ep.substr(0, p);
    e.host = p == std::string::npos ? ep : ep.substr(p + 3);
    while (!e.host.empty() && e.host.back() == '/') e.host.pop_back();
    e.path_prefix = "/" + bucket();
    return e;
}

inline HttpResult send(const std::string& scheme, const std::string& host, const std::string& method,
                       const std::string& path_query, const aws::HeaderMap& headers, const std::string& body)
{
    HttpResult r;
    httplib::Headers h;
    std::string ctype;
    for (auto& kv : headers) {
        std::string k = kv.first;
        for (auto& c : k) c = (char)tolower((unsigned char)c);
        if (k == "host") continue;
        if (k == "content-type") {
            ctype = kv.second;
            continue;
        }
        h.emplace(kv.first, kv.second);
    }
    httplib::Request req;
    req.method = method;
    req.path = path_query;
    req.headers = h;
    req.body = body;
    if (!ctype.empty()) req.set_header("Content-Type", ctype);
    httplib::Result res;
    if (scheme == "https") {
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
        std::string hn = host;
        int port = 443;
        size_t c = hn.rfind(':');
        if (c != std::string::npos) {
            port = atoi(hn.c_str() + c + 1);
            hn = hn.substr(0, c);
        }
        httplib::SSLClient cli(hn, port);
        cli.set_url_encode(false);
        cli.set_connection_timeout(5, 0);
        cli.set_read_timeout(30, 0);
        res = cli.send(req);
#else
        r.error = "https is not compiled in";
        return r;
#endif
    } else {
        httplib::Client cli(("http://" + host).c_str());
        cli.set_url_encode(false);
        cli.set_connection_timeout(5, 0);
        cli.set_read_timeout(30, 0);
        res = cli.send(req);
    }
    if (!res) {
        r.error = "connection failed: " + httplib::to_string(res.error());
        return r;
    }
    r.ok = true;
    r.status = res->status;
    r.body = res->body;
    r.headers = res->headers;
    return r;
}

// S3 のキー → URL のパス部分（エンコード済み）
inline std::string s3_path(const std::string& key)
{
    return s3_endpoint().path_prefix + "/" + aws::uri_encode(key, false);
}

inline HttpResult s3_call(const std::string& method, const std::string& key, const aws::Query& query,
                          const std::string& body = "", aws::HeaderMap headers = {})
{
    Endpoint e = s3_endpoint();
    std::string path = s3_path(key);
    auto creds = aws::Credentials::from_env();
    if (!creds.valid()) {
        HttpResult r;
        r.error = "AWS credentials are not set";
        return r;
    }
    auto signed_h = aws::sign_headers(method, e.host, path, query, headers, body, region(), "s3", creds);
    std::string q = aws::canonical_query(query);
    return send(e.scheme, e.host, method, path + (q.empty() ? "" : "?" + q), signed_h, body);
}

inline std::string xml_value(const std::string& xml, const std::string& tag)
{
    size_t a = xml.find("<" + tag + ">");
    if (a == std::string::npos) return "";
    a += tag.size() + 2;
    size_t b = xml.find("</" + tag + ">", a);
    if (b == std::string::npos) return "";
    return xml.substr(a, b - a);
}

inline std::string s3_error(const HttpResult& r)
{
    if (!r.ok) return r.error;
    std::string code = xml_value(r.body, "Code");
    return "S3 HTTP " + std::to_string(r.status) + (code.empty() ? "" : " " + code);
}

// 戻り値: UploadId（失敗なら空で err に理由）
inline std::string s3_create_multipart(const std::string& key, std::string& err)
{
    auto r = s3_call("POST", key, {{"uploads", ""}}, "", {{"Content-Type", "application/octet-stream"}});
    if (!r.ok || r.status != 200) {
        err = s3_error(r);
        return "";
    }
    std::string id = xml_value(r.body, "UploadId");
    if (id.empty()) err = "no UploadId in response";
    return id;
}

inline std::string s3_presign(const std::string& method, const std::string& key, const aws::Query& query,
                              int expires)
{
    Endpoint e = s3_endpoint();
    return aws::presign_url(method, e.host, s3_path(key), query, region(), "s3", aws::Credentials::from_env(),
                            expires, "", e.scheme);
}

inline std::string s3_presign_part(const std::string& key, const std::string& upload_id, int part, int expires)
{
    return s3_presign("PUT", key, {{"partNumber", std::to_string(part)}, {"uploadId", upload_id}}, expires);
}

inline std::string s3_presign_get(const std::string& key, int expires, const std::string& download_name = "")
{
    aws::Query q;
    if (!download_name.empty())
        q.push_back({"response-content-disposition", "attachment; filename=\"" + download_name + "\""});
    return s3_presign("GET", key, q, expires);
}

// parts: [(番号, ETag)]（番号順に並べて渡す）
inline bool s3_complete_multipart(const std::string& key, const std::string& upload_id,
                                  const std::vector<std::pair<int, std::string>>& parts, std::string& err)
{
    std::string xml = "<CompleteMultipartUpload>";
    for (auto& p : parts) {
        std::string etag = p.second;
        if (etag.empty() || etag[0] != '"') etag = "\"" + etag + "\"";
        xml += "<Part><PartNumber>" + std::to_string(p.first) + "</PartNumber><ETag>" + etag + "</ETag></Part>";
    }
    xml += "</CompleteMultipartUpload>";
    auto r = s3_call("POST", key, {{"uploadId", upload_id}}, xml, {{"Content-Type", "application/xml"}});
    // 200 でも本文が <Error> のことがある
    if (!r.ok || r.status != 200 || r.body.find("<Error>") != std::string::npos) {
        err = s3_error(r);
        return false;
    }
    return true;
}

inline bool s3_abort_multipart(const std::string& key, const std::string& upload_id, std::string& err)
{
    auto r = s3_call("DELETE", key, {{"uploadId", upload_id}});
    if (!r.ok || (r.status != 204 && r.status != 404)) {
        err = s3_error(r);
        return false;
    }
    return true;
}

// 戻り値: サイズ（無ければ -1、失敗は -2）
inline long long s3_head_size(const std::string& key, std::string& err)
{
    auto r = s3_call("HEAD", key, {});
    if (!r.ok) {
        err = r.error;
        return -2;
    }
    if (r.status == 404) return -1;
    if (r.status != 200) {
        err = s3_error(r);
        return -2;
    }
    for (auto& h : r.headers) {
        std::string k = h.first;
        for (auto& c : k) c = (char)tolower((unsigned char)c);
        if (k == "content-length") return atoll(h.second.c_str());
    }
    return -2;
}

inline bool s3_delete(const std::string& key, std::string& err)
{
    auto r = s3_call("DELETE", key, {});
    if (!r.ok || (r.status != 204 && r.status != 200)) {
        err = s3_error(r);
        return false;
    }
    return true;
}

// ---- AWS Batch（REST + JSON） ----
inline HttpResult batch_call(const std::string& path, const json& body)
{
    std::string host = app::env("BATCH_ENDPOINT_HOST", "batch." + region() + ".amazonaws.com");
    std::string b = body.dump();
    auto creds = aws::Credentials::from_env();
    if (!creds.valid()) {
        HttpResult r;
        r.error = "AWS credentials are not set";
        return r;
    }
    auto h = aws::sign_headers("POST", host, path, {}, {{"Content-Type", "application/json"}}, b, region(),
                               "batch", creds);
    return send("https", host, "POST", path, h, b);
}

inline std::string batch_error(const HttpResult& r)
{
    if (!r.ok) return r.error;
    try {
        json j = json::parse(r.body);
        return "Batch HTTP " + std::to_string(r.status) + " " + j.value("message", j.value("Message", ""));
    } catch (...) {
        return "Batch HTTP " + std::to_string(r.status);
    }
}

// 戻り値: Batch の jobId（失敗なら空）
inline std::string batch_submit(const std::string& name, const std::string& queue, const std::string& definition,
                                const json& parameters, std::string& err)
{
    json req = {{"jobName", name}, {"jobQueue", queue}, {"jobDefinition", definition}, {"parameters", parameters}};
    auto r = batch_call("/v1/submitjob", req);
    if (!r.ok || r.status != 200) {
        err = batch_error(r);
        return "";
    }
    try {
        return json::parse(r.body).value("jobId", "");
    } catch (...) {
        err = "bad SubmitJob response";
        return "";
    }
}

// 戻り値: {status, statusReason}（取れなければ null）
inline json batch_describe(const std::string& job_id, std::string& err)
{
    auto r = batch_call("/v1/describejobs", {{"jobs", {job_id}}});
    if (!r.ok || r.status != 200) {
        err = batch_error(r);
        return nullptr;
    }
    try {
        json j = json::parse(r.body);
        for (auto& x : j["jobs"]) {
            return {{"status", x.value("status", "")}, {"statusReason", x.value("statusReason", "")}};
        }
    } catch (...) {
    }
    return nullptr;
}

inline bool batch_terminate(const std::string& job_id, const std::string& reason, std::string& err)
{
    auto r = batch_call("/v1/terminatejob", {{"jobId", job_id}, {"reason", reason}});
    if (!r.ok || r.status != 200) {
        err = batch_error(r);
        return false;
    }
    return true;
}

}  // namespace awsc

#endif

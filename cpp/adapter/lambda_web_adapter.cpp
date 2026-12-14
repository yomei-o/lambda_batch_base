// Lambda Web Adapter（C++）
//
// Lambda の Runtime API からイベントを受け取り、同じコンテナで動いている
// 普通の HTTP サーバ（127.0.0.1:PORT）に HTTP リクエストとして渡し、
// 返事を Lambda の応答形式に包んで返す。HTTP サーバ側は Lambda を知らなくてよいので、
// 同じサーバ（C++ でも Python の uvicorn でも）がローカルでも Lambda でも動く。
//
// 元は yomei-o/lambda_web_adapter_cpp（BSD）。次を直した:
//   * Function URL / HTTP API（payload v2）の cookies 配列を Cookie ヘッダにして渡す
//   * 応答の Set-Cookie が複数あっても落とさない（v2 は cookies、v1 は multiValueHeaders）
//   * x-amzn-request-context（requestContext そのもの）と x-amzn-lambda-context を付ける。
//     クライアントが同名のヘッダを送ってきても捨てて上書きする（送信元 IP の偽装対策）
//   * 最初のイベントを取りに行く前に、HTTP サーバの起動を待つ（readiness check）
//   * GET/POST などに限らず、どのメソッドでも中継する。HEAD も
//   * HTTP 以外のイベント（EventBridge、S3、AWS Batch の状態変化など）は
//     AWS_LWA_PASS_THROUGH_PATH（既定 /events）へ JSON のまま POST する
//   * 読み込みのタイムアウトを Lambda の残り時間に合わせる
//
// 環境変数（公式 aws-lambda-web-adapter と同じ名前）:
//   AWS_LAMBDA_RUNTIME_API         Lambda が入れる
//   AWS_LWA_PORT / PORT            中継先のポート（既定 8080）
//   AWS_LWA_READINESS_CHECK_PATH   起動待ちに GET するパス（既定 /）
//   AWS_LWA_READINESS_TIMEOUT_MS   起動待ちの上限（既定 10000）
//   AWS_LWA_PASS_THROUGH_PATH      HTTP 以外のイベントの送り先（既定 /events）
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "httplib.h"
#include "json.hpp"

using json = nlohmann::json;

static std::string env_or(const char* name, const std::string& def)
{
    const char* p = getenv(name);
    return (p && *p) ? std::string(p) : def;
}

static std::string lower(std::string s)
{
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// ---- base64 ----
static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static std::string b64encode(const std::string& in)
{
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    while (i + 2 < in.size()) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
        out += B64[(v >> 18) & 63];
        out += B64[(v >> 12) & 63];
        out += B64[(v >> 6) & 63];
        out += B64[v & 63];
        i += 3;
    }
    if (i + 1 == in.size()) {
        unsigned v = (unsigned char)in[i] << 16;
        out += B64[(v >> 18) & 63];
        out += B64[(v >> 12) & 63];
        out += "==";
    } else if (i + 2 == in.size()) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8);
        out += B64[(v >> 18) & 63];
        out += B64[(v >> 12) & 63];
        out += B64[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

static std::string b64decode(const std::string& in)
{
    int T[256];
    for (int i = 0; i < 256; i++) T[i] = -1;
    for (int i = 0; i < 64; i++) T[(unsigned char)B64[i]] = i;
    T[(unsigned char)'-'] = 62;  // base64url も受ける
    T[(unsigned char)'_'] = 63;
    std::string out;
    unsigned v = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (T[c] < 0) continue;
        v = (v << 6) | (unsigned)T[c];
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((v >> bits) & 0xFF);
        }
    }
    return out;
}

// クエリ（v1 の queryStringParameters 用）
static std::string qs_encode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// 文字列でなければ既定値（null や数値で例外にしない）
static std::string str_or(const json& j, const char* key, const std::string& def)
{
    if (!j.is_object() || !j.contains(key) || !j[key].is_string()) return def;
    return j[key].get<std::string>();
}

// 正しい UTF-8 で制御文字（タブ・改行以外）が無ければテキストとみなす
static bool is_text(const std::string& s)
{
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return false;
            i++;
            continue;
        }
        int len = (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (len == 0 || i + len > n) return false;
        for (int k = 1; k < len; k++)
            if (((unsigned char)s[i + k] >> 6) != 2) return false;
        i += len;
    }
    return true;
}

static bool is_http_event(const json& ev)
{
    if (!ev.is_object()) return false;
    if (ev.contains("httpMethod")) return true;  // v1 / ALB
    return ev.contains("requestContext") && ev["requestContext"].is_object() &&
           ev["requestContext"].contains("http");  // v2
}

struct Built {
    httplib::Request req;
    bool v2 = false;
};

static Built build_request(const json& ev, const std::string& request_id, const std::string& deadline_ms,
                           const std::string& function_arn, const std::string& pass_through)
{
    Built b;
    httplib::Request& r = b.req;
    if (!is_http_event(ev)) {
        r.method = "POST";
        r.path = pass_through;
        r.body = ev.dump();
        r.set_header("Content-Type", "application/json");
    } else if (ev.contains("requestContext") && ev["requestContext"].is_object() &&
               ev["requestContext"].contains("http")) {
        b.v2 = true;
        const json& http = ev["requestContext"]["http"];
        r.method = str_or(http, "method", "GET");
        r.path = str_or(ev, "rawPath", "/");
        std::string q = str_or(ev, "rawQueryString", "");
        if (!q.empty()) r.path += "?" + q;
        if (ev.contains("headers") && ev["headers"].is_object()) {
            for (auto& el : ev["headers"].items()) {
                r.headers.emplace(el.key(), el.value().is_string() ? el.value().get<std::string>()
                                                                    : el.value().dump());
            }
        }
        if (ev.contains("cookies") && ev["cookies"].is_array() && !ev["cookies"].empty()) {
            std::string c;
            for (auto& v : ev["cookies"]) {
                if (!v.is_string()) continue;
                if (!c.empty()) c += "; ";
                c += v.get<std::string>();
            }
            r.headers.erase("cookie");
            r.headers.erase("Cookie");
            r.headers.emplace("cookie", c);
        }
    } else {
        r.method = str_or(ev, "httpMethod", "GET");
        r.path = str_or(ev, "path", "/");
        std::string q;
        auto add = [&](const std::string& k, const std::string& v) {
            q += (q.empty() ? "" : "&") + qs_encode(k) + "=" + qs_encode(v);
        };
        if (ev.contains("multiValueQueryStringParameters") && ev["multiValueQueryStringParameters"].is_object()) {
            for (auto& el : ev["multiValueQueryStringParameters"].items())
                if (el.value().is_array())
                for (auto& v : el.value())
                    if (v.is_string()) add(el.key(), v.get<std::string>());
        } else if (ev.contains("queryStringParameters") && ev["queryStringParameters"].is_object()) {
            for (auto& el : ev["queryStringParameters"].items())
                if (el.value().is_string()) add(el.key(), el.value().get<std::string>());
        }
        if (!q.empty()) r.path += "?" + q;
        if (ev.contains("multiValueHeaders") && ev["multiValueHeaders"].is_object()) {
            for (auto& el : ev["multiValueHeaders"].items())
                if (el.value().is_array())
                for (auto& v : el.value())
                    if (v.is_string()) r.headers.emplace(el.key(), v.get<std::string>());
        } else if (ev.contains("headers") && ev["headers"].is_object()) {
            for (auto& el : ev["headers"].items())
                if (el.value().is_string()) r.headers.emplace(el.key(), el.value().get<std::string>());
        }
    }

    if (is_http_event(ev)) {
        std::string body;
        if (ev.contains("body") && ev["body"].is_string()) body = ev["body"].get<std::string>();
        if (ev.contains("isBase64Encoded") && ev["isBase64Encoded"].is_boolean() && ev["isBase64Encoded"].get<bool>())
            body = b64decode(body);
        r.body = body;
    }

    // 送り直すと壊れるヘッダと、偽装されては困るヘッダを捨てる
    std::vector<std::string> drop = {"content-length", "transfer-encoding", "connection",
                                     "x-amzn-request-context", "x-amzn-lambda-context"};
    for (auto it = r.headers.begin(); it != r.headers.end();) {
        if (std::find(drop.begin(), drop.end(), lower(it->first)) != drop.end())
            it = r.headers.erase(it);
        else
            ++it;
    }
    if (ev.contains("requestContext")) {
        r.headers.emplace("x-amzn-request-context", ev["requestContext"].dump());
    }
    json lc = {{"request_id", request_id}, {"deadline", deadline_ms}, {"invoked_function_arn", function_arn},
               {"function_name", env_or("AWS_LAMBDA_FUNCTION_NAME", "")}};
    r.headers.emplace("x-amzn-lambda-context", lc.dump());
    return b;
}

static json build_response(const httplib::Result& res, bool v2)
{
    json out;
    if (!res) {
        out["statusCode"] = 502;
        out["headers"] = {{"content-type", "text/plain"}};
        out["body"] = b64encode("Bad Gateway (local server unreachable)");
        out["isBase64Encoded"] = true;
        return out;
    }
    out["statusCode"] = res->status;
    json headers = json::object();
    json multi = json::object();
    json cookies = json::array();
    for (auto& h : res->headers) {
        std::string k = lower(h.first);
        if (k == "content-length" || k == "transfer-encoding" || k == "connection") continue;
        if (k == "set-cookie") {
            cookies.push_back(h.second);
            multi[k].push_back(h.second);
            continue;
        }
        if (headers.contains(k))
            headers[k] = headers[k].get<std::string>() + ", " + h.second;
        else
            headers[k] = h.second;
        multi[k].push_back(h.second);
    }
    if (v2) {
        out["headers"] = headers;
        if (!cookies.empty()) out["cookies"] = cookies;
    } else {
        out["multiValueHeaders"] = multi;
    }
    // テキストはそのまま（応答の上限 6MB を base64 で 3/4 に減らさない）、それ以外は base64
    if (is_text(res->body)) {
        out["body"] = res->body;
        out["isBase64Encoded"] = false;
    } else {
        out["body"] = b64encode(res->body);
        out["isBase64Encoded"] = true;
    }
    return out;
}

static void wait_ready(int port, const std::string& path, int timeout_ms)
{
    auto t0 = std::chrono::steady_clock::now();
    httplib::Client cli("127.0.0.1", port);
    cli.set_connection_timeout(0, 200000);
    cli.set_read_timeout(2, 0);
    while (true) {
        auto r = cli.Get(path.c_str());
        if (r) {
            fprintf(stderr, "lambda-adapter: app is ready (HTTP %d)\n", r->status);
            return;
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (ms > timeout_ms) {
            fprintf(stderr, "lambda-adapter: app not ready after %d ms, continuing\n", timeout_ms);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

int main()
{
    std::string api = env_or("AWS_LAMBDA_RUNTIME_API", "");
    if (api.empty()) {
        fprintf(stderr, "lambda-adapter: AWS_LAMBDA_RUNTIME_API is not set\n");
        return 1;
    }
    int port = atoi(env_or("AWS_LWA_PORT", env_or("PORT", "8080")).c_str());
    std::string ready_path = env_or("AWS_LWA_READINESS_CHECK_PATH", "/");
    int ready_ms = atoi(env_or("AWS_LWA_READINESS_TIMEOUT_MS", "10000").c_str());
    std::string pass_through = env_or("AWS_LWA_PASS_THROUGH_PATH", "/events");

    wait_ready(port, ready_path, ready_ms);

    httplib::Client runtime(("http://" + api).c_str());
    runtime.set_read_timeout(3600, 0);  // /next は次のイベントが来るまで返らない
    httplib::Client app("127.0.0.1", port);
    app.set_url_encode(false);  // rawPath / rawQueryString は送られてきたまま（エンコード済み）
    // keep-alive は使わない。Lambda は呼び出しの合間に止まるので、その間にアプリ側（uvicorn は 5 秒）が
    // 閉じた接続に次の要求を送って 502 になる。localhost なので毎回つなぐのは安い
    app.set_keep_alive(false);

    while (true) {
        auto next = runtime.Get("/2018-06-01/runtime/invocation/next");
        if (!next || next->status != 200) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        std::string request_id = next->get_header_value("Lambda-Runtime-Aws-Request-Id");
        std::string deadline = next->get_header_value("Lambda-Runtime-Deadline-Ms");
        std::string arn = next->get_header_value("Lambda-Runtime-Invoked-Function-Arn");

        json ev;
        try {
            ev = json::parse(next->body);
        } catch (...) {
            json err = {{"errorMessage", "event is not JSON"}, {"errorType", "InvalidEvent"}};
            runtime.Post(("/2018-06-01/runtime/invocation/" + request_id + "/error").c_str(), err.dump(),
                         "application/json");
            continue;
        }

        // 残り時間に合わせて読み込みのタイムアウトを決める（最低 1 秒）
        long long left_ms = 900000;
        if (!deadline.empty()) {
            long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
            left_ms = std::max(1000LL, atoll(deadline.c_str()) - now - 200);
        }
        app.set_read_timeout((time_t)(left_ms / 1000), (time_t)((left_ms % 1000) * 1000));

        json out;
        try {
        Built b = build_request(ev, request_id, deadline, arn, pass_through);
        httplib::Result res;
        for (int i = 0; i < 3; i++) {  // 接続できないときだけ少し待って再試行
            res = app.send(b.req);
            if (res || res.error() != httplib::Error::Connection) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (is_http_event(ev)) {
            out = build_response(res, b.v2);
        } else {
            // HTTP 以外のイベントは本文（JSON ならそのまま）を Lambda の戻り値にする
            if (res) {
                try {
                    out = json::parse(res->body);
                } catch (...) {
                    out = res->body;
                }
            } else {
                out = {{"error", "local server unreachable"}};
            }
        }
        } catch (const std::exception& e) {
            // 変な形のイベントで adapter ごと落ちないように、この呼び出しだけエラーにする
            fprintf(stderr, "lambda-adapter: %s\n", e.what());
            json err = {{"errorMessage", e.what()}, {"errorType", "AdapterError"}};
            runtime.Post(("/2018-06-01/runtime/invocation/" + request_id + "/error").c_str(), err.dump(-1, ' ', false, json::error_handler_t::replace),
                         "application/json");
            continue;
        }
        runtime.Post(("/2018-06-01/runtime/invocation/" + request_id + "/response").c_str(), out.dump(-1, ' ', false, json::error_handler_t::replace),
                     "application/json");
    }
    return 0;
}

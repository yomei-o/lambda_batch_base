// AWS Signature Version 4（依存なし。SHA-256 は picosha2）
//
// S3 の presigned URL・マルチパートアップロードと AWS Batch の SubmitJob を
// SDK なしで呼ぶための最小限の署名。Python 版は python/aws_sigv4.py で、
// 同じ入力から同じ署名になる（tests/test_sigv4.py で確かめている）。
//
// 資格情報は環境変数から（Lambda / Batch の実行ロールが自動で入れるもの）:
//   AWS_ACCESS_KEY_ID / AWS_SECRET_ACCESS_KEY / AWS_SESSION_TOKEN / AWS_REGION
#ifndef AWS_SIGV4_H_
#define AWS_SIGV4_H_

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "picosha2.h"

namespace aws {

typedef std::vector<std::pair<std::string, std::string>> Query;
typedef std::map<std::string, std::string> HeaderMap;

inline std::string uri_encode(const std::string& s, bool encode_slash = true)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || (c == '/' && !encode_slash)) {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

inline std::string sha256_hex(const std::string& data)
{
    std::string out;
    picosha2::hash256_hex_string(data, out);
    return out;
}

inline std::string sha256_raw(const std::string& data)
{
    std::vector<unsigned char> h(picosha2::k_digest_size);
    picosha2::hash256(data.begin(), data.end(), h.begin(), h.end());
    return std::string(h.begin(), h.end());
}

inline std::string hmac_sha256(const std::string& key_in, const std::string& msg)
{
    std::string key = key_in.size() > 64 ? sha256_raw(key_in) : key_in;
    key.resize(64, '\0');
    std::string ipad(64, '\0'), opad(64, '\0');
    for (int i = 0; i < 64; i++) {
        ipad[i] = (char)(key[i] ^ 0x36);
        opad[i] = (char)(key[i] ^ 0x5c);
    }
    return sha256_raw(opad + sha256_raw(ipad + msg));
}

inline std::string to_hex(const std::string& raw)
{
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (unsigned char c : raw) {
        out += hex[c >> 4];
        out += hex[c & 15];
    }
    return out;
}

struct Credentials {
    std::string access_key, secret_key, token;
    static Credentials from_env()
    {
        Credentials c;
        const char* p;
        if ((p = getenv("AWS_ACCESS_KEY_ID"))) c.access_key = p;
        if ((p = getenv("AWS_SECRET_ACCESS_KEY"))) c.secret_key = p;
        if ((p = getenv("AWS_SESSION_TOKEN"))) c.token = p;
        return c;
    }
    bool valid() const { return !access_key.empty() && !secret_key.empty(); }
};

inline std::string amz_now()
{
    time_t t = time(NULL);
    std::tm tm_buf;
#ifdef _WIN32
    gmtime_s(&tm_buf, &t);
#else
    gmtime_r(&t, &tm_buf);
#endif
    char buf[32];
    strftime(buf, sizeof(buf), "%Y%m%dT%H%M%SZ", &tm_buf);
    return buf;
}

inline std::string canonical_query(const Query& query)
{
    std::vector<std::pair<std::string, std::string>> items;
    for (auto& kv : query) items.push_back({uri_encode(kv.first), uri_encode(kv.second)});
    std::sort(items.begin(), items.end());
    std::string out;
    for (size_t i = 0; i < items.size(); i++) {
        if (i) out += "&";
        out += items[i].first + "=" + items[i].second;
    }
    return out;
}

inline std::string signing_key(const std::string& secret, const std::string& date,
                               const std::string& region, const std::string& service)
{
    std::string k = hmac_sha256("AWS4" + secret, date);
    k = hmac_sha256(k, region);
    k = hmac_sha256(k, service);
    return hmac_sha256(k, "aws4_request");
}

namespace detail {
inline std::string lower(std::string s)
{
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
inline std::string squash(const std::string& v)
{
    // 前後の空白を落とし、連続する空白を 1 つに
    std::string out;
    bool sp = false;
    for (char c : v) {
        if (c == ' ' || c == '\t') {
            sp = !out.empty();
            continue;
        }
        if (sp) out += ' ';
        sp = false;
        out += c;
    }
    return out;
}
// headers は小文字の名前で並べる（std::map が並べる）
inline std::string canonical(const std::string& method, const std::string& path, const Query& query,
                             const HeaderMap& headers, const std::string& payload_hash,
                             std::string& signed_headers)
{
    std::map<std::string, std::string> h;
    for (auto& kv : headers) h[lower(squash(kv.first))] = squash(kv.second);
    std::string ch;
    signed_headers.clear();
    for (auto& kv : h) {
        ch += kv.first + ":" + kv.second + "\n";
        if (!signed_headers.empty()) signed_headers += ";";
        signed_headers += kv.first;
    }
    return method + "\n" + path + "\n" + canonical_query(query) + "\n" + ch + "\n" + signed_headers + "\n" +
           payload_hash;
}
}  // namespace detail

// ヘッダ方式。送るべきヘッダ（Authorization などを足したもの）を返す。
// path はエンコード済みの値を渡す。
inline HeaderMap sign_headers(const std::string& method, const std::string& host, const std::string& path,
                              const Query& query, const HeaderMap& headers, const std::string& payload,
                              const std::string& region, const std::string& service, const Credentials& creds,
                              std::string amz_date = "")
{
    if (amz_date.empty()) amz_date = amz_now();
    std::string date = amz_date.substr(0, 8);
    std::string payload_hash = sha256_hex(payload);
    HeaderMap hs = headers;
    hs["host"] = host;
    hs["x-amz-date"] = amz_date;
    if (service == "s3") hs["x-amz-content-sha256"] = payload_hash;
    if (!creds.token.empty()) hs["x-amz-security-token"] = creds.token;
    std::string signed_headers;
    std::string creq = detail::canonical(method, path, query, hs, payload_hash, signed_headers);
    std::string scope = date + "/" + region + "/" + service + "/aws4_request";
    std::string sts = "AWS4-HMAC-SHA256\n" + amz_date + "\n" + scope + "\n" + sha256_hex(creq);
    std::string sig = to_hex(hmac_sha256(signing_key(creds.secret_key, date, region, service), sts));
    hs["Authorization"] = "AWS4-HMAC-SHA256 Credential=" + creds.access_key + "/" + scope +
                          ", SignedHeaders=" + signed_headers + ", Signature=" + sig;
    return hs;
}

// クエリ方式（presigned URL）。ペイロードは UNSIGNED-PAYLOAD
inline std::string presign_url(const std::string& method, const std::string& host, const std::string& path,
                               const Query& query, const std::string& region, const std::string& service,
                               const Credentials& creds, int expires, std::string amz_date = "",
                               const std::string& scheme = "https")
{
    if (amz_date.empty()) amz_date = amz_now();
    std::string date = amz_date.substr(0, 8);
    std::string scope = date + "/" + region + "/" + service + "/aws4_request";
    Query q = query;
    q.push_back({"X-Amz-Algorithm", "AWS4-HMAC-SHA256"});
    q.push_back({"X-Amz-Credential", creds.access_key + "/" + scope});
    q.push_back({"X-Amz-Date", amz_date});
    q.push_back({"X-Amz-Expires", std::to_string(expires)});
    q.push_back({"X-Amz-SignedHeaders", "host"});
    if (!creds.token.empty()) q.push_back({"X-Amz-Security-Token", creds.token});
    std::string signed_headers;
    std::string creq = detail::canonical(method, path, q, HeaderMap{{"host", host}}, "UNSIGNED-PAYLOAD",
                                         signed_headers);
    std::string sts = "AWS4-HMAC-SHA256\n" + amz_date + "\n" + scope + "\n" + sha256_hex(creq);
    std::string sig = to_hex(hmac_sha256(signing_key(creds.secret_key, date, region, service), sts));
    q.push_back({"X-Amz-Signature", sig});
    return scheme + "://" + host + path + "?" + canonical_query(q);
}

}  // namespace aws

#endif

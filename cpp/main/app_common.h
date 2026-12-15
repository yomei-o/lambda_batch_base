// 両 API（auth / batch）で使う小物。Python 版は python/app_common.py
#ifndef APP_COMMON_H_
#define APP_COMMON_H_

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "aws_sigv4.h"
#include "httplib.h"
#include "json.hpp"

namespace app {

using json = nlohmann::json;
namespace fs = std::filesystem;

inline std::string env(const char* name, const std::string& def = "")
{
    const char* p = getenv(name);
    return (p && *p) ? std::string(p) : def;
}

// UTC の "YYYY-MM-DD HH:MM:SS"（DB にはこの形の文字列で入れる。文字列比較で大小が分かる）
inline std::string utc_str(time_t t)
{
    std::tm tm_buf;
#ifdef _WIN32
    gmtime_s(&tm_buf, &t);
#else
    gmtime_r(&t, &tm_buf);
#endif
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
}

inline std::string now_str() { return utc_str(time(NULL)); }

inline std::string random_hex(int nbytes = 16)
{
    static thread_local std::random_device rd;
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < nbytes; i++) {
        unsigned v = rd() & 0xFF;
        out += hex[v >> 4];
        out += hex[v & 15];
    }
    return out;
}

inline std::string sha256_hex(const std::string& s) { return aws::sha256_hex(s); }

// ---- サーバだけが作れる短い署名付きトークン（ローカル保存モードの URL 用） ----
// 形: base64url(payload) + "." + hex(HMAC-SHA256(secret, payload))
inline const std::string& app_secret()
{
    static const std::string s = [] {
        std::string v = env("APP_SECRET");
        if (v.empty()) {
            v = random_hex(32);  // 未設定ならプロセスごと（ローカル用）
            fprintf(stderr, "APP_SECRET is not set; using a random key for this process\n");
        }
        return v;
    }();
    return s;
}

inline std::string b64url(const std::string& in)
{
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
        out += T[(v >> 18) & 63];
        out += T[(v >> 12) & 63];
        out += T[(v >> 6) & 63];
        out += T[v & 63];
    }
    if (i + 1 == in.size()) {
        unsigned v = (unsigned char)in[i] << 16;
        out += T[(v >> 18) & 63];
        out += T[(v >> 12) & 63];
    } else if (i + 2 == in.size()) {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8);
        out += T[(v >> 18) & 63];
        out += T[(v >> 12) & 63];
        out += T[(v >> 6) & 63];
    }
    return out;
}

inline bool unb64url(const std::string& in, std::string& out)
{
    int T[256];
    for (int i = 0; i < 256; i++) T[i] = -1;
    const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    for (int i = 0; i < 64; i++) T[(unsigned char)A[i]] = i;
    out.clear();
    unsigned v = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (T[c] < 0) return false;
        v = (v << 6) | (unsigned)T[c];
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((v >> bits) & 0xFF);
        }
    }
    return true;
}

inline std::string make_token(const json& payload)
{
    std::string p = payload.dump();
    return b64url(p) + "." + aws::to_hex(aws::hmac_sha256(app_secret(), p));
}

// 署名と期限（"e"）を確かめて中身を返す。だめなら null
inline json read_token(const std::string& tok)
{
    size_t dot = tok.find('.');
    if (dot == std::string::npos) return nullptr;
    std::string p;
    if (!unb64url(tok.substr(0, dot), p)) return nullptr;
    std::string sig = aws::to_hex(aws::hmac_sha256(app_secret(), p));
    std::string given = tok.substr(dot + 1);
    if (sig.size() != given.size()) return nullptr;
    unsigned diff = 0;
    for (size_t i = 0; i < sig.size(); i++) diff |= (unsigned)(sig[i] ^ given[i]);
    if (diff) return nullptr;
    try {
        json j = json::parse(p);
        if (!j.is_object() || j.value("e", (long long)0) < (long long)time(NULL)) return nullptr;
        return j;
    } catch (...) {
        return nullptr;
    }
}

// ---- ファイル ----
inline bool read_file(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// いったん別名で書いてから置き換える（読む側が書きかけを見ないように）
inline bool write_file(const fs::path& p, const std::string& data)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".tmp" + random_hex(4);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    for (int i = 0; i < 100; ++i) {  // Windows では読む側が開いている瞬間に失敗するので、少し待ってやり直す
        fs::rename(tmp, p, ec);
        if (!ec) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    fs::remove(tmp, ec);
    return false;
}

inline json read_json_file(const fs::path& p)
{
    std::string s;
    if (!read_file(p, s)) return nullptr;
    try {
        return json::parse(s);
    } catch (...) {
        return nullptr;
    }
}

inline std::string tail_file(const fs::path& p, size_t max_bytes)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return "";
    f.seekg(0, std::ios::end);
    std::streamoff size = f.tellg();
    std::streamoff start = size > (std::streamoff)max_bytes ? size - (std::streamoff)max_bytes : 0;
    f.seekg(start);
    std::string out((size_t)(size - start), '\0');
    f.read(&out[0], (std::streamsize)out.size());
    return out;
}

// 相対パスが安全か（.. や絶対パス、変な文字を含まない）
inline bool safe_rel_path(const std::string& p)
{
    if (p.empty() || p.size() > 512 || p[0] == '/' || p[0] == '\\') return false;
    std::string seg;
    for (size_t i = 0; i <= p.size(); i++) {
        char c = i < p.size() ? p[i] : '/';
        if (c == '/') {
            if (seg.empty() || seg == "." || seg == "..") return false;
            seg.clear();
            continue;
        }
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == '%' || c == '+'))
            return false;
        seg += c;
    }
    return true;
}

// ファイル名を S3 キー・パスに使える形に（元の名前は DB に別に残す）
inline std::string safe_filename(const std::string& name)
{
    std::string base = name;
    size_t k = base.find_last_of("/\\");
    if (k != std::string::npos) base = base.substr(k + 1);
    std::string out;
    for (unsigned char c : base) {
        if (isalnum(c) || c == '.' || c == '_' || c == '-')
            out += (char)c;
        else
            out += '_';
    }
    while (!out.empty() && out[0] == '.') out.erase(0, 1);
    if (out.size() > 100) out = out.substr(out.size() - 100);
    if (out.empty()) out = "file";
    return out;
}

// このサーバ自身の URL（ローカル保存モードの URL を作るのに使う）
inline std::string base_url(const httplib::Request& req)
{
    std::string b = env("PUBLIC_BASE_URL");
    if (!b.empty()) {
        while (!b.empty() && b.back() == '/') b.pop_back();
        return b;
    }
    std::string proto = req.get_header_value("X-Forwarded-Proto");
    if (proto.empty()) proto = "http";
    std::string host = req.get_header_value("X-Forwarded-Host");
    if (host.empty()) host = req.get_header_value("Host");
    if (host.empty()) host = "127.0.0.1";
    return proto + "://" + host;
}

}  // namespace app

#endif

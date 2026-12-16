#include <httplib.h>
#include "json.hpp"
#include <iostream>
#include <vector>
#include <string>
#include <sstream>

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #pragma comment(lib, "ws2_32.lib")
#else
    #include <arpa/inet.h>
    #include <netinet/in.h>
#endif


    // IPがCIDR範囲内か判定する関数
bool ip_matches_cidr(const std::string& ip_str, const std::string& cidr) {
    size_t slash = cidr.find('/');
    if (slash == std::string::npos) return false;

    std::string net_part = cidr.substr(0, slash);
    int prefix = std::stoi(cidr.substr(slash + 1));

    struct in_addr addr, net;

    // 文字列IPをバイナリ形式に変換 (Windows/Linux共通)
    if (inet_pton(AF_INET, ip_str.c_str(), &addr) != 1) return false;
    if (inet_pton(AF_INET, net_part.c_str(), &net) != 1) return false;

    // ネットマスクの計算
    // 32ビットシフトは未定義動作を避けるためprefix=0を考慮
    uint32_t mask = (prefix == 0) ? 0 : htonl(~((1ULL << (32 - prefix)) - 1));

    return (addr.s_addr & mask) == (net.s_addr & mask);
}

bool ip_matches_cidr(const std::string& client_ip)
{
    bool is_allowed = false;
    // ローカルアカウントでログインしてよい送信元（権限にかかわらず）。環境変数 ADMIN_ALLOWED_CIDRS（カンマ区切り）、
    // 未設定なら 127.0.0.1/32 だけ。Python 版 ipmatch.py と同じ。Safie アカウント（OAuth）のログインには掛けない。
    static std::vector<std::string> allowed_cidrs = [] {
        std::vector<std::string> v;
        const char* e = getenv("ADMIN_ALLOWED_CIDRS");
        std::string s = (e && *e) ? e : "127.0.0.1/32";
        std::string cur;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ',') {
                size_t b = cur.find_first_not_of(" \t"), en = cur.find_last_not_of(" \t");
                if (b != std::string::npos) v.push_back(cur.substr(b, en - b + 1));
                cur.clear();
            } else {
                cur += s[i];
            }
        }
        return v;
    }();
        
    for (const auto& cidr : allowed_cidrs) {
        if (ip_matches_cidr(client_ip, cidr)) {
            fprintf(stderr,"####IP Allowed %s  %s \n",client_ip.c_str(),cidr.c_str());
            is_allowed = true;
            break;
        }
    }
    if (!is_allowed) {
            fprintf(stderr,"####IP NOT Allowed %s \n",client_ip.c_str());
    }
    return is_allowed;
}

// Lambda Web Adapter が付ける x-amzn-request-context から本当のクライアントIPを取り出す。
// このヘッダはアダプタが必ず上書きするのでクライアントからは偽装できない。
static inline std::string get_source_ip_from_request_context(const httplib::Request& req)
{
    std::string ret;
    if (!req.has_header("x-amzn-request-context"))return ret;
    try {
        nlohmann::json ctx =
            nlohmann::json::parse(req.get_header_value("x-amzn-request-context"));
        ret = ctx.at("http").at("sourceIp").get<std::string>();
    }
    catch (...) {}
    return ret;
}

// 前後の空白を取り除く
static inline std::string trim_spaces(const std::string& src)
{
    size_t b = src.find_first_not_of(" \t");
    if (b == std::string::npos)return "";
    size_t e = src.find_last_not_of(" \t");
    return src.substr(b, e - b + 1);
}

// リクエストからクライアントIPを取得する
//
// x-forwarded-for はクライアントが自由に付けられるヘッダで、Lambda Web Adapter は
// それを上書きせずアプリに渡す。また Lambda 経由では remote_addr はアダプタからの
// ローカル接続なので常に 127.0.0.1 になる。どちらも Lambda 上では信用できないため、
// アダプタ経由と判った場合は偽装できない sourceIp だけを使い、取れなければ
// 空文字を返して拒否させる（フェイルクローズ）。
static inline std::string get_client_ip(const httplib::Request& req)
{
    // Lambda Web Adapter 経由かどうか
    // Lambda の中で動いているときだけヘッダを信じる（アダプタがクライアントの同名ヘッダを捨てて付け直す）。
    // ローカルではクライアントが自由に付けられるので見ない。
    bool via_lambda = getenv("AWS_LAMBDA_RUNTIME_API") != NULL;

    if (via_lambda) {
        return get_source_ip_from_request_context(req);
    }

    // 信頼できるリバースプロキシの後ろに置くときだけ TRUST_X_FORWARDED_FOR=1。カンマ区切りの最初のIP
    const char* tx = getenv("TRUST_X_FORWARDED_FOR");
    std::string client_ip = (tx && std::string(tx) == "1") ? req.get_header_value("x-forwarded-for") : "";
    if (!client_ip.empty()) {
        size_t comma = client_ip.find(',');
        if (comma != std::string::npos) client_ip = client_ip.substr(0, comma);
        return trim_spaces(client_ip);
    }

    // ヘッダーがない場合は直接の接続IP（ローカルデバッグ用）
    return req.remote_addr;
}

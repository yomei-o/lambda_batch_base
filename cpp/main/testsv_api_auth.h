// OAuth2 ログイン（Safie アカウント）。Python 版は python/safieapi.py。
//
//   GET  /api/auth/safie                  ログイン画面（html/safie_auth.html へ）
//   GET  /api/auth/safie-auth?return=/html/xxx.html&ticket=<英数字16〜64>
//                                         認可画面へリダイレクト。state は DB（oauth_state）に置く
//   GET  /api/auth/safie/callback         認可コード → トークン → ユーザ情報（メールアドレス）→
//                                         このサーバのセッションを発行して /html/oauth_done.html へ
//   POST /api/auth/v0/ticket {ticket}     ticket で始めたログインの結果を受け取る（gradio などブラウザ外のアプリ用）
//   POST /api/auth/v0/config              {"enabled": true/false}
//
// state を Cookie でなく DB に置くのは、Lambda（Function URL）経由でも、
// Python / C++ のどちらのサーバが受けても同じように動くようにするため。
// 発行するセッションは自前の乱数（Safie のアクセストークンはブラウザに渡さず oauth_token に保存）。
//
// 環境変数: SAFIE_CLIENT_ID, SAFIE_CLIENT_SECRET, REDIRECT_URI（省略時はリクエストの Host から作る）,
//           SAFIE_AUTHORIZE_URL / SAFIE_TOKEN_URL / SAFIE_USER_INFO_URL（テストでモックに向ける用）,
//           OAUTH_SCOPE（既定 safie-api）, OAUTH_DEFAULT_COMPANY（新規ユーザの company、既定 oauth）
#ifndef API_AUTH_H_
#define API_AUTH_H_

#include "app_common.h"
#include "aws_client.h"
#include "database.h"
#include "lambda_server.h"
#include "model_oauth.h"
#include "model_session.h"
#include "model_user.h"
#include "testsv_api_user.h"

namespace auth {

static const char* PROVIDER = "safie";
static const int STATE_EXPIRE_SEC = 600;
static const int TICKET_EXPIRE_SEC = 300;

inline std::string client_id() { return app::env("SAFIE_CLIENT_ID"); }
inline std::string client_secret() { return app::env("SAFIE_CLIENT_SECRET"); }
inline std::string authorize_url() { return app::env("SAFIE_AUTHORIZE_URL", "https://openapi.safie.link/v2/auth/authorize"); }
inline std::string token_url() { return app::env("SAFIE_TOKEN_URL", "https://openapi.safie.link/v2/auth/token"); }
inline std::string user_info_url() { return app::env("SAFIE_USER_INFO_URL", "https://openapi.safie.link/v2/users/information"); }

inline std::string redirect_uri(const httplib::Request& req)
{
    std::string r = app::env("REDIRECT_URI");
    return r.empty() ? app::base_url(req) + "/api/auth/safie/callback" : r;
}

inline void create_tables(sql::connection& db)
{
#ifdef USE_MYSQL
    db.execute("CREATE TABLE IF NOT EXISTS oauth_state (id int PRIMARY KEY AUTO_INCREMENT, state TEXT NOT NULL,"
               " ret TEXT, ticket TEXT, skey TEXT, user TEXT, expire TEXT NOT NULL)");
    db.execute("CREATE TABLE IF NOT EXISTS oauth_token (id int PRIMARY KEY AUTO_INCREMENT, user TEXT NOT NULL,"
               " provider TEXT NOT NULL, access_token TEXT NOT NULL, refresh_token TEXT, expire TEXT NOT NULL,"
               " updated_at TEXT NOT NULL)");
#else
    db.execute("CREATE TABLE IF NOT EXISTS oauth_state (id INTEGER PRIMARY KEY AUTOINCREMENT, state TEXT NOT NULL,"
               " ret TEXT, ticket TEXT, skey TEXT, user TEXT, expire TEXT NOT NULL)");
    db.execute("CREATE TABLE IF NOT EXISTS oauth_token (id INTEGER PRIMARY KEY AUTOINCREMENT, user TEXT NOT NULL,"
               " provider TEXT NOT NULL, access_token TEXT NOT NULL, refresh_token TEXT, expire TEXT NOT NULL,"
               " updated_at TEXT NOT NULL)");
#endif
}

// 戻り先は同じサイトのパスだけ（オープンリダイレクト対策）
inline bool valid_return(const std::string& r)
{
    if (r.empty() || r.size() > 200 || r[0] != '/' || r.find("//") != std::string::npos) return false;
    for (unsigned char c : r)
        if (!(isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-')) return false;
    return true;
}

inline bool valid_ticket(const std::string& t)
{
    if (t.size() < 16 || t.size() > 64) return false;
    for (unsigned char c : t)
        if (!isalnum(c)) return false;
    return true;
}

inline void redirect(httplib::Response& res, const std::string& url)
{
    res.status = 302;
    res.set_header("Location", url);
    res.set_header("Cache-Control", "no-store");
}

inline void redirect_error(httplib::Response& res, const std::string& msg)
{
    redirect(res, "/html/oauth_done.html#error=" + aws::uri_encode(msg));
}

// URL を scheme / host / path に分ける
inline void split_url(const std::string& url, std::string& scheme, std::string& host, std::string& path)
{
    size_t p = url.find("://");
    scheme = p == std::string::npos ? "https" : url.substr(0, p);
    size_t hs = p == std::string::npos ? 0 : p + 3;
    size_t ps = url.find('/', hs);
    host = ps == std::string::npos ? url.substr(hs) : url.substr(hs, ps - hs);
    path = ps == std::string::npos ? "/" : url.substr(ps);
}

inline awsc::HttpResult http(const std::string& method, const std::string& url, const aws::HeaderMap& headers,
                             const std::string& body)
{
    std::string scheme, host, path;
    split_url(url, scheme, host, path);
    return awsc::send(scheme, host, method, path, headers, body);
}

// 自前のセッションを発行する（user/password のログインと同じ「ユーザごとに 1 行」の作り）
inline std::string issue_session(sql::connection& db, const std::string& us)
{
    const auto tab = test::session::Session{};
    user::db_session_delete_old_session(db);
    json sess = user::db_session_get_session(db, us);
    if (sess == nullptr) {
        user::db_session_add_user(db, us);
        sess = user::db_session_get_session(db, us);
    }
    sess["expire"] = user::time_to_db(time(NULL) + 3600 * user::SESSION_EXPIRE_HOURS);
    sess["skey"] = user::get_new_session();
    user::db_session_update_session(db, sess);
    db(update(tab).set(tab.authType = PROVIDER)
           .where(tab.user == us and (tab.authType.is_null() or tab.authType != user::SESSION_AUTH_TYPE_TEMP)));
    return sess["skey"];
}

inline void ensure_user(sql::connection& db, const std::string& email)
{
    const auto tab = test::user::User{};
    if (!user::db_user_get_user(db, email).is_null()) return;
    // パスワードでは入れないように、誰も知らない値のハッシュにしておく
    db(insert_into(tab).set(tab.user = email, tab.password = user::hash_pass(email, app::random_hex(32)),
                            tab.type = "user", tab.company = app::env("OAUTH_DEFAULT_COMPANY", "oauth"),
                            tab.enable = "enabled", tab.authType = PROVIDER, tab.createdBy = PROVIDER,
                            tab.updatedBy = PROVIDER));
}

inline void save_provider_token(sql::connection& db, const std::string& us, const std::string& at,
                                const std::string& rt, long long expires_in)
{
    const auto tab = test::oauth::OauthToken{};
    std::string exp = app::utc_str(time(NULL) + (time_t)expires_in);
    db(remove_from(tab).where(tab.user == us and tab.provider == PROVIDER));
    db(insert_into(tab).set(tab.user = us, tab.provider = PROVIDER, tab.accessToken = at, tab.refreshToken = rt,
                            tab.expire = exp, tab.updatedAt = app::now_str()));
}

// ---- handlers ----

inline void handle_login_page(const httplib::Request& req, httplib::Response& res)
{
    std::string r = req.get_param_value("return");
    redirect(res, "/html/safie_auth.html" + (valid_return(r) ? "?return=" + aws::uri_encode(r) : std::string()));
}

inline void handle_authorize(const httplib::Request& req, httplib::Response& res)
{
    if (client_id().empty()) {
        redirect_error(res, "OAuth is not configured (SAFIE_CLIENT_ID)");
        return;
    }
    std::string ret = req.get_param_value("return");
    std::string ticket = req.get_param_value("ticket");
    if (!valid_return(ret)) ret = "/html/index.html";
    if (!ticket.empty() && !valid_ticket(ticket)) {
        redirect_error(res, "bad ticket");
        return;
    }
    std::string state = app::random_hex(16);
    {
        db_lock_t lk;
        try {
            sql::connection& db = get_sql_connection();
            const auto tab = test::oauth::OauthState{};
            db(remove_from(tab).where(tab.expire < app::now_str()));
            db(insert_into(tab).set(tab.state = state, tab.ret = ret, tab.ticket = ticket,
                                    tab.expire = app::utc_str(time(NULL) + STATE_EXPIRE_SEC)));
        } catch (const std::exception& e) {
            db_reset_connection();
            fprintf(stderr, "oauth: state insert failed: %s\n", e.what());
            redirect_error(res, "database error");
            return;
        }
    }
    redirect(res, authorize_url() + "?response_type=code&client_id=" + aws::uri_encode(client_id()) +
                      "&redirect_uri=" + aws::uri_encode(redirect_uri(req)) +
                      "&scope=" + aws::uri_encode(app::env("OAUTH_SCOPE", "safie-api")) + "&state=" + state);
}

inline void handle_callback(const httplib::Request& req, httplib::Response& res)
{
    std::string state = req.get_param_value("state");
    std::string code = req.get_param_value("code");
    if (state.empty() || code.empty()) {
        redirect_error(res, req.has_param("error") ? req.get_param_value("error") : "missing code or state");
        return;
    }
    std::string ret, ticket;
    {
        db_lock_t lk;
        try {
            sql::connection& db = get_sql_connection();
            const auto tab = test::oauth::OauthState{};
            bool found = false;
            for (const auto& row : db(select(all_of(tab)).from(tab).where(
                     tab.state == state and tab.expire >= app::now_str() and tab.skey.is_null()))) {
                ret = row.ret;
                ticket = row.ticket;
                found = true;
                break;
            }
            if (!found) {
                redirect_error(res, "invalid or expired state");
                return;
            }
            db(remove_from(tab).where(tab.state == state));  // state は 1 回だけ
        } catch (const std::exception& e) {
            db_reset_connection();
            redirect_error(res, "database error");
            return;
        }
    }

    // 認可コード → トークン（DB のロックは持たずに外へ取りに行く）
    std::string form = "grant_type=authorization_code&client_id=" + aws::uri_encode(client_id()) +
                       "&client_secret=" + aws::uri_encode(client_secret()) +
                       "&redirect_uri=" + aws::uri_encode(redirect_uri(req)) + "&code=" + aws::uri_encode(code);
    auto tr = http("POST", token_url(), {{"Content-Type", "application/x-www-form-urlencoded"}}, form);
    if (!tr.ok || tr.status < 200 || tr.status >= 300) {
        fprintf(stderr, "oauth: token request failed: %s %d\n", tr.error.c_str(), tr.status);
        redirect_error(res, "failed to get access token");
        return;
    }
    std::string at, rt;
    long long expires_in = 0;
    try {
        json t = json::parse(tr.body);
        at = t.value("access_token", "");
        rt = t.value("refresh_token", "");
        if (t.contains("expires_in") && t["expires_in"].is_number()) expires_in = t["expires_in"].get<long long>();
    } catch (...) {
    }
    if (at.empty()) {
        redirect_error(res, "no access_token");
        return;
    }
    auto ur = http("GET", user_info_url(), {{"Authorization", "Bearer " + at}}, "");
    std::string email;
    try {
        if (ur.ok && ur.status == 200) email = json::parse(ur.body).value("mail_address", "");
    } catch (...) {
    }
    if (email.empty()) {
        redirect_error(res, "failed to get user info (mail_address)");
        return;
    }

    std::string skey;
    {
        db_lock_t lk;
        try {
            sql::connection& db = get_sql_connection();
            ensure_user(db, email);
            json u = user::db_user_get_user(db, email);
            if (u.is_null() || u.value("enable", "") != "enabled") {
                redirect_error(res, "user is disabled");
                return;
            }
            skey = issue_session(db, email);
            save_provider_token(db, email, at, rt, expires_in > 0 ? expires_in : 3600);
            if (!ticket.empty()) {
                const auto tab = test::oauth::OauthState{};
                db(insert_into(tab).set(tab.state = app::random_hex(16), tab.ret = ret, tab.ticket = ticket,
                                        tab.skey = skey, tab.user = email,
                                        tab.expire = app::utc_str(time(NULL) + TICKET_EXPIRE_SEC)));
            }
        } catch (const std::exception& e) {
            db_reset_connection();
            fprintf(stderr, "oauth: session failed: %s\n", e.what());
            redirect_error(res, "database error");
            return;
        }
    }
    fprintf(stderr, "oauth: login user=%s ticket=%s\n", email.c_str(), ticket.empty() ? "no" : "yes");
    if (!ticket.empty()) {
        redirect(res, "/html/oauth_done.html#ticket=1&user=" + aws::uri_encode(email));
    } else {
        redirect(res, "/html/oauth_done.html#access_token=" + skey + "&user=" + aws::uri_encode(email) +
                          "&return=" + aws::uri_encode(ret));
    }
}

inline json api_ticket(json& param, std::string auth = "")
{
    json ret = {{"status", "fail"}};
    std::string ticket = param.is_object() ? param.value("ticket", "") : "";
    if (!valid_ticket(ticket)) return ret;
    sql::connection& db = get_sql_connection();
    const auto tab = test::oauth::OauthState{};
    for (const auto& row : db(select(all_of(tab)).from(tab).where(
             tab.ticket == ticket and tab.expire >= app::now_str() and tab.skey.is_not_null()))) {
        ret["status"] = "success";
        ret["access_token"] = std::string(row.skey);
        ret["user"] = std::string(row.user);
        break;
    }
    if (ret["status"] == "success") db(remove_from(tab).where(tab.ticket == ticket));
    else ret["message"] = "pending";
    return ret;
}

inline json api_config(json& param, std::string auth = "")
{
    return {{"status", "success"}, {"enabled", !client_id().empty()}, {"provider", PROVIDER}};
}

inline json api_empty(json& req, std::string auth = "") { return json::object(); }

inline void init_api_auth(Server& svr)
{
    {
        db_lock_t lk;
        create_tables(get_sql_connection());
    }
    svr.Get("/api/auth/safie", handle_login_page);
    svr.Get("/api/auth/safie-auth", handle_authorize);
    svr.Get("/api/auth/safie/callback", handle_callback);
    svr.Post("/api/auth/v0/ticket", [](const Request& req, Response& res) { API_CALL(api_ticket); });
    svr.Options("/api/auth/v0/ticket", [](const Request& req, Response& res) { API_CALL(api_empty); });
    svr.Post("/api/auth/v0/config", [](const Request& req, Response& res) { API_CALL(api_config); });
    svr.Options("/api/auth/v0/config", [](const Request& req, Response& res) { API_CALL(api_empty); });
}

}  // namespace auth

#endif

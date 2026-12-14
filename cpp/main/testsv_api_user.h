#ifndef API_USER_H_
#define API_USER_H_

#define USE_HASHED_PASSWORD 1

#include "lambda_server.h"
#include "database.h"
#include "model_user.h"
#include "model_session.h"

#include "picosha2.h"

#include "ipmatch.h"

#ifdef USE_MYSQL
#include <sqlpp11_mysql_mysql.h>
#else
#include <sqlpp11_sqlite3_sqlite3.h>
#endif
#include <sqlpp11_sqlpp11.h>

//
// user
//

namespace user {


    static inline std::string hash_pass(std::string user, std::string pass)
    {
        std::string ret;
        std::string str;
        str = user + "::" + pass;
#ifdef USE_HASHED_PASSWORD
        picosha2::hash256_hex_string(str, ret);
#else
        ret = pass;
#endif
        return ret;
    }


    static inline void db_user_add_default_user(sql::connection& db)
    {
        const auto tab = test::user::User{};

        auto result = db(select(count(tab.id)).from(tab).unconditionally());
        int count = 0;
        for (const auto& row : result) {
            count = row.count;
        }
        if (count != 0)return;

        // 最初の管理者（super）。パスワードは環境変数 ADMIN_PASSWORD、未設定なら乱数を作ってログに出す。
        // ユーザ名は ADMIN_USER（既定 root）。Python 版と同じ。
        const char* pu = getenv("ADMIN_USER");
        const char* pp = getenv("ADMIN_PASSWORD");
        std::string au = (pu && *pu) ? pu : "root";
        std::string ap = (pp && *pp) ? pp : "";
        if (ap.empty()) {
            static const char* hex = "0123456789abcdef";
            std::random_device rd;
            for (int i = 0; i < 16; i++) ap += hex[rd() & 15];
            fprintf(stderr, "init_user: created %s with password %s (set ADMIN_PASSWORD to choose)\n",
                au.c_str(), ap.c_str());
        }
        db(insert_into(tab).set(tab.user = au, tab.password = hash_pass(au, ap),
            tab.company = "root", tab.enable = "enabled",
            tab.type = "super"));
    }



    static inline void db_user_create_table(sql::connection& db)
    {
#ifdef USE_MYSQL
        //db.execute(R"(
        //DROP TABLE IF EXISTS user
        //)");
        db.execute(R"(
        CREATE TABLE IF NOT EXISTS `user` (
        `id` int NOT NULL AUTO_INCREMENT PRIMARY KEY COMMENT "ID",
        user TEXT NOT NULL,
        password TEXT NOT NULL,
        type TEXT NOT NULL,
        company TEXT NOT NULL,
        enable TEXT NOT NULL,
        memo TEXT,
        nickname TEXT,
        auth_type TEXT,
        created_by TEXT,
        updated_by TEXT,
        created_at DateTime  default current_timestamp,
        updated_at DateTime default current_timestamp on update current_timestamp);
        )");
#else
        db.execute(R"(
        CREATE TABLE IF NOT EXISTS user (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        user TEXT NOT NULL,
        password TEXT NOT NULL,
        type TEXT NOT NULL,
        company TEXT NOT NULL,
        enable TEXT NOT NULL,
        memo TEXT,
        nickname TEXT,
        auth_type TEXT,
        created_by TEXT,
        updated_by TEXT,
        created_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')),
        updated_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')));
        )");
        db.execute(R"(
        CREATE TRIGGER IF NOT EXISTS trigger_user_updated_at AFTER UPDATE ON user
        BEGIN
        UPDATE user SET updated_at = DATETIME('now', 'localtime') WHERE rowid == NEW.rowid;
        END;
        )");
#endif
    }
    static inline void db_session_create_table(sql::connection& db)
    {
#ifdef USE_MYSQL
        //db.execute(R"(
        //DROP TABLE IF EXISTS session
        //)");
        db.execute(R"(
        CREATE TABLE IF NOT EXISTS session (
        id int PRIMARY KEY AUTO_INCREMENT,
        user TEXT NOT NULL,
        skey TEXT NOT NULL,
        expire DateTime,
        auth_type TEXT,
        created_at DateTime  default current_timestamp,
        updated_at DateTime default current_timestamp on update current_timestamp);
        )");
#else
        db.execute(R"(
        CREATE TABLE IF NOT EXISTS session (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        user TEXT NOT NULL,
        skey TEXT NOT NULL,
        expire TEXT NOT NULL,
        auth_type TEXT,
        created_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')),
        updated_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')))
        )");
        db.execute(R"(
        CREATE TRIGGER IF NOT EXISTS trigger_session_updated_at AFTER UPDATE ON session
        BEGIN
        UPDATE session SET updated_at = DATETIME('now', 'localtime') WHERE rowid == NEW.rowid;
        END;
        )");
#endif
    }


    static inline void init_user_db()
    {
        sql::connection& db = get_sql_connection();
        db_user_create_table(db);
        db_user_add_default_user(db);
        db_session_create_table(db);

    }

    //
    //
    //

    template <typename Database>
    json to_json(const sqlpp::result_row_t<Database,sqlpp::field_spec_t<test::user::User_::Id::_alias_t,sqlpp::integral,true>,
        sqlpp::field_spec_t<test::user::User_::User::_alias_t,sqlpp::text,false>,
        sqlpp::field_spec_t<test::user::User_::Password::_alias_t,sqlpp::text,false>,
        sqlpp::field_spec_t<test::user::User_::Type::_alias_t,sqlpp::text,false>,
        sqlpp::field_spec_t<test::user::User_::Company::_alias_t,sqlpp::text,false>,
        sqlpp::field_spec_t<test::user::User_::Enable::_alias_t,sqlpp::text,false>,
        sqlpp::field_spec_t<test::user::User_::Memo::_alias_t,sqlpp::text,true>,
        sqlpp::field_spec_t<test::user::User_::Nickname::_alias_t,sqlpp::text,true>,
        sqlpp::field_spec_t<test::user::User_::AuthType::_alias_t,sqlpp::text,true>,
        sqlpp::field_spec_t<test::user::User_::CreatedBy::_alias_t,sqlpp::text,true>,
        sqlpp::field_spec_t<test::user::User_::UpdatedBy::_alias_t,sqlpp::text,true>,
        sqlpp::field_spec_t<test::user::User_::CreatedAt::_alias_t,sqlpp::text,false>,
        sqlpp::field_spec_t<test::user::User_::UpdatedAt::_alias_t,sqlpp::text,false>>
        &a)
    {
        json ret = json::object();
        ret["user"] = a.user;
        ret["type"] = a.type;
        ret["company"] = a.company;
        ret["enable"] = a.enable;
        ret["memo"] = a.memo;
        ret["nickname"] = a.nickname;
        ret["auth_type"] = a.authType;

        ret["created_by"] = a.createdBy;
        ret["updated_by"] = a.updatedBy;
        ret["created_at"] = a.createdAt;
        ret["updated_at"] = a.updatedAt;
        return ret;
    }

    // object の create_temp_session が発行する一時セッションの auth_type。
    // 通常ログインのセッション行とは別行で管理するため、ログイン側は
    // この auth_type の行を触らないようにしている。
    static const std::string SESSION_AUTH_TYPE_TEMP = "temp";

    // 通常ログイン用（＝一時セッションではない）セッション行を取得する
    static inline json  db_session_get_session(sql::connection& db, std::string  us)
    {
        json ret;
        const auto tab = test::session::Session{};

        if (us == "") {
            return ret;
        }

        auto c = db(select(all_of(tab)).from(tab).where(tab.user == us
            and (tab.authType.is_null() or tab.authType != SESSION_AUTH_TYPE_TEMP)));
        if (c.empty()) {
            return ret;
        }
        for (const auto& a : c) {
            ret = json::object();
            ret["user"] = a.user;
            ret["skey"] = a.skey;
            ret["expire"] = a.expire;
            ret["created_at"] = a.createdAt;
            ret["updated_at"] = a.updatedAt;
            break;
        }
        return ret;
    }

    static inline std::string time_to_db(time_t t);

    // 期限切れのセッションを削除する。
    // expire は UTC の "YYYY-MM-DD HH:MM:SS" 固定幅なので文字列比較で判定できる。
    // 掃除に失敗してもログイン自体は続けたいので例外は飲む。
    static inline void db_session_delete_old_session(sql::connection& db)
    {
        const auto tab = test::session::Session{};
        try {
            db(remove_from(tab).where(tab.expire < time_to_db(time(NULL))));
        }
        catch (...) {}
    }

    static inline void db_session_add_user(sql::connection& db, std::string  us)
    {
        const auto tab = test::session::Session{};
        db(insert_into(tab).set(tab.user = us, tab.expire = "2000-01-01", tab.skey = ""));

    }

    static inline std::string get_uuid()
    {
        static const char hex_chars[] = "0123456789abcdef";
        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<> dis(0, 15);

        std::ostringstream oss;
        for (int i = 0; i < 32; ++i) {
            oss << hex_chars[dis(gen)];
        }

        return oss.str();  // 例: e4f8d8c12a5e4a86be42d4892e5fbbf0
    }
    static inline std::string get_new_session()
    {
        return get_uuid();
    }

    // session.expire は UTC で保存・比較する。
    // ローカル(JST)と Lambda(UTC) で同じ DB を共有しているため、
    // ローカル時刻で書くと 9 時間ずれて期限判定が壊れる。
    static inline std::string time_to_db(time_t t)
    {
        std::tm tm_buf;
#ifdef _WIN32
        gmtime_s(&tm_buf, &t);  // Windows
#else
        gmtime_r(&t, &tm_buf);  // POSIX
#endif

        std::ostringstream oss;
        oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S");
        return oss.str();
    }
    static inline time_t db_to_time(std::string datetime_str)
    {
        std::tm tm_buf = {};
        std::istringstream iss(datetime_str);
        iss >> std::get_time(&tm_buf, "%Y-%m-%d %H:%M:%S");
        if (iss.fail()) {
            return -1;  // パース失敗時は -1 を返す
        }

#ifdef _WIN32
        return _mkgmtime(&tm_buf);  // Windows
#else
        return timegm(&tm_buf);  // POSIX
#endif
    }

    static inline void db_session_update_session(sql::connection& db, json& js)
    {
        const auto tab = test::session::Session{};
        //printf("%s\n", js.dump(4).c_str());
        db(update(tab).set(tab.expire = (std::string)js["expire"], tab.skey = (std::string)js["skey"])
            .where(tab.user == (std::string)js["user"]
                and (tab.authType.is_null() or tab.authType != SESSION_AUTH_TYPE_TEMP)));
    }

    static inline json  db_user_get_user(sql::connection& db, std::string  us);

    // login API で発行するセッションの有効期間（時間）
    static const int SESSION_EXPIRE_HOURS = 24;

    std::string create_session(sql::connection& db, std::string  us, std::string pa) {
        std::string ret;
        json user, sess;
        bool r;
        try {
            // ユーザとパスワードの確認
            user = db_user_get_user(db, us);
            if (user == nullptr)return ret;
            if (user["enable"] != "enabled")return ret;
            if ((std::string)user["password"] != hash_pass(us, pa))return ret;

            db_session_delete_old_session(db);
            sess = db_session_get_session(db, us);
            if (sess == nullptr) {
                db_session_add_user(db, us);
                sess = db_session_get_session(db, us);
            }
            time_t tt = time(NULL) + 3600 * SESSION_EXPIRE_HOURS;

            sess["expire"] = time_to_db(tt);
            sess["skey"] = get_new_session();
            db_session_update_session(db, sess);
            ret = sess["skey"];
        }
        catch (...) {}

        return ret;
    }

    // 一時セッション（auth_type = "temp"）を作成して skey を返す。
    //
    // object の create_temp_session から呼ばれる。パスワード確認は行わない
    // （呼び出し元 API 側で権限を確認済み）。通常ログインのセッション行とは
    // 別行で管理するので、対象ユーザが別端末でログイン中でも追い出さない。
    // 同じユーザに再発行するときは既存の一時セッション行を使い回す。
    static inline std::string create_temp_session(sql::connection& db, std::string  us)
    {
        std::string ret;
        const auto tab = test::session::Session{};

        if (us == "")return ret;

        try {
            // Purge expired sessions here too, not only on login, so stale
            // temp skeys do not pile up if nobody logs in for a while.
            db_session_delete_old_session(db);

            std::string skey = get_new_session();
            std::string expire = time_to_db(time(NULL) + 3600 * SESSION_EXPIRE_HOURS);

            // Insert a fresh row per issue (do not reuse). Previously one row
            // was reused, so re-issuing invalidated URLs already handed out.
            // Each row keeps its own 24h expiry; expired rows are purged on
            // login (db_session_delete_old_session).
            db(insert_into(tab).set(tab.user = us, tab.skey = skey,
                tab.expire = expire, tab.authType = SESSION_AUTH_TYPE_TEMP));
            ret = skey;
        }
        catch (...) {}

        return ret;
    }

    //
    //
    //

    inline static json api_user_empty(json& req, std::string auth = "") {

        json res;
        res = json::object();
        return res;
    }

    inline static json api_user_hello(json& req, std::string auth = "") {

        json ret;

        ret["status"] = "success";
        ret["hello"] = "hello";

        return ret;
    }

    inline static json api_user_xxxx(json& req, std::string auth = "") {

        json res;

        sql::connection& db = get_sql_connection();

        res = json::object();

        return res;
    }

    inline static json api_user_login(json& param, std::string auth = "") {

        json ret;

        sql::connection& db = get_sql_connection();


        ret = json::object();
        ret["status"] = "fail";


        try {
            std::string str;
            str = create_session(db, param["user"], param["password"]);
            if (str != "") {
                ret["status"] = "success";
                ret["access_token"] = str;
            }
        }
        catch (...) {}

        return ret;
    }

    // 社内ネットワーク限定でログインさせる権限かどうか
    // user 権限（一般ユーザ）は社外ネットワークからでもログインできる
    // super / admin 権限は社内ネットワーク（ipmatch.h の CIDR）からのみログインできる
    static inline bool is_internal_network_only(std::string type)
    {
        return (type != "user");
    }

    inline static json api_user_login_req(json& param, std::string auth,const httplib::Request& req) {
        json ret;
        json usr;
        std::string us;

        ret["status"] = "fail";

        sql::connection& db = get_sql_connection();

        try {
            us = param["user"];
        }
        catch (...) {}

        usr = db_user_get_user(db, us);
        if (usr == nullptr) {
            return ret;
        }
        if (is_internal_network_only(usr["type"])) {
            std::string client_ip = get_client_ip(req);
            if (!ip_matches_cidr(client_ip))
            {
                fprintf(stderr, "####Login denied (internal network only) user=%s type=%s ip=%s\n",
                    us.c_str(), ((std::string)usr["type"]).c_str(), client_ip.c_str());
                return ret;
            }
        }
        return api_user_login(param, auth);
    }
    static inline json  db_session_get_sessioned_session(sql::connection& db, std::string  ss)
    {
        json ret;
        const auto tab = test::session::Session{};

        if (ss == "") {
            return ret;
        }

        auto c = db(select(all_of(tab)).from(tab).where(tab.skey == ss));
        if (c.empty()) {
            return ret;
        }
        for (const auto& a : c) {
            ret = json::object();
            ret["user"] = a.user;
            ret["skey"] = a.skey;
            ret["expire"] = a.expire;
            ret["created_at"] = a.createdAt;
            ret["updated_at"] = a.updatedAt;
            break;
        }
        return ret;
    }

    static inline json  db_user_get_user(sql::connection& db, std::string  us)
    {
        json ret;
        const auto tab = test::user::User{};
        if (us == "") {
            return ret;
        }
        auto c = db(select(all_of(tab)).from(tab).where(tab.user == us));
        if (c.empty()) {
            return ret;
        }
        for (const auto& a : c) {
            ret = json::object();
            ret["user"] = a.user;
            ret["type"] = a.type;
            ret["enable"] = a.enable;
            ret["password"] = a.password;
            ret["company"] = a.company;
            ret["auth_type"] = a.authType;
            ret["created_by"] = a.createdBy;
            ret["updated_by"] = a.updatedBy;
            ret["created_at"] = a.createdAt;
            ret["updated_at"] = a.updatedAt;
            break;
        }
        return ret;
    }

    json get_sessioned_user(sql::connection& db, std::string  ss)
    {
        json ret;
        json sess, user;
        if (ss == "") {
            return ret;
        }
        try {
            sess = db_session_get_sessioned_session(db, ss);
            time_t tt = db_to_time(sess["expire"]);
            time_t now = time(NULL);
            if (tt < now) {
                return ret;
            }
            user = db_user_get_user(db, sess["user"]);
            if (user["enable"] != "enabled") {
                return ret;
            }
        }
        catch (...) {}
        return user;
    }


    int get_user_list_count(sql::connection& db, std::string  type, std::string sess_comp, std::string company) {
        int total_count = 0;
        const auto tab = test::user::User{};

        if (type == "super")sess_comp = company;
        if (type == "super" && company == "all") {
            total_count = db(select(count(tab.id)).from(tab).unconditionally()).front().count;
        }
        else if (type == "super " || type == "admin") {
            total_count = db(select(count(tab.id)).from(tab).where(tab.company == sess_comp)).front().count;
        }
        return total_count;
    }

    json get_user_list(sql::connection& db, std::string  type, std::string sess_comp, std::string company, int skip = 0, int limit_ = 100) {
        json ret;
        const auto tab = test::user::User{};

        if (type == "super")sess_comp = company;
        if (type == "super" && company == "all") {
            json t = json::array();
            int ct = 0;

            auto c = db(select(all_of(tab)).from(tab).unconditionally()
                .limit((unsigned int)limit_).offset((unsigned int)skip));

            for (const auto& a : c) {
                json obj = json::object();
                obj["user"] = a.user;
                obj["type"] = a.type;
                obj["enable"] = a.enable;
                obj["password"] = a.password;
                obj["company"] = a.company;
                obj["memo"] = a.memo;
                obj["nickname"] = a.nickname;
                obj["auth_type"] = a.authType;
                obj["created_by"] = a.createdBy;
                obj["updated_by"] = a.updatedBy;
                obj["created_at"] = a.createdAt;
                obj["updated_at"] = a.updatedAt;
                t[ct] = obj;
                ct++;
            }
            ret = t;
        }
        else if (type == "super" || type == "admin") {
            json t = json::array();
            int ct = 0;

            auto c = db(select(all_of(tab)).from(tab).where(tab.company == sess_comp)
                .limit((unsigned int)limit_).offset((unsigned int)skip));

            for (const auto& a : c) {
                json obj = json::object();
                obj["user"] = a.user;
                obj["type"] = a.type;
                obj["enable"] = a.enable;
                obj["password"] = a.password;
                obj["company"] = a.company;
                obj["memo"] = a.memo;
                obj["nickname"] = a.nickname;
                obj["auth_type"] = a.authType;
                obj["created_at"] = a.createdAt;
                obj["updated_at"] = a.updatedAt;
                t[ct] = obj;
                ct++;
            }
            ret = t;
        }
        return ret;

    }

    json get_user_columns() {
        json ret = json::array();
        json obj;
        obj = json::object();
        obj["title"] = "user";
        obj["field"] = "user";
        ret[0] = obj;

        obj = json::object();
        obj["title"] = "type";
        obj["field"] = "type";
        ret[1] = obj;

        obj = json::object();
        obj["title"] = "enable";
        obj["field"] = "enable";
        ret[2] = obj;

        obj = json::object();
        obj["title"] = "password";
        obj["field"] = "password";
        ret[3] = obj;

        obj = json::object();
        obj["title"] = "company";
        obj["field"] = "company";
        ret[4] = obj;

        obj = json::object();
        obj["title"] = "memo";
        obj["field"] = "memo";
        ret[5] = obj;

        obj = json::object();
        obj["title"] = "nickname";
        obj["field"] = "nickname";
        ret[6] = obj;

        obj = json::object();
        obj["title"] = "auth_type";
        obj["field"] = "auth_type";
        ret[7] = obj;

        obj = json::object();
        obj["title"] = "created_by";
        obj["field"] = "created_by";
        ret[8] = obj;

        obj = json::object();
        obj["title"] = "updated_by";
        obj["field"] = "updated_by";
        ret[9] = obj;

        obj = json::object();
        obj["title"] = "created_at";
        obj["field"] = "created_at";
        ret[10] = obj;

        obj = json::object();
        obj["title"] = "updated_at";
        obj["field"] = "updated_at";
        ret[11] = obj;

        return ret;
    }



    inline static json api_user_list(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        std::string s, comp;
        json ret;
        json sess, list, colm;
        int skip = 0, limit = 100;

        int total_count = 0;

        ret["status"] = "fail";

        try {
            std::string str;

            // 省略時は "all"（Python 版と同じ）
            if (param.contains("company") && param["company"].is_string()) comp = param["company"];
            if (comp == "")comp = "all";


            try {
                json t = param["skip"];
                if (!t.is_null()) {
                    if (t.is_number())skip = t;
                    if (t.is_string())skip = std::stoi((std::string)t);
                }
            }
            catch (...) {}
            try {
                json t = param["limit"];
                if (!t.is_null()) {
                    if (t.is_number())limit = t;
                    if (t.is_string())limit = std::stoi((std::string)t);
                }
            }
            catch (...) {}
            if (skip < 0)skip = 0;
            if (limit < 0)limit = 0;
            if (limit > 100)limit = 100;

            sess = get_sessioned_user(db, auth);
            if (sess != nullptr) {
                total_count = get_user_list_count(db, sess["type"], sess["company"], comp);
                list = get_user_list(db, sess["type"], sess["company"], comp, skip, limit);
                if (list != nullptr) {
                    colm = get_user_columns();
                    ret["status"] = "success";
                    ret["user_list"] = list;
                    ret["columns"] = colm;
                    ret["total_count"] = total_count;
                }
            }
        }
        catch (...) {}

        return ret;
    }


    //
    // session listall
    //

    inline static void set_skip_limit(json& param, int& skip, int& limit)
    {
        skip = 0, limit = 100;
        try {
            try {
                json t = param["skip"];
                if (!t.is_null()) {
                    if (t.is_number())skip = t;
                    if (t.is_string())skip = std::stoi((std::string)t);
                }
            }
            catch (...) {}
            try {
                json t = param["limit"];
                if (!t.is_null()) {
                    if (t.is_number())limit = t;
                    if (t.is_string())limit = std::stoi((std::string)t);
                }
            }
            catch (...) {}
            if (skip < 0)skip = 0;
            if (limit < 0)limit = 0;
            if (limit > 100)limit = 100;
        }
        catch (...) {}
    }

    int get_session_listall_count(sql::connection& db) {
        int total_count = 0;
        const auto tab = test::session::Session{};
        total_count = db(select(count(tab.id)).from(tab).unconditionally()).front().count;
        return total_count;
    }

    json get_session_listall(sql::connection& db, int skip = 0, int limit_ = 100) {
        json ret;
        const auto tab = test::session::Session{};

        json t = json::array();
        int ct = 0;

        auto c = db(select(all_of(tab)).from(tab).unconditionally()
            .limit((unsigned int)limit_).offset((unsigned int)skip));

        for (const auto& a : c) {
            json obj = json::object();
            obj["user"] = a.user;
            obj["skey"] = a.skey;
            obj["expire"] = a.expire;
            obj["auth_type"] = a.authType;
            obj["created_at"] = a.createdAt;
            obj["updated_at"] = a.updatedAt;
            t[ct] = obj;
            ct++;
        }
        ret = t;
        return ret;
    }

    json get_session_list_columns() {
        json ret = json::array();
        json obj;
        obj = json::object();
        obj["title"] = "user";
        obj["field"] = "user";
        ret[0] = obj;

        obj = json::object();
        obj["title"] = "skey";
        obj["field"] = "skey";
        ret[1] = obj;

        obj = json::object();
        obj["title"] = "expire";
        obj["field"] = "expire";
        ret[2] = obj;

        obj = json::object();
        obj["title"] = "auth_type";
        obj["field"] = "auth_type";
        ret[3] = obj;

        obj = json::object();
        obj["title"] = "created_at";
        obj["field"] = "created_at";
        ret[4] = obj;

        obj = json::object();
        obj["title"] = "updated_at";
        obj["field"] = "updated_at";
        ret[5] = obj;

        return ret;
    }

    // 全ユーザの全セッションを返す（super 権限のみ）
    inline static json api_user_sessionlistall(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess, list, colm;
        int skip = 0, limit = 100;
        int total_count = 0;

        ret["status"] = "fail";

        set_skip_limit(param, skip, limit);
        try {
            sess = get_sessioned_user(db, auth);
            if (sess == nullptr || sess["type"] != "super")throw "";
            total_count = get_session_listall_count(db);
            list = get_session_listall(db, skip, limit);
            if (list == nullptr)throw "";
            colm = get_session_list_columns();
            ret["status"] = "success";
            ret["session_listall"] = list;
            ret["columns"] = colm;
            ret["total_count"] = total_count;
        }
        catch (...) {}

        return ret;
    }


    json db_add_user_list(sql::connection& db, std::string  user, std::string pass, std::string type, std::string company) {
        json ret;
        json uu;
        const auto tab = test::user::User{};
        // 空のユーザ名・パスワード・種別ではユーザを作らせない
        if (user == "" || pass == "" || type == "")return ret;
        try {
            uu = db_user_get_user(db, user);
            if (uu != nullptr)return ret;
            db(insert_into(tab).set(tab.user = user, tab.password = hash_pass(user, pass), tab.type = type, tab.enable = "enabled", tab.company = company));
            ret = json::object();
            ret["user"] = user;
            ret["type"] = type;
            ret["company"] = company;
        }
        catch (...) {}
        return ret;
    }


    inline static json api_user_add(json& param, std::string auth = "") {

        sql::connection& db = get_sql_connection();
        std::string s;
        json ret, tt;
        json sess;
        std::string user, type, pass, comp;


        ret["status"] = "fail";

        try {
            do {
                std::string str;
                sess = get_sessioned_user(db, auth);
                user = param["user"];
                pass = param["password"];
                type = param["type"];
                comp = param["company"];
                // 空のユーザ名などを弾く（python 版の user_add と同じ条件）
                if (user == "" || pass == "" || type == "") {
                    break;
                }
                if (type != "super" && type != "admin" && type != "user") {
                    break;
                }
                if (sess == nullptr) {
                    break;
                }
                if (sess["type"] != "super" && sess["type"] != "admin") {
                    break;
                }
                if (sess["type"] == "admin" && type != "user" && type != "admin") {
                    break;
                }
                if (sess["type"] == "admin") {
                    comp = sess["company"];
                }
                if (comp == "")comp = sess["company"];
                if (comp == "")comp = "noname";
                tt = db_add_user_list(db, user, pass, type, comp);
                if (tt != nullptr) {
                    ret["status"] = "success";
                }
            } while (0);
        }
        catch (...) {}

        return ret;
    }

    json delete_user_list(sql::connection& db,std::string  user) {
        json ret;
        json uu;
        const auto tab = test::user::User{};
        try {
            uu = db_user_get_user(db, user);
            if (uu == nullptr)return ret;
            db(remove_from(tab).where(tab.user==user));
            ret = json::object();
            ret["user"] = user;
        }
        catch (...) {}
        return ret;
    }

    inline static json api_user_delete(json& param, std::string auth = "") {
        std::string s,user;
        json ret,sess,usde;
        json tt;

        sql::connection& db = get_sql_connection();

        ret["status"] = "fail";

        try {
        do {
            std::string str;
            sess = get_sessioned_user(db,auth);
            user = param["user"];
            usde = db_user_get_user(db,user);
            if (sess == nullptr || usde==nullptr) {
                break;
            }
            if (sess["type"] != "admin" && sess["type"] != "super") {
                break;
            }
            if (sess["type"] == "admin" && sess["company"] != usde["company"]) {
                break;
            }
            tt = delete_user_list(db,user);
            if (tt != nullptr) {
                ret["status"] = "success";
            }
        } while (0);
        }
        catch (...) {}

        return ret;
    }

    inline static json api_user_token(json& param, std::string auth = "") {
        sql::connection& db = get_sql_connection();

        std::string s;
        json ret,sess;
    
        ret["status"] = "fail";

        try {
            sess = get_sessioned_user(db,auth);
            if (sess != nullptr) {
                ret["status"] = "success";
                ret["type"] = sess["type"];
                ret["company"] = sess["company"];
            }
        }
        catch (...) {}
        return ret;
    }

    json update_user_list(sql::connection& db,std::string  user, std::string pass, std::string type, std::string enable,std::string company) {
        json ret;
        json uu;
        const auto tab = test::user::User{};
        // 空のユーザ名の行は更新させない
        if (user == "")return ret;
        try {
            uu = db_user_get_user(db, user);
            if (uu == nullptr)return ret;
            ret = json::object();
            ret["user"] = user;
            if (pass != "") {
                db(update(tab).set(tab.password = hash_pass(user,pass)).where(tab.user==user));
            }
            if (type != "") {
                db(update(tab).set(tab.type=type ).where(tab.user == user));
            }
            if (enable != "") {
                db(update(tab).set(tab.enable = enable).where(tab.user == user));
            }
            if (company != "") {
                db(update(tab).set(tab.company = company).where(tab.user == user));
            }
            printf("ok\n");
        }
        catch (...) {}
        return ret;
    }

    inline static json api_user_update(json& param, std::string auth = "") {
        sql::connection& db = get_sql_connection();
        std::string s,type,user,pass,enab,comp;
        json ret,sess,usup;
        json tt;


        ret["status"] = "fail";

        try {
            user = param["user"];
        }
        catch (...) {}
        try {
            type = param["type"];
        }
        catch (...) {}
        try {
            pass = param["password"];
        }
        catch (...) {}
        try{
            enab = param["enable"];
        }
        catch (...) {}
        try {
            comp = param["company"];
        }
        catch (...) {}
        try{
        do {
            // 空のユーザ名は受け付けない（python 版の user_update と同じ条件）
            if (user == "") {
                break;
            }
            sess = get_sessioned_user(db,auth);

            if (sess["type"] != "admin" && sess["type"] != "super") {
                break;
            }
            if (sess["type"]=="admin" && type != "" && type != "admin" && type != "user") {
                break;
            }
            if (sess["type"] == "admin" && comp!="") {
                comp = "";
            }

            usup = db_user_get_user(db,user);
            if (sess == nullptr) {
                break;
            }
            if (usup == nullptr) {
                api_user_add(param,auth);
                usup = db_user_get_user(db,user);
            }
            if (usup == nullptr) {
                break;
            }
            tt=update_user_list(db,user,pass,type,enab,comp);
            if (tt != nullptr) {
                ret["status"] = "success";
            }
        } while (0);
        }
        catch (...) {}
        return ret;
    }


    inline static void init_api_user(Server& svr)
    {
        init_user_db();
        svr.Post("/api/user/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_user_hello);
            });
        svr.Options("/api/user/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });
        svr.Post("/api/user/v0/login", [](const Request& req, Response& res) {
            //API_CALL(api_user_login);
            API_CALL_REQ(api_user_login_req);
            });
        svr.Options("/api/user/v0/login", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });

        svr.Post("/api/user/v0/list", [](const Request& req, Response& res) {
            API_CALL(api_user_list);
            });
        svr.Options("/api/user/v0/list", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });
        svr.Post("/api/user/v0/sessionlistall", [](const Request& req, Response& res) {
            API_CALL(api_user_sessionlistall);
            });
        svr.Options("/api/user/v0/sessionlistall", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });
        svr.Post("/api/user/v0/add", [](const Request& req, Response& res) {
            API_CALL(api_user_add);
            });
        svr.Options("/api/user/v0/add", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });

        svr.Post("/api/user/v0/delete", [](const Request& req, Response& res) {
            API_CALL(api_user_delete);
            });
        svr.Options("/api/user/v0/delete", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });

        svr.Post("/api/user/v0/token", [](const Request& req, Response& res) {
            API_CALL(api_user_token);
            });
        svr.Options("/api/user/v0/token", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });
        svr.Post("/api/user/v0/update", [](const Request& req, Response& res) {
            API_CALL(api_user_update);
            });
        svr.Options("/api/user/v0/update", [](const Request& req, Response& res) {
            API_CALL(api_user_empty);
            });

    }

}

#endif



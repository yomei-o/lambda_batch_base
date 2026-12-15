#ifndef DATABASE__H_
#define DATABASE__H_

// DB の切り替え
//   既定      : SQLite（ファイルは env SQLITE_PATH、既定 ./test_db.db）。依存ゼロ。
//   -DUSE_MYSQL: MySQL / Aurora / TiDB。libmysqlclient は実行時に dlopen
//                （gen/mysql_dynamic_loading.cpp）。接続先は環境変数だけで渡す:
//                RDS_PROXY_HOST / USER_NAME / PASSWORD / DB_NAME / DB_PORT(既定3306)
//                DB_TLS=1 で TLS を要求（TiDB など）。
// パスワード等をソースに書かないこと（元リポでは書いてあった）。

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <random>
#include <sstream>
#include <iomanip>
#include <memory>
#include <mutex>

#include "json.hpp"

#ifdef USE_MYSQL
#include <sqlpp11_mysql_mysql.h>
#else
#include <sqlpp11_sqlite3_sqlite3.h>
#endif
#include <sqlpp11_sqlpp11.h>

using json = nlohmann::json;
#ifdef USE_MYSQL
namespace sql = sqlpp::mysql;
#else
namespace sql = sqlpp::sqlite3;
#endif

static inline std::string getenv_(const char* str)
{
    const char* p = ::getenv(str);
    return p ? std::string(p) : std::string();
}

static inline void db_global_init()
{
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef USE_MYSQL
        sql::global_library_init();
#endif
    });
}

static inline sql::connection_config db_make_config()
{
    sql::connection_config config;
    db_global_init();
#ifdef USE_MYSQL
    config.host = getenv_("RDS_PROXY_HOST");
    config.user = getenv_("USER_NAME");
    config.password = getenv_("PASSWORD");
    config.database = getenv_("DB_NAME");
    config.debug = false;
    {
        std::string pe = getenv_("DB_PORT");
        if (pe.empty()) pe = getenv_("TIDB_PORT");
        config.port = pe.empty() ? 3306u : (unsigned int)atoi(pe.c_str());
    }
    if (getenv_("DB_TLS") == "1") {
        config.client_flag |= CLIENT_SSL;
    }
    // MariaDB 互換の libmysqlclient は MYSQL_OPT_RECONNECT の enum 値が違い、
    // mysql_options が失敗して落ちる。切れた接続は自前で張り直すので不要。
    config.auto_reconnect = false;
    if (config.host.empty()) {
        fprintf(stderr, "database: RDS_PROXY_HOST is not set\n");
    }
#else
    std::string path = getenv_("SQLITE_PATH");
    if (path.empty()) path = "test_db.db";
    config.path_to_database = path;
    config.flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    config.debug = false;
#endif
    return config;
}

static inline const sql::connection_config& db_get_config()
{
    static const sql::connection_config config = db_make_config();
    return config;
}

#ifdef USE_MYSQL
// MySQL もプロセスで 1 本を共有し、API 1 回分を丸ごと排他にする（API_CALL が db_lock_t を取る）。
// 以前はスレッド（httplib のワーカー、8 本以上）ごとに 1 本だったので、Lambda のインスタンスが数個あるだけで
// 小さい RDS（db.t4g.micro で約 60）の上限に届いて「Too many connections」になった。
// Lambda は 1 インスタンスで 1 リクエストずつなので、共有しても遅くならない。
// しばらく使っていない接続は相手に切られているかもしれないので張り直す。
static const time_t DB_IDLE_RECONNECT_SEC = 240;

struct db_shared_conn {
    std::unique_ptr<sql::connection> conn;
    time_t last_used = 0;
};

static inline db_shared_conn& db_shared_slot()
{
    static db_shared_conn slot;
    return slot;
}

static inline std::recursive_mutex& db_mutex()
{
    static std::recursive_mutex m;
    return m;
}

// db_lock_t を持っている間に呼ぶこと
static inline sql::connection& get_sql_connection()
{
    db_shared_conn& s = db_shared_slot();
    time_t now = time(NULL);
    if (s.conn && now - s.last_used > DB_IDLE_RECONNECT_SEC) s.conn.reset();
    if (!s.conn) s.conn = std::make_unique<sql::connection>(db_get_config());
    s.last_used = now;
    return *s.conn;
}

static inline void db_reset_connection()
{
    std::lock_guard<std::recursive_mutex> g(db_mutex());
    db_shared_slot().conn.reset();
}

struct db_lock_t {
    std::lock_guard<std::recursive_mutex> g;
    db_lock_t() : g(db_mutex()) {}
};
#else
// SQLite は 1 本を共有し、API 1 回分を丸ごと排他にする（API_CALL が取る）
static inline sql::connection& get_sql_connection()
{
    static sql::connection db_a(db_get_config());
    return db_a;
}

static inline void db_reset_connection()
{
}

static inline std::recursive_mutex& db_mutex()
{
    static std::recursive_mutex m;
    return m;
}

struct db_lock_t {
    std::lock_guard<std::recursive_mutex> g;
    db_lock_t() : g(db_mutex()) {}
};
#endif

#endif

// lambda_batch_base の HTTP サーバ（C++）。Python 版は python/lambda_server.py。
//
// ローカル:  PORT=8000 ./lambda_server        （http://127.0.0.1:8000/html/index.html）
// Lambda  :  bootstrap が lambda-adapter と一緒に起動する（ポート 8080）
//
// ポートは環境変数 PORT（元のコードの POST も読む）。静的ファイルは HTML_DIR（既定 html か ../html）。

#define ENABLE_API_HELLO 1
#define ENABLE_API_USER 1
#define ENABLE_API_AUTH 1
#define ENABLE_API_OBJECT 1
#define ENABLE_API_BATCH 1

// HTTPS（OAuth のトークン取得・S3・Batch）。OpenSSL の代わりに mbedtls（include/）を使う
#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
#define CPPHTTPLIB_OPENSSL_SUPPORT
#endif

#include <filesystem>

#include "lambda_server.h"

#ifdef ENABLE_API_HELLO
#include "testsv_api_hello.h"
#endif
#ifdef ENABLE_API_USER
#include "testsv_api_user.h"
#endif
#ifdef ENABLE_API_AUTH
#include "testsv_api_auth.h"
#endif
#ifdef ENABLE_API_OBJECT
#include "testsv_api_object.h"
#endif
#ifdef ENABLE_API_BATCH
#include "testsv_api_batch.h"
#endif

static std::string html_dir()
{
    const char* e = getenv("HTML_DIR");
    if (e && *e) return e;
    std::error_code ec;
    if (std::filesystem::is_directory("html", ec)) return "html";
    return "../html";
}

int main()
{
    Server svr;
    int port = 8080;
    const char* p;

#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    if (!svr.is_valid()) {
        printf("server has an error...\n");
        return -1;
    }
    std::string hd = html_dir();
    svr.set_mount_point("/html", hd);
    svr.Get("/", [](const Request& req, Response& res) { res.set_redirect("/html/index.html"); });
    svr.Get("/health", [](const Request& req, Response& res) { res.set_content("ok", "text/plain"); });
    // Lambda 以外のイベント（EventBridge など）は lambda-adapter が /events に POST してくる
    svr.Post("/events", [](const Request& req, Response& res) {
        fprintf(stderr, "event: %.300s\n", req.body.c_str());
        res.set_content("{\"status\":\"ignored\"}", "application/json");
    });

    if ((p = getenv("PORT")) && *p) port = std::atoi(p);
    else if ((p = getenv("POST")) && *p) port = std::atoi(p);

#ifdef ENABLE_API_HELLO
    hello::init_api_hello(svr);
#endif
#ifdef ENABLE_API_USER
    user::init_api_user(svr);
#endif
#ifdef ENABLE_API_AUTH
    auth::init_api_auth(svr);
#endif
#ifdef ENABLE_API_OBJECT
    object::init_api_object(svr);
#endif
#ifdef ENABLE_API_BATCH
    batch::init_api_batch(svr);
#endif

    fprintf(stderr, "http server started port=%d html=%s\n", port, hd.c_str());
    svr.listen("0.0.0.0", port);
    return 0;
}

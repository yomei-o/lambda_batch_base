#ifndef API_HELLO_H_
#define API_HELLO_H_

#include "lambda_server.h"


//
// hello
//
namespace hello {

    inline static json api_hello_empty(json& req, std::string auth = "") {

        json res;
        res = json::object();
        return res;
    }

    inline static json api_hello_hello(json& req, std::string auth = "") {

        json res;
        printf("##### /api/hello/v0/hello \n");
        fprintf(stderr,"##### /api/hello/v0/hello from stderr\n");
        res = json::object();
        res["status"] = "success";
        res["hello"] = "hello from cpp";

        return res;
    }

    inline static json api_hello_hello2(json& req, std::string auth = "") {

        json res;
        std::string hoge;
        res = json::object();
        res["status"] = "success";
        res["bear"] = auth;
        try {
            hoge = req["hoge"];
            res["hoge"] = hoge;
        }
        catch (...) {}

        return res;
    }



    inline static void init_api_hello(Server& svr)
    {
        svr.Get("/api/hello/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_hello_hello);
            });
        svr.Post("/api/hello/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_hello_hello);
            });
        svr.Options("/api/hello/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_hello_empty);
            });

        svr.Post("/api/hello/v0/hello2", [](const Request& req, Response& res) {
            API_CALL(api_hello_hello2);
            });
        svr.Options("/api/hello/v0/hello2", [](const Request& req, Response& res) {
            API_CALL(api_hello_empty);
            });
    }

}

#endif


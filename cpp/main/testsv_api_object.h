#ifndef API_OBJECT_H_
#define API_OBJECT_H_


#include "lambda_server.h"
#include "database.h"
#include "model_object.h"

#include "testsv_api_user.h"

#ifdef USE_MYSQL
#include <sqlpp11_mysql_mysql.h>
#else
#include <sqlpp11_sqlite3_sqlite3.h>
#endif
#include <sqlpp11_sqlpp11.h>

//
// hello
//
namespace object {

    void init_object()
    {
        sql::connection& db = get_sql_connection();
        const auto tab = test::object::Object{};
        //db.execute(R"(
        //DROP TABLE IF EXISTS object
        //)");
#ifdef USE_MYSQL
        db.execute(R"(
        CREATE TABLE IF NOT EXISTS object (
        id INTEGER NOT NULL AUTO_INCREMENT PRIMARY KEY,

    guid TEXT NOT NULL,
    parent_guid TEXT NOT NULL,
    type TEXT NOT NULL,
    subtype TEXT NOT NULL,
    enable TEXT NOT NULL,
    role TEXT ,
    name TEXT,
    memo TEXT,
    val0 MEDIUMTEXT ,
    val1 MEDIUMTEXT ,
    val2 MEDIUMTEXT ,
    val3 MEDIUMTEXT ,

        created_by TEXT,
        updated_by TEXT,
        created_at DateTime  default current_timestamp,
        updated_at DateTime default current_timestamp on update current_timestamp);
        )");
#else
        db.execute(R"(
        CREATE TABLE IF NOT EXISTS object (
        id INTEGER PRIMARY KEY AUTOINCREMENT,

    guid TEXT NOT NULL,
    parent_guid TEXT NOT NULL,
    type TEXT NOT NULL,
    subtype TEXT NOT NULL,
    enable TEXT NOT NULL,
    role TEXT ,
    name TEXT,
    memo TEXT,
    val0 MEDIUMTEXT ,
    val1 MEDIUMTEXT ,
    val2 MEDIUMTEXT ,
    val3 MEDIUMTEXT ,

        created_by TEXT,
        updated_by TEXT,
        created_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')),
        updated_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')));
        )");
        db.execute(R"(
        CREATE TRIGGER IF NOT EXISTS trigger_object_updated_at AFTER UPDATE ON object
        BEGIN
        UPDATE object SET updated_at = DATETIME('now', 'localtime') WHERE rowid == NEW.rowid;
        END;
        )");
#endif
        std::string guid_0 = "00000000000000000000000000000000";
        std::string guid_1 = "00000000000000000000000000000001";
        std::string guid_2 = "00000000000000000000000000000002";

        auto result = db(select(count(tab.id)).from(tab).unconditionally());
        int count = 0;
        for (const auto& row : result) {
            count = row.count;
        }
        if (count == 0) {
            db(insert_into(tab).set(tab.guid=guid_0, tab.parentGuid = guid_0,tab.enable="enabled",
                tab.type="folder",tab.subtype="root",tab.name="root"));
            db(insert_into(tab).set( tab.guid=guid_1, tab.parentGuid = guid_0,tab.enable="enabled",
                tab.type="folder",tab.subtype="admin",tab.name="root_admin"));
            db(insert_into(tab).set( tab.guid=guid_2, tab.parentGuid = guid_1,tab.enable="enabled",
                tab.type="item",tab.subtype="user",tab.val0="root",tab.name=""));
        }



    }

    template <typename Database>
    json to_json(const sqlpp::result_row_t<Database, sqlpp::field_spec_t<test::object::Object_::Id::_alias_t, sqlpp::integral, true>,
        sqlpp::field_spec_t<test::object::Object_::Guid::_alias_t, sqlpp::text, false>,
        sqlpp::field_spec_t<test::object::Object_::ParentGuid::_alias_t, sqlpp::text, false>,
        sqlpp::field_spec_t<test::object::Object_::Type::_alias_t, sqlpp::text, false>,
        sqlpp::field_spec_t<test::object::Object_::Subtype::_alias_t, sqlpp::text, false>,
        sqlpp::field_spec_t<test::object::Object_::Enable::_alias_t, sqlpp::text, false>,
        sqlpp::field_spec_t<test::object::Object_::Role::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::Name::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::Memo::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::Val0::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::Val1::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::Val2::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::Val3::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::CreatedBy::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::UpdatedBy::_alias_t, sqlpp::text, true>,
        sqlpp::field_spec_t<test::object::Object_::CreatedAt::_alias_t, sqlpp::text, false>,
        sqlpp::field_spec_t<test::object::Object_::UpdatedAt::_alias_t, sqlpp::text, false>>&a)
    {
        json ret = json::object();
        ret["guid"] = a.guid;
        ret["parent_guid"] = a.parentGuid;
        ret["type"] = a.type;
        ret["subtype"] = a.subtype;
        ret["enable"] = a.enable;
        ret["role"] = a.role;
        ret["name"] = a.name;
        ret["memo"] = a.memo;
        ret["val0"] = a.val0;
        ret["val1"] = a.val1;
        ret["val2"] = a.val2;
        ret["val3"] = a.val3;

        ret["created_by"] = a.createdBy;
        ret["updated_by"] = a.updatedBy;
        ret["created_at"] = a.createdAt;
        ret["updated_at"] = a.updatedAt;
        return ret;
    }

    int get_object_listall_count(sql::connection& db) {
        int total_count = 0;
        const auto tab = test::object::Object{};
        total_count = db(select(count(tab.id)).from(tab).unconditionally()).front().count;
        return total_count;
    }

    json get_object_listall(sql::connection& db, int skip = 0, int limit_ = 100) {
        json ret;
        const auto tab = test::object::Object{};

            json t = json::array();
            int ct = 0;

            auto c = db(select(all_of(tab)).from(tab).unconditionally()
                .limit((unsigned int)limit_).offset((unsigned int)skip));

            for (const auto& a : c) {
                json obj = to_json(a);
                t[ct] = obj;
                ct++;
            }
            ret = t;
        return ret;

    }

    json get_object_list_columns() {
        json ret = json::array();
        json obj;
        obj = json::object();
        obj["title"] = "guid";
        obj["field"] = "guid";
        ret[0] = obj;

        obj = json::object();
        obj["title"] = "parent_guid";
        obj["field"] = "parent_guid";
        ret[1] = obj;

        obj = json::object();
        obj["title"] = "type";
        obj["field"] = "type";
        ret[2] = obj;

        obj = json::object();
        obj["title"] = "subtype";
        obj["field"] = "subtype";
        ret[3] = obj;

        obj = json::object();
        obj["title"] = "enable";
        obj["field"] = "enable";
        ret[4] = obj;

        obj = json::object();
        obj["title"] = "role";
        obj["field"] = "role";
        ret[5] = obj;

        obj = json::object();
        obj["title"] = "name";
        obj["field"] = "name";
        ret[6] = obj;

        obj = json::object();
        obj["title"] = "memo";
        obj["field"] = "memo";
        ret[7] = obj;

        obj = json::object();
        obj["title"] = "val0";
        obj["field"] = "val0";
        ret[8] = obj;

        obj = json::object();
        obj["title"] = "val1";
        obj["field"] = "val1";
        ret[9] = obj;

        obj = json::object();
        obj["title"] = "val2";
        obj["field"] = "val2";
        ret[10] = obj;

        obj = json::object();
        obj["title"] = "val3";
        obj["field"] = "val3";
        ret[11] = obj;

        obj = json::object();
        obj["title"] = "created_by";
        obj["field"] = "created_by";
        ret[12] = obj;

        obj = json::object();
        obj["title"] = "updated_by";
        obj["field"] = "updated_by";
        ret[13] = obj;

        obj = json::object();
        obj["title"] = "created_at";
        obj["field"] = "created_at";
        ret[14] = obj;

        obj = json::object();
        obj["title"] = "updated_at";
        obj["field"] = "updated_at";
        ret[15] = obj;

        return ret;
    }
    bool is_admin(sql::connection& db,std::string guid, std::string user)
    {
        const auto tab = test::object::Object{};
        int ct = 0;
        std::string admin_guid;

        auto b = db(select(all_of(tab)).from(tab).where(tab.guid==guid ));
        for (const auto& a : b) {
            //adminフォルダの場合は親フォルダの権限をみる
            if (a.type == "folder" && a.subtype == "admin") {
                guid = a.parentGuid;
            }
            if (a.type == "item") {
                auto c = db(select(all_of(tab)).from(tab).where(tab.guid==a.parentGuid ));
                for (const auto& d : c) {
                    if (d.type == "folder" && d.subtype == "admin") {
                        //adminフォルダ内のitemの場合は親の親フォルダの権限をみる
                        guid = d.parentGuid;
                    }
                    else {
                        //普通のitemは親フォルダの権限をみる
                        guid = a.parentGuid;
                    }
                }
            }
            break;
        }
        //adminフォルダのリストを見る
        auto c = db(select(all_of(tab)).from(tab).where(tab.parentGuid == guid and tab.subtype == "admin"));
        for (const auto& a : c) {
            ct++;
            admin_guid = a.guid;
            break;
        }
        if (ct < 1)return false;

        ct = 0;
        auto d = db(select(all_of(tab)).from(tab).where(tab.parentGuid == admin_guid and tab.val0 == user));
        for (const auto& a : d) {
            ct++;
            break;
        }
        if (ct < 1)return false;
        return true;
    }

    int get_object_list_count(sql::connection& db,std::string guid) {
        int total_count = 0;
        const auto tab = test::object::Object{};
        total_count = db(select(count(tab.id)).from(tab).where(tab.parentGuid==guid)).front().count;
        return total_count;
    }

    json get_object_list(sql::connection& db,std::string guid, int skip = 0, int limit_ = 100) {
        json ret;
        const auto tab = test::object::Object{};

            json t = json::array();
            int ct = 0;

            auto c = db(select(all_of(tab)).from(tab).where(tab.parentGuid==guid)
                .limit((unsigned int)limit_).offset((unsigned int)skip));

            for (const auto& a : c) {
                json obj = to_json(a);
                t[ct] = obj;
                ct++;
            }
            ret = t;
        return ret;

    }

    std::string get_parent_guid(sql::connection& db,std::string guid) {
        std::string ret="error";
        const auto tab = test::object::Object{};
            auto c = db(select(all_of(tab)).from(tab).where(tab.guid==guid));
            for (const auto& a : c) {
                ret = a.parentGuid;
                break;
            }
        return ret;

    }
    bool is_object(sql::connection& db, std::string guid) {
        const auto tab = test::object::Object{};
        int ct = 0;
        auto d = db(select(all_of(tab)).from(tab).where(tab.guid == guid));
        for (const auto& a : d) {
            ct++;
            break;
        }
        if (ct <1)return false;
        return true;
    }
    bool object_add_admin(sql::connection& db, json param,std::string user) {
        const auto tab = test::object::Object{};
        std::vector<std::string> ul;
        std::string admin_guid;
        auto c = db(select(all_of(tab)).from(tab).where(tab.parentGuid == (std::string)param["parent_guid"] and tab.subtype=="admin"));
        for (const auto& a: c) {
            admin_guid = a.guid;
            break;
        }
        auto d = db(select(all_of(tab)).from(tab).where(tab.parentGuid == admin_guid));
        for (const auto& a: d) {
            ul.push_back(a.val0);
        }
        const auto tab2 = test::object::Object{};
        std::string new_admin_guid = user::get_uuid();
        db(insert_into(tab2).set(tab2.guid = new_admin_guid, tab2.parentGuid = (std::string)param["guid"], tab2.enable = "enabled",
            tab2.createdBy = user,tab2.type="folder", tab2.subtype = "admin"));
        for (const auto& a : ul) {
            std::string g = user::get_uuid();
            db(insert_into(tab2).set(tab2.guid = g, tab2.parentGuid = new_admin_guid, tab2.enable = "enabled",
                tab2.createdBy = user,tab2.type="item", tab2.subtype = "user",tab2.val0=a));
        }
        return true;
    }
    bool is_admin_folder(sql::connection& db, std::string guid) {
        const auto tab = test::object::Object{};
        auto d = db(select(all_of(tab)).from(tab).where(tab.guid == guid));
        int count = 0;
        for (const auto& a : d) {
            if(a.type != "folder" || a.subtype != "admin")
            {
                return false;
            }
            return true;
        }
        return false;
    }
    bool object_add(sql::connection& db, json param,std::string user) {
        if (param["subtype"] == "admin") {
            return false;
        }
        if (is_admin(db, param["parent_guid"], user) == false) {
            return false;
        }
        if (!is_object(db, param["parent_guid"])) {
            return false;
        }
        if (is_object(db, param["guid"])) {
            return false;
        }
        if (is_admin_folder(db, param["parent_guid"]) && param["type"] == "folder") {
            return false;
        }
        const auto tab = test::object::Object{};
        db(insert_into(tab).set(tab.guid = (std::string)param["guid"], tab.parentGuid = (std::string)param["parent_guid"], tab.enable = "enabled",
            tab.createdBy = user,tab.type=(std::string)param["type"],tab.subtype=(std::string)param["subtype"]));
        if (param["type"] == "folder") {
            object_add_admin(db, param,user);
        }
        return true;
    }
    int num_of_child(sql::connection& db, std::string guid) {
        const auto tab = test::object::Object{};
        int ret = 0;
        auto c = db(select(all_of(tab)).from(tab).where(tab.parentGuid == guid));
        for (const auto& a : c) {
            ret++;
        }
        return ret;
    }
    std::string get_admin(sql::connection& db, std::string guid) {
        const auto tab = test::object::Object{};
        std::string ret = "error";
        auto c = db(select(all_of(tab)).from(tab).where(tab.parentGuid == guid and tab.subtype=="admin"));
        for (const auto& a : c) {
            ret=a.guid;
            break;
        }
        return ret;
    }
    // guid の object がフォルダとして存在するか（company フォルダの存在チェック用）
    bool is_folder(sql::connection& db, std::string guid) {
        const auto tab = test::object::Object{};
        if (guid == "")return false;
        auto c = db(select(all_of(tab)).from(tab).where(tab.guid == guid));
        for (const auto& a : c) {
            return (a.type == "folder");
        }
        return false;
    }

    // admin フォルダの中に val0 == user のアイテムがあるか
    bool is_user_in_admin_folder(sql::connection& db, std::string admin_guid, std::string user) {
        const auto tab = test::object::Object{};
        auto c = db(select(all_of(tab)).from(tab)
            .where(tab.parentGuid == admin_guid and tab.val0 == user));
        for (const auto& a : c) {
            return true;
        }
        return false;
    }

    bool object_delete(sql::connection& db, json param,std::string user) {
        if (param["guid"] == "00000000000000000000000000000000") {
            return false;
        }
        if (is_admin(db, get_parent_guid(db, param["guid"]), user) == false) {
            return false;
        }
        if (is_object(db, param["guid"])==false) {
            return false;
        }
        if (num_of_child(db, param["guid"]) > 1)
        {
            return false;
        }
        std::string admin = get_admin(db, param["guid"]);
        const auto tab = test::object::Object{};
        db(remove_from(tab).where(tab.guid == (std::string)param["guid"]));
        db(remove_from(tab).where(tab.parentGuid == admin));
        db(remove_from(tab).where(tab.guid == admin));
        return true;
    }
    bool object_update(sql::connection& db, json param,std::string user) {
        const auto tab = test::object::Object{};
        if (is_admin(db, param["guid"], user) == false) {
            return false;
        }
        if (!is_object(db, param["guid"])) {
            return false;
        }
        if (param.contains("enable")) {
            db(update(tab).set(tab.enable = (std::string)param["enable"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("role")) {
            db(update(tab).set(tab.role = (std::string)param["role"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("name")) {
            db(update(tab).set(tab.name = (std::string)param["name"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("memo")) {
            db(update(tab).set(tab.memo = (std::string)param["memo"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("val0")) {
            db(update(tab).set(tab.val0 = (std::string)param["val0"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("val1")) {
            db(update(tab).set(tab.val1 = (std::string)param["val1"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("val2")) {
            db(update(tab).set(tab.val2 = (std::string)param["val2"]).where(tab.guid == (std::string)param["guid"]));
        }
        if (param.contains("val3")) {
            db(update(tab).set(tab.val3 = (std::string)param["val3"]).where(tab.guid == (std::string)param["guid"]));
        }
        return true;
    }
    inline bool object_changecompany(sql::connection& db, json param,std::string user_) {
        const auto tab = test::user::User{};
        std::string us = param["user"];
        auto result=db(select(count(tab.id)).from(tab).where(tab.user == us));
        int count = 0;
        std::string user = param["user"];
        std::string company=param["guid"];
        try {
            for (const auto& row : result) {
                count = row.count;
            }
            if (count == 0) {
                db(insert_into(tab).set(tab.user = user, tab.company = company, tab.enable = "enabled",
                    tab.type = "user", tab.password = "##########"));
            }
            else {
                db(update(tab).set(tab.company = company).where(tab.user == user));
            }
        }
        catch (...) {}
        return true;

    }

    inline static void set_skip_limit(json& param,int& skip,int& limit)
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
//
//
//
    // create_temp_session で作られた一時ユーザ（user.auth_type == "temp"）は
    // 読み込み系の API しか呼べない。add / update / delete / changecompany /
    // create_temp_session / kv_set / kv_delete は拒否する。
    static const std::string USER_AUTH_TYPE_TEMP = "temp";

    static inline bool is_temp_user(json& sess)
    {
        try {
            if (sess == nullptr)return false;
            if (sess["auth_type"] == USER_AUTH_TYPE_TEMP)return true;
        }
        catch (...) {}
        return false;
    }

    inline static json api_object_empty(json& req, std::string auth = "") {

        json res;
        res = json::object();
        return res;
    }

    inline static json api_object_hello(json& req, std::string auth = "") {

        json res;

        sql::connection& db = get_sql_connection();
        const auto tab = test::object::Object{};

        res = json::object();
        res["status"] = "success";
        res["hello"] = "hello object";

        return res;
    }
    inline static json api_object_listall(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess, list, colm;
        int skip = 0, limit = 100;
        int total_count = 0;

        ret["status"] = "fail";

        set_skip_limit(param, skip, limit);
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr || sess["type"] != "super")throw "";
            total_count = get_object_listall_count(db);
            list = get_object_listall(db, skip, limit);
            if (list == nullptr)throw "";
            colm = get_object_list_columns();
            ret["status"] = "success";
            ret["object_listall"] = list;
            ret["columns"] = colm;
            ret["total_count"] = total_count;
        }
        catch (...) {}

        return ret;
    }


    inline static json api_object_list(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess, list, colm;
        int skip = 0, limit = 100;
        int total_count = 0;

        ret["status"] = "fail";

        set_skip_limit(param, skip, limit);
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr || is_admin(db, param["guid"], sess["user"]) == false)throw "";
            total_count = get_object_list_count(db,param["guid"]);
            list = get_object_list(db, param["guid"],skip, limit);
            if (list == nullptr)throw "";
            colm = get_object_list_columns();
            ret["status"] = "success";
            ret["object_list"] = list;
            ret["columns"] = colm;
            ret["total_count"] = total_count;
        }
        catch (...) {}

        return ret;
    }
    inline static json api_object_add(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess;
        ret["status"] = "fail";
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            if (is_temp_user(sess))throw "";
            if (object_add(db, param, sess["user"]) == false)throw "";
            ret["status"] = "success";
        }
        catch (...) {}

        return ret;
    }


    inline static json api_object_delete(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess;

        ret["status"] = "fail";
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            if (is_temp_user(sess))throw "";
            if (object_delete(db, param, sess["user"]) == false)throw "";
            ret["status"] = "success";
        }
        catch (...) {}

        return ret;
    }

    inline static json api_object_update(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess;

        ret["status"] = "fail";
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            if (is_temp_user(sess))throw "";
            if (object_update(db, param, sess["user"]) == false)throw "";
            ret["status"] = "success";
        }
        catch (...) {}

        return ret;
    }

    //
    // company フォルダ直下の key,value ストア
    //   type = "item", subtype = "kv", name = key, val0 = value
    //

    static const std::string KV_SUBTYPE = "kv";

    // 呼び出し元のセッションから company フォルダを解決し、権限も確認する。
    // company フォルダが無い / 呼び出し元がその管理者でない場合は "" を返す。
    std::string get_kv_folder(sql::connection& db, json& sess)
    {
        std::string company, caller;
        try {
            caller = (std::string)sess["user"];
            company = (std::string)sess["company"];
        }
        catch (...) {
            return "";
        }
        if (company == "")return "";
        if (is_folder(db, company) == false)return "";
        if (is_admin(db, company, caller) == false)return "";
        return company;
    }

    bool is_kv(sql::connection& db, std::string company, std::string key)
    {
        const auto tab = test::object::Object{};
        auto c = db(select(all_of(tab)).from(tab)
            .where(tab.parentGuid == company and tab.subtype == KV_SUBTYPE and tab.name == key));
        for (const auto& a : c) {
            return true;
        }
        return false;
    }

    bool kv_set(sql::connection& db, std::string company, std::string key, std::string value, std::string user)
    {
        const auto tab = test::object::Object{};
        if (key == "")return false;
        if (is_kv(db, company, key)) {
            db(update(tab).set(tab.val0 = value, tab.updatedBy = user)
                .where(tab.parentGuid == company and tab.subtype == KV_SUBTYPE and tab.name == key));
        }
        else {
            db(insert_into(tab).set(tab.guid = user::get_uuid(), tab.parentGuid = company,
                tab.enable = "enabled", tab.type = "item", tab.subtype = KV_SUBTYPE,
                tab.name = key, tab.val0 = value,
                tab.createdBy = user, tab.updatedBy = user));
        }
        return true;
    }

    bool kv_get(sql::connection& db, std::string company, std::string key, std::string& value)
    {
        const auto tab = test::object::Object{};
        if (key == "")return false;
        auto c = db(select(all_of(tab)).from(tab)
            .where(tab.parentGuid == company and tab.subtype == KV_SUBTYPE and tab.name == key));
        for (const auto& a : c) {
            value = a.val0;
            return true;
        }
        return false;
    }

    bool kv_delete(sql::connection& db, std::string company, std::string key)
    {
        const auto tab = test::object::Object{};
        if (key == "")return false;
        if (is_kv(db, company, key) == false)return false;
        db(remove_from(tab)
            .where(tab.parentGuid == company and tab.subtype == KV_SUBTYPE and tab.name == key));
        return true;
    }

    int get_kv_list_count(sql::connection& db, std::string company)
    {
        const auto tab = test::object::Object{};
        return db(select(count(tab.id)).from(tab)
            .where(tab.parentGuid == company and tab.subtype == KV_SUBTYPE)).front().count;
    }

    json get_kv_list(sql::connection& db, std::string company, int skip = 0, int limit_ = 100)
    {
        json ret;
        const auto tab = test::object::Object{};
        json t = json::array();
        int ct = 0;

        auto c = db(select(all_of(tab)).from(tab)
            .where(tab.parentGuid == company and tab.subtype == KV_SUBTYPE)
            .limit((unsigned int)limit_).offset((unsigned int)skip));

        for (const auto& a : c) {
            // 値そのものは返さずサイズ（バイト数）だけ返す。画像データの JSON を
            // 入れると Lambda のレスポンス上限（約6MB）に当たるため。
            // 中身が必要なときは kv_get を使う。
            std::string v = a.val0;
            json obj = json::object();
            obj["key"] = a.name;
            obj["size"] = (int)v.length();
            obj["created_by"] = a.createdBy;
            obj["updated_by"] = a.updatedBy;
            obj["created_at"] = a.createdAt;
            obj["updated_at"] = a.updatedAt;
            t[ct] = obj;
            ct++;
        }
        ret = t;
        return ret;
    }

    json get_kv_list_columns()
    {
        json ret = json::array();
        json obj;
        obj = json::object();
        obj["title"] = "key";
        obj["field"] = "key";
        ret[0] = obj;

        obj = json::object();
        obj["title"] = "size";
        obj["field"] = "size";
        ret[1] = obj;

        obj = json::object();
        obj["title"] = "created_by";
        obj["field"] = "created_by";
        ret[2] = obj;

        obj = json::object();
        obj["title"] = "updated_by";
        obj["field"] = "updated_by";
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

    // 指定ユーザが呼び出し元と同じ company フォルダにアクセスできる状態を作り、
    // そのユーザの一時セッション（24時間）を発行して返す。
    //
    //   1. 呼び出し元のセッションから company を取得
    //   2. company と同じ guid のフォルダ object があること
    //   3. 呼び出し元がその company フォルダの管理者であること（is_admin）
    //   4. company フォルダ配下の admin フォルダがあること
    //   5. 対象ユーザが user テーブルに無ければ同じ company で作成する。
    //      既にある場合は company が一致しなければエラー。
    //      また admin / super のセッションは発行しない（権限昇格の防止）
    //   6. admin フォルダに対象ユーザのアイテムが無ければ追加する
    //   7. 一時セッションを発行して access_token として返す
    //
    // 出力は login API と同じ {"status":"success","access_token":"..."}。
    inline static json api_object_create_temp_session(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess, target;
        std::string us, caller, company, admin_guid, skey;

        ret["status"] = "fail";

        try {
            us = param["user"];
        }
        catch (...) {}

        try {
            if (us == "")throw "";

            // 1. 呼び出し元のセッション
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            if (is_temp_user(sess))throw "";
            caller = (std::string)sess["user"];
            company = (std::string)sess["company"];
            if (company == "")throw "";

            // 2. company フォルダの存在チェック
            if (is_folder(db, company) == false)throw "";

            // 3. 呼び出し元がその company フォルダの管理者であること
            if (is_admin(db, company, caller) == false)throw "";

            // 4. admin フォルダ
            admin_guid = get_admin(db, company);
            if (admin_guid == "error")throw "";

            // 5. 対象ユーザ
            target = user::db_user_get_user(db, us);
            if (target == nullptr) {
                const auto utab = test::user::User{};
                db(insert_into(utab).set(utab.user = us, utab.password = "##########",
                    utab.type = "user", utab.enable = "enabled", utab.company = company,
                    utab.authType = USER_AUTH_TYPE_TEMP,
                    utab.createdBy = caller, utab.updatedBy = caller));
                target = user::db_user_get_user(db, us);
                if (target == nullptr)throw "";
            }
            else {
                if (target["company"] != company)throw "";
                if (target["type"] == "super" || target["type"] == "admin")throw "";
                if (target["enable"] != "enabled")throw "";
            }

            // 6. admin フォルダに対象ユーザを追加（既にあれば何もしない）
            if (is_user_in_admin_folder(db, admin_guid, us) == false) {
                const auto tab = test::object::Object{};
                db(insert_into(tab).set(tab.guid = user::get_uuid(), tab.parentGuid = admin_guid,
                    tab.enable = "enabled", tab.type = "item", tab.subtype = "user",
                    tab.val0 = us, tab.createdBy = caller));
            }

            // 7. 一時セッションを発行
            skey = user::create_temp_session(db, us);
            if (skey == "")throw "";

            ret["status"] = "success";
            ret["access_token"] = skey;
        }
        catch (...) {}

        return ret;
    }

    // key,value ストア（company フォルダ直下）。
    // いずれも呼び出し元が自分の company フォルダの管理者であることを要求する。
    inline static json api_object_kv_set(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret, sess;
        std::string company, key, value;

        ret["status"] = "fail";
        try {
            key = param["key"];
        }
        catch (...) {}
        try {
            value = param["value"];
        }
        catch (...) {}

        try {
            if (key == "")throw "";
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            if (is_temp_user(sess))throw "";
            company = get_kv_folder(db, sess);
            if (company == "")throw "";
            if (kv_set(db, company, key, value, sess["user"]) == false)throw "";
            ret["status"] = "success";
            ret["key"] = key;
            ret["value"] = value;
        }
        catch (...) {}

        return ret;
    }

    // remove props.api_key from a camplan floor plan JSON (cameras and sensors).
    // anything that is not a camplan plan is returned unchanged.
    inline static std::string strip_api_keys(const std::string& value)
    {
        try {
            if (value.find("api_key") == std::string::npos)return value;
            json doc = json::parse(value);
            if (!doc.is_object() || doc.value("app", "") != "camplan")return value;
            for (const char* list : { "cameras", "sensors" }) {
                if (!doc.contains(list) || !doc[list].is_array())continue;
                for (auto& it : doc[list]) {
                    if (it.is_object() && it.contains("props") && it["props"].is_object())
                        it["props"].erase("api_key");
                }
            }
            return doc.dump(-1, ' ', false, json::error_handler_t::replace);
        }
        catch (...) {}
        // could not parse: fail closed rather than leak a key
        return "";
    }

    inline static json api_object_kv_get(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret, sess;
        std::string company, key, value;

        ret["status"] = "fail";
        try {
            key = param["key"];
        }
        catch (...) {}

        try {
            if (key == "")throw "";
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            company = get_kv_folder(db, sess);
            if (company == "")throw "";
            if (kv_get(db, company, key, value) == false)throw "";
            // temp user (shared URL): never hand out stored API keys.
            if (is_temp_user(sess))value = strip_api_keys(value);
            ret["status"] = "success";
            ret["key"] = key;
            ret["value"] = value;
        }
        catch (...) {}

        return ret;
    }

    inline static json api_object_kv_delete(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret, sess;
        std::string company, key;

        ret["status"] = "fail";
        try {
            key = param["key"];
        }
        catch (...) {}

        try {
            if (key == "")throw "";
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            if (is_temp_user(sess))throw "";
            company = get_kv_folder(db, sess);
            if (company == "")throw "";
            if (kv_delete(db, company, key) == false)throw "";
            ret["status"] = "success";
            ret["key"] = key;
        }
        catch (...) {}

        return ret;
    }

    inline static json api_object_kv_list(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret, sess, list, colm;
        std::string company;
        int skip = 0, limit = 100;
        int total_count = 0;

        ret["status"] = "fail";

        set_skip_limit(param, skip, limit);
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr)throw "";
            company = get_kv_folder(db, sess);
            if (company == "")throw "";
            total_count = get_kv_list_count(db, company);
            list = get_kv_list(db, company, skip, limit);
            if (list == nullptr)throw "";
            colm = get_kv_list_columns();
            ret["status"] = "success";
            ret["kv_list"] = list;
            ret["columns"] = colm;
            ret["total_count"] = total_count;
        }
        catch (...) {}

        return ret;
    }

    inline static json api_object_changecompany(json& param, std::string auth = "")
    {
        sql::connection& db = get_sql_connection();
        json ret;
        json sess;

        ret["status"] = "fail";
        try {
            sess = user::get_sessioned_user(db, auth);
            if (sess == nullptr || sess["type"] != "super")throw "";
            if (is_temp_user(sess))throw "";
            if (object_changecompany(db, param, sess["user"]) == false)throw "";
            ret["status"] = "success";
        }
        catch (...) {}

        return ret;
    }

    inline static void init_api_object(Server& svr)
    {
        init_object();
        svr.Get("/api/object/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_object_hello);
            });
        svr.Post("/api/object/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_object_hello);
            });
        svr.Options("/api/object/v0/hello", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/listall", [](const Request& req, Response& res) {
            API_CALL(api_object_listall);
            });
        svr.Options("/api/object/v0/listall", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/list", [](const Request& req, Response& res) {
            API_CALL(api_object_list);
            });
        svr.Options("/api/object/v0/list", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/add", [](const Request& req, Response& res) {
            API_CALL(api_object_add);
            });
        svr.Options("/api/object/v0/add", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/delete", [](const Request& req, Response& res) {
            API_CALL(api_object_delete);
            });
        svr.Options("/api/object/v0/delete", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/update", [](const Request& req, Response& res) {
            API_CALL(api_object_update);
            });
        svr.Options("/api/object/v0/update", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });
        svr.Post("/api/object/v0/create_temp_session", [](const Request& req, Response& res) {
            API_CALL(api_object_create_temp_session);
            });
        svr.Options("/api/object/v0/create_temp_session", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/kv_set", [](const Request& req, Response& res) {
            API_CALL(api_object_kv_set);
            });
        svr.Options("/api/object/v0/kv_set", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/kv_get", [](const Request& req, Response& res) {
            API_CALL(api_object_kv_get);
            });
        svr.Options("/api/object/v0/kv_get", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/kv_delete", [](const Request& req, Response& res) {
            API_CALL(api_object_kv_delete);
            });
        svr.Options("/api/object/v0/kv_delete", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/kv_list", [](const Request& req, Response& res) {
            API_CALL(api_object_kv_list);
            });
        svr.Options("/api/object/v0/kv_list", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

        svr.Post("/api/object/v0/changecompany", [](const Request& req, Response& res) {
            API_CALL(api_object_changecompany);
            });
        svr.Options("/api/object/v0/changecompany", [](const Request& req, Response& res) {
            API_CALL(api_object_empty);
            });

    }

}
#endif


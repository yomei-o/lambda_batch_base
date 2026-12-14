#!/bin/sh
# DDL から sqlpp11 のモデルを作る（pip install pyparsing が要る）
cd "$(dirname "$0")"
python ddl2cpp user.ddl model_user test::user 2>/dev/null
python ddl2cpp session.ddl model_session test::session 2>/dev/null
python ddl2cpp object.ddl model_object test::object 2>/dev/null
python ddl2cpp upload.ddl model_upload test::upload 2>/dev/null
python ddl2cpp job.ddl model_job test::job 2>/dev/null
python ddl2cpp oauth.ddl model_oauth test::oauth 2>/dev/null
python ddl2cpp project.ddl model_project test::project 2>/dev/null

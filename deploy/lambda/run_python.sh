#!/bin/sh
# Python 版の Lambda（python3.12）。AWS_LAMBDA_EXEC_WRAPPER=/var/task/run_python.sh で使う。
# 本来のランタイム（"$@"）は使わず、uvicorn を立てて lambda-adapter が Runtime API とつなぐ
cd /var/task
export PORT=8080 AWS_LWA_PORT=8080 AWS_LWA_READINESS_CHECK_PATH=/health
export HTML_DIR=/var/task/html JOBS_SPEC=/var/task/spec/jobs.json
export PYTHONPATH=/var/task:/var/task/app
python3 -m uvicorn lambda_server:app --app-dir /var/task/app --host 127.0.0.1 --port 8080 --log-level warning &
exec ./lambda-adapter

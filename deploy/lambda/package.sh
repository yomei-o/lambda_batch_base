#!/bin/sh
# Lambda の zip を作る（WSL / Linux で）。
#   sh deploy/lambda/package.sh <C++ のビルドフォルダ> <libmysqlclient.so> <出力フォルダ>
# C++ のビルド: cmake -S cpp -B <build> -DCMAKE_BUILD_TYPE=Release -DUSE_MYSQL=ON \
#     -DCMAKE_EXE_LINKER_FLAGS='-static-libstdc++ -static-libgcc' [-DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake]
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$1; MYSQL=$2; OUT=$3
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
T=$(mktemp -d)

# C++
mkdir -p $T/cpp/lib $T/cpp/spec
cp "$BUILD/lambda_server" "$BUILD/lambda-adapter" $T/cpp/
cp "$ROOT/deploy/lambda/bootstrap_cpp" $T/cpp/bootstrap
cp "$MYSQL" $T/cpp/lib/libmysqlclient.so
cp -r "$ROOT/html" $T/cpp/html
cp "$ROOT/spec/jobs.json" $T/cpp/spec/
chmod 755 $T/cpp/bootstrap $T/cpp/lambda_server $T/cpp/lambda-adapter
(cd $T/cpp && rm -f "$OUT/lambda_cpp.zip" && zip -qr "$OUT/lambda_cpp.zip" .)

# Python（依存は Lambda と同じ manylinux / 3.12 のホイールを取る）
mkdir -p $T/py/app $T/py/spec
python3 -m pip install -q --platform manylinux2014_x86_64 --python-version 3.12 --implementation cp \
    --only-binary=:all: -t $T/py -r "$ROOT/python/requirements.txt"
cp "$ROOT"/python/*.py $T/py/app/
cp "$BUILD/lambda-adapter" $T/py/
cp "$ROOT/deploy/lambda/run_python.sh" $T/py/
cp -r "$ROOT/html" $T/py/html
cp "$ROOT/spec/jobs.json" $T/py/spec/
chmod 755 $T/py/run_python.sh $T/py/lambda-adapter
(cd $T/py && rm -f "$OUT/lambda_py.zip" && zip -qr "$OUT/lambda_py.zip" .)

# Batch のワーカー（S3 Files の _app/ に置いて使う）
mkdir -p "$OUT/app"
cp "$BUILD/batch_worker" "$ROOT/batch/python/batch_worker.py" "$ROOT/spec/jobs.json" "$OUT/app/"
rm -rf $T
ls -la "$OUT"

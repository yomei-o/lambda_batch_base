cmake_minimum_required(VERSION 3.16)
project(lambda_batch_base CXX C)

# Windows: cmake -S cpp -B build -G "Visual Studio 17 2022" -A x64 && cmake --build build --config Release
# Linux  : cmake -S cpp -B build-linux -DCMAKE_BUILD_TYPE=Release && cmake --build build-linux -j
# MySQL  : -DUSE_MYSQL=ON（libmysqlclient は実行時に dlopen）

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(USE_MYSQL "use MySQL instead of SQLite" OFF)

if(MSVC)
  add_compile_options(/utf-8 /bigobj /W1 /EHsc)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS NOMINMAX)
endif()

set(INC main models sqlite sqlpp11 mysql_8_4 date include openssl)

add_library(sqlite3_c STATIC sqlite/sqlite3.c)
target_include_directories(sqlite3_c PUBLIC sqlite)

# HTTP サーバ（Lambda ではこれを lambda-adapter が呼ぶ）
set(SERVER_SRC main/lambda_server.cpp)
if(USE_MYSQL)
  list(APPEND SERVER_SRC gen/mysql_dynamic_loading.cpp)
endif()
add_executable(lambda_server ${SERVER_SRC})
target_include_directories(lambda_server PRIVATE ${INC} gen)
if(USE_MYSQL)
  target_compile_definitions(lambda_server PRIVATE USE_MYSQL=1)
else()
  target_link_libraries(lambda_server PRIVATE sqlite3_c)
endif()

# Lambda Runtime API ⇔ HTTP の橋渡し（yomei-o/lambda_web_adapter_cpp を直したもの）
add_executable(lambda-adapter adapter/lambda_web_adapter.cpp)
target_include_directories(lambda-adapter PRIVATE main adapter)

# Batch で動かす解析ワーカー
add_executable(batch_worker ../batch/cpp/batch_worker.cpp)
target_include_directories(batch_worker PRIVATE main)

# テスト用
add_executable(sigv4_cli ../tests/cpp/sigv4_cli.cpp)
target_include_directories(sigv4_cli PRIVATE main)

set(TARGETS lambda_server lambda-adapter batch_worker sigv4_cli)

# Gradio の画面（任意）: -DGRADIO_CPP_DIR=<yomei-o/gradio_cpp を置いた場所>
# httplib.h と json.hpp は main/ のもの（mbedtls で https が使える版）を先に見つけさせる
set(GRADIO_CPP_DIR "" CACHE PATH "gradio_cpp の場所（空ならビルドしない）")
if(GRADIO_CPP_DIR)
  add_executable(gradio_app ../client/gradio_app.cpp)
  target_include_directories(gradio_app PRIVATE main openssl include ../client ${GRADIO_CPP_DIR}/include ${GRADIO_CPP_DIR}/third_party)
  list(APPEND TARGETS gradio_app)
endif()

foreach(t ${TARGETS})
  if(WIN32)
    target_link_libraries(${t} PRIVATE ws2_32 crypt32)
  else()
    target_link_libraries(${t} PRIVATE pthread dl)
  endif()
endforeach()

# lpr_video: MP4 → ナンバープレートの CSV。先に sh fetch.sh で lpr_analyzer_cpp とモデルを取ってくる。
#
#   Linux（Batch 用。全部静的リンクなので、どのコンテナでも動く）:
#     cmake -S batch/lpr -B build-lpr -DCMAKE_BUILD_TYPE=Release && cmake --build build-lpr -j
#   x86_64 へのクロスビルド: -DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake
#   GPU（AWS 用）: -DLPR_ORT_DIR=<onnxruntime-linux-x64-gpu_cuda12-*> で ONNX Runtime を使う版になる
#     （そのときは静的リンクにしない。libonnxruntime*.so は実行ファイルの隣の ort/ から読む）
cmake_minimum_required(VERSION 3.16)
project(lpr_video C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LPA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/lpr_analyzer_cpp CACHE PATH "lpr_analyzer_cpp の場所")
if(NOT EXISTS ${LPA_DIR}/src/lpr_analyzer.hpp)
  message(FATAL_ERROR "lpr_analyzer_cpp がありません。先に sh batch/lpr/fetch.sh")
endif()
set(MK_DIR ${LPA_DIR}/third_party/mediakit)
set(LPR_DIR ${LPA_DIR}/third_party/yolo_lpr)

# FFmpeg は MP4 を読むのに要るもの（mov demuxer と H.264 decoder）だけ。lpr_analyzer_cpp と同じ絞り方
include(${MK_DIR}/codec/ffmpeg/ffmpeg.cmake)
foreach(t mk_avcodec mk_avformat)
  target_include_directories(${t} BEFORE PRIVATE ${LPA_DIR}/cmake/ffmpeg_min)
endforeach()

add_library(mk_codec STATIC ${MK_DIR}/codec/mk_codec.cpp)
target_include_directories(mk_codec PUBLIC ${MK_DIR}/common ${MK_DIR}/codec)
target_link_libraries(mk_codec PUBLIC mk_ffmpeg)

add_executable(lpr_video lpr_video.cpp)
target_include_directories(lpr_video PRIVATE ${LPA_DIR}/src ${LPR_DIR}/pure ${LPR_DIR}/pure/third_party
                                             ${LPR_DIR}/pure/third_party/eigen_flat)
target_compile_definitions(lpr_video PRIVATE USE_EIGEN)
target_link_libraries(lpr_video PRIVATE mk_codec)
set(LPR_ORT_DIR "" CACHE PATH "ONNX Runtime（展開したリリース）の場所。空なら自前の推論だけ")
if(LPR_ORT_DIR)
  target_compile_definitions(lpr_video PRIVATE LPR_ORT)
  target_include_directories(lpr_video PRIVATE ${LPR_ORT_DIR}/include)
  if(MSVC)
    target_link_libraries(lpr_video PRIVATE ${LPR_ORT_DIR}/lib/onnxruntime.lib)
  else()
    target_link_libraries(lpr_video PRIVATE ${LPR_ORT_DIR}/lib/libonnxruntime.so)
    set_target_properties(lpr_video PROPERTIES BUILD_RPATH "\$ORIGIN/ort" INSTALL_RPATH "\$ORIGIN/ort")
  endif()
endif()

if(MSVC)
  target_compile_options(lpr_video PRIVATE /utf-8 /O2 /arch:AVX2)
else()
  # OpenMP::OpenMP_CXX は libgomp.so をフルパスで渡すので -static と合わない。-fopenmp なら libgomp.a を使う
  target_compile_options(lpr_video PRIVATE -O3 -fopenmp)
  target_link_options(lpr_video PRIVATE -fopenmp)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    target_compile_options(lpr_video PRIVATE -mavx2 -mfma)  # Fargate の CPU は AVX2 がある
  else()
    target_compile_definitions(lpr_video PRIVATE EIGEN_DONT_VECTORIZE)  # 平坦化 Eigen に NEON は入っていない
  endif()
  if(LPR_ORT_DIR)
    # ONNX Runtime は共有ライブラリなので全部静的にはできない。C++ の実行時ライブラリだけ静的に
    target_link_options(lpr_video PRIVATE -static-libstdc++ -static-libgcc)
  else()
    target_link_options(lpr_video PRIVATE -static)
  endif()
  # Ubuntu のクロス用 glibc は libm.a がホスト側の絶対パス（/usr/lib/<triple>/libm-*.a）を指すリンカスクリプトで、
  # -static だと見つからない。sysroot の中の実体を指す libm.a を作って先に見つけさせる
  if(CMAKE_CROSSCOMPILING AND CMAKE_FIND_ROOT_PATH AND NOT LPR_ORT_DIR)  # 静的リンクのときだけ
    list(GET CMAKE_FIND_ROOT_PATH 0 _root)
    file(GLOB _libm_real ${_root}/lib/libm-2.*.a)
    if(_libm_real AND EXISTS ${_root}/lib/libmvec.a)
      file(WRITE ${CMAKE_BINARY_DIR}/fixlibm/libm.a "GROUP ( ${_libm_real} ${_root}/lib/libmvec.a )\n")
      target_link_directories(lpr_video BEFORE PRIVATE ${CMAKE_BINARY_DIR}/fixlibm)
    endif()
  endif()
endif()

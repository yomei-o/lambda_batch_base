# pano3d のパイプラインで使う道具（Linux 用、全部静的リンク）。先に sh fetch.sh。
#   pano_frames  MP4 → 一定間隔の JPEG（ffmpeg の代わり。mediakit の FFmpeg で読む）
#   pano2rig     360°（または VR180）の 1 枚 → 仮想ピンホール N 枚 + COLMAP の rig_config.json
#   ply2scene    点群 + 位置 → ビューアの scene.p3d / scene.p3d.json
#
#   cmake -S batch/pano3d -B build-pano3d -DCMAKE_BUILD_TYPE=Release && cmake --build build-pano3d -j
#   x86_64 へのクロスビルド: -DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake
cmake_minimum_required(VERSION 3.16)
project(pano3d_tools C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(P3D_DIR ${CMAKE_CURRENT_SOURCE_DIR}/pano3d_wasm CACHE PATH "pano3d_wasm の場所")
set(LPA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../lpr/lpr_analyzer_cpp CACHE PATH "lpr_analyzer_cpp の場所（mediakit）")
if(NOT EXISTS ${P3D_DIR}/tools/pano2rig.cpp OR NOT EXISTS ${LPA_DIR}/third_party/mediakit)
  message(FATAL_ERROR "pano3d_wasm / lpr_analyzer_cpp がありません。先に sh batch/pano3d/fetch.sh")
endif()
set(MK_DIR ${LPA_DIR}/third_party/mediakit)

include(${MK_DIR}/codec/ffmpeg/ffmpeg.cmake)
foreach(t mk_avcodec mk_avformat)
  target_include_directories(${t} BEFORE PRIVATE ${LPA_DIR}/cmake/ffmpeg_min)
endforeach()
add_library(mk_codec STATIC ${MK_DIR}/codec/mk_codec.cpp)
target_include_directories(mk_codec PUBLIC ${MK_DIR}/common ${MK_DIR}/codec)
target_link_libraries(mk_codec PUBLIC mk_ffmpeg)

add_executable(pano_frames pano_frames.cpp)
target_include_directories(pano_frames PRIVATE ${P3D_DIR}/third_party/stb)
target_link_libraries(pano_frames PRIVATE mk_codec)

add_executable(pano2rig ${P3D_DIR}/tools/pano2rig.cpp)
target_include_directories(pano2rig PRIVATE ${P3D_DIR}/third_party/stb)

add_executable(ply2scene ${P3D_DIR}/tools/ply2scene.cpp)
add_executable(photo2markers ${P3D_DIR}/tools/photo2markers.cpp)

foreach(t pano_frames pano2rig ply2scene photo2markers)
  target_compile_options(${t} PRIVATE -O2)
  # glibc 2.31 の完全静的リンクでは libpthread を丸ごと入れないと std::thread が system_error で落ちる
  target_link_options(${t} PRIVATE -static -pthread)
  target_link_libraries(${t} PRIVATE -Wl,--whole-archive -lpthread -Wl,--no-whole-archive)
endforeach()
# batch/lpr と同じ: Ubuntu のクロス用 glibc の libm.a はホストの絶対パスを指すので、sysroot の実体を指すものを先に置く
if(CMAKE_CROSSCOMPILING AND CMAKE_FIND_ROOT_PATH)
  list(GET CMAKE_FIND_ROOT_PATH 0 _root)
  file(GLOB _libm_real ${_root}/lib/libm-2.*.a)
  if(_libm_real AND EXISTS ${_root}/lib/libmvec.a)
    file(WRITE ${CMAKE_BINARY_DIR}/fixlibm/libm.a "GROUP ( ${_libm_real} ${_root}/lib/libmvec.a )\n")
    foreach(t pano_frames pano2rig ply2scene photo2markers)
      target_link_directories(${t} BEFORE PRIVATE ${CMAKE_BINARY_DIR}/fixlibm)
    endforeach()
  endif()
endif()

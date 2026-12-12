cmake_minimum_required(VERSION 3.22.1)
project(WorickBAudioPlayer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Os -pipe -DNDEBUG -fno-math-errno -fno-trapping-math -ffunction-sections -fdata-sections)

set(ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
set(TP_DIR "${ROOT_DIR}/third_party")
set(FF_DIR "${TP_DIR}/ffmpeg_sdk/${ANDROID_ABI}")

add_library(audio_player SHARED main.cpp "${TP_DIR}/nanovg/nanovg.c")
target_compile_options(audio_player PRIVATE
    -Wall -Wextra -Wno-unused-function -Wno-attributes -Wno-cast-function-type -Wno-ignored-qualifiers
)
target_include_directories(audio_player PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${ROOT_DIR}/include"
    "${FF_DIR}/include"
    "${TP_DIR}/nanovg"
)
target_compile_definitions(audio_player PRIVATE NANOVG_GLES3_IMPLEMENTATION)
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-Bsymbolic -Wl,--gc-sections -Wl,--strip-all -Wl,-z,max-page-size=16384")

target_link_libraries(audio_player
    android log EGL GLESv3 aaudio z m
    "${FF_DIR}/lib/libavfilter.so"
    "${FF_DIR}/lib/libavformat.so"
    "${FF_DIR}/lib/libavcodec.so"
    "${FF_DIR}/lib/libswscale.so"
    "${FF_DIR}/lib/libswresample.so"
    "${FF_DIR}/lib/libavutil.so"
)

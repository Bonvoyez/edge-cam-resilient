cmake_minimum_required(VERSION 3.20)
project(edge_cam CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale)

set(ORT_DIR "/opt/onnxruntime" CACHE PATH "ONNX Runtime 설치 경로")
find_library(ORT_LIB onnxruntime PATHS ${ORT_DIR}/lib REQUIRED NO_DEFAULT_PATH)

add_executable(edge src/main.cpp src/detector.cpp)
target_include_directories(edge PRIVATE ${ORT_DIR}/include)
target_compile_options(edge PRIVATE -Wall -Wextra)
target_link_libraries(edge PRIVATE PkgConfig::FFMPEG ${ORT_LIB})

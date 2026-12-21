cmake_minimum_required(VERSION 3.20)
project(edge_cam CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil)

add_executable(edge src/main.cpp)
target_compile_options(edge PRIVATE -Wall -Wextra)
target_link_libraries(edge PRIVATE PkgConfig::FFMPEG)

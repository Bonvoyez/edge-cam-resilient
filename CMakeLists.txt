cmake_minimum_required(VERSION 3.20)
project(edge_cam CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale)

set(ORT_DIR "/opt/onnxruntime" CACHE PATH "ONNX Runtime install path")
find_library(ORT_LIB onnxruntime PATHS ${ORT_DIR}/lib REQUIRED NO_DEFAULT_PATH)

add_executable(edge src/main.cpp src/detector.cpp src/snapshot.cpp src/event.cpp)
target_include_directories(edge PRIVATE ${ORT_DIR}/include)
target_compile_options(edge PRIVATE -Wall -Wextra)
find_package(Threads REQUIRED)
target_link_libraries(edge PRIVATE PkgConfig::FFMPEG ${ORT_LIB} Threads::Threads)

enable_testing()
add_executable(queue_test tests/queue_test.cpp)
target_include_directories(queue_test PRIVATE src)
target_compile_options(queue_test PRIVATE -Wall -Wextra)
target_link_libraries(queue_test PRIVATE Threads::Threads)
add_test(NAME queue COMMAND queue_test)
add_executable(event_test tests/event_test.cpp src/event.cpp)
target_include_directories(event_test PRIVATE src)
target_compile_options(event_test PRIVATE -Wall -Wextra)
add_test(NAME event COMMAND event_test)

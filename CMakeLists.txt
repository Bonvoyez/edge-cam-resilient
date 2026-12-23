cmake_minimum_required(VERSION 3.20)
project(edge_cam CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
find_package(SQLite3 REQUIRED)
pkg_check_modules(MOSQUITTO REQUIRED IMPORTED_TARGET libmosquitto)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale)

set(ORT_DIR "/opt/onnxruntime" CACHE PATH "ONNX Runtime install path")
find_library(ORT_LIB onnxruntime PATHS ${ORT_DIR}/lib REQUIRED NO_DEFAULT_PATH)

add_executable(edge src/main.cpp src/detector.cpp src/snapshot.cpp src/event.cpp src/store.cpp src/message.cpp
               src/publisher.cpp)
target_include_directories(edge PRIVATE ${ORT_DIR}/include)
target_compile_options(edge PRIVATE -Wall -Wextra)
find_package(Threads REQUIRED)
target_link_libraries(edge PRIVATE PkgConfig::FFMPEG ${ORT_LIB} Threads::Threads SQLite::SQLite3 PkgConfig::MOSQUITTO)

add_executable(receiver src/receiver.cpp src/message.cpp src/store.cpp)
target_compile_options(receiver PRIVATE -Wall -Wextra)
target_link_libraries(receiver PRIVATE Threads::Threads SQLite::SQLite3 PkgConfig::MOSQUITTO)

# Test tool for scripts/crash_test.py
add_executable(crash_driver src/crash_driver.cpp src/store.cpp src/message.cpp src/publisher.cpp)
target_compile_options(crash_driver PRIVATE -Wall -Wextra)
target_link_libraries(crash_driver PRIVATE Threads::Threads SQLite::SQLite3 PkgConfig::MOSQUITTO)

# Speed and memory comparison of models, for scripts/quantize_report.py
add_executable(bench src/bench.cpp src/detector.cpp)
target_include_directories(bench PRIVATE ${ORT_DIR}/include)
target_compile_options(bench PRIVATE -Wall -Wextra)
target_link_libraries(bench PRIVATE PkgConfig::FFMPEG ${ORT_LIB})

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
add_executable(store_test tests/store_test.cpp src/store.cpp)
target_include_directories(store_test PRIVATE src)
target_compile_options(store_test PRIVATE -Wall -Wextra)
target_link_libraries(store_test PRIVATE SQLite::SQLite3)
add_test(NAME store COMMAND store_test)
add_executable(message_test tests/message_test.cpp src/message.cpp)
target_include_directories(message_test PRIVATE src)
target_compile_options(message_test PRIVATE -Wall -Wextra)
target_link_libraries(message_test PRIVATE SQLite::SQLite3)
add_test(NAME message COMMAND message_test)
